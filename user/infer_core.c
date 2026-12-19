/* ==========================================================================
 * AI OS 最小推理核心（路线 A+B 的验证载体，不是 llama.cpp 本体）
 *
 * 直接解析真实 GGUF v3：magic/version/KV/张量信息/32 字节对齐数据段，
 * 然后跑一条最小计算图：
 *   tok_embeddings[prompt] -> RMSNorm(norm.weight) -> output.weight(Q8_0
 *   反量化) -> argmax -> 第一个 token
 *
 * 同时验证 P1（fopen/fread/fseek 读到 GGUF 字节）、P2（malloc 大块 + free）、
 * P3 的算子子集（Q8_0 反量化、RMSNorm、GEMV、贪心采样）。
 * 同一份源码既用宿主 libc 编译做 host 交叉验证，也用 AI OS sysroot 编译成
 * 用户态 ELF，在目标机上由 exec 拉起。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "infer_core.h"

#define GGUF_MAGIC   0x46554747u   /* 'GGUF' little endian */
#define GGUF_VERSION 3
#define GGML_TYPE_F32  0
#define GGML_TYPE_Q8_0 8
#define GGUF_VAL_U32   4
#define GGUF_VAL_STR   8
#define GGUF_VAL_ARR   9
#define GGUF_ALIGN     32
#define TENSOR_MAX     32

struct tensor_info {
    char     name[128];
    uint32_t ndim, type;
    uint64_t dims[4];
    uint64_t off;
};

static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t rd64(const uint8_t *p)
{ return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }
static float rdf32(const uint8_t *p)
{ uint32_t u = rd32(p); float f; memcpy(&f, &u, 4); return f; }

static int read_str(const uint8_t *buf, uint64_t size, uint64_t *pos,
                    char *out, uint32_t cap)
{
    if (*pos + 8 > size) return -1;
    uint64_t n = rd64(buf + *pos); *pos += 8;
    if (n >= cap || *pos + n > size) return -1;
    memcpy(out, buf + *pos, (size_t)n); out[n] = 0;
    *pos += n;
    return 0;
}

/* half -> double，与 tools/make_tiny_gguf.py 的编码对称 */
static double half_to_double(uint16_t h)
{
    int e = (int)((h >> 10) & 0x1f) - 15;
    double mant = 1.0 + (h & 0x3ff) / 1024.0;
    double scale = 1.0;
    while (e > 0) { scale *= 2.0; --e; }
    while (e < 0) { scale *= 0.5; ++e; }
    return (h & 0x8000 ? -1.0 : 1.0) * mant * scale;
}

static const struct tensor_info *find_tensor(const struct tensor_info *ts,
                                              int n, const char *name)
{
    for (int i = 0; i < n; ++i) if (!strcmp(ts[i].name, name)) return &ts[i];
    return (const struct tensor_info *)0;
}

/* 返回 token id（>=0）或负错误码；report 里写多行诊断 */
int ai_gguf_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)

    if (report && cap) report[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) { REPORT("open failed: %s\n", path); return -1; }
    if (fseek(f, 0, SEEK_END)) { REPORT("fseek failed\n"); fclose(f); return -2; }
    long fsz = ftell(f);
    if (fsz <= 0 || fsz > (long)(1ULL << 31)) { REPORT("bad size %ld\n", fsz); fclose(f); return -3; }
    fseek(f, 0, SEEK_SET);
    /* P2：大块 malloc + 反复 alloc/free */
    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) { REPORT("malloc %ld failed\n", fsz); fclose(f); return -4; }
    size_t got = fread(buf, 1, (size_t)fsz, f);
    fclose(f);
    if (got != (size_t)fsz) { REPORT("short read %zu/%ld\n", got, fsz); free(buf); return -5; }

    uint64_t pos = 0, size = (uint64_t)fsz;
    if (size < 24 || rd32(buf) != GGUF_MAGIC) { REPORT("bad GGUF magic\n"); free(buf); return -6; }
    uint32_t ver = rd32(buf + 4);
    uint64_t n_tensors = rd64(buf + 8), n_kv = rd64(buf + 16);
    pos = 24;
    REPORT("GGUF v%u tensors=%llu kv=%llu\n", ver,
           (unsigned long long)n_tensors, (unsigned long long)n_kv);
    if (ver != GGUF_VERSION || n_tensors > TENSOR_MAX || n_kv > 256) {
        REPORT("unsupported GGUF header\n"); free(buf); return -7;
    }

    uint32_t dim = 0, vocab = 0, prompt = 0;
    char arch[128] = "";
    for (uint64_t i = 0; i < n_kv; ++i) {
        char key[128];
        if (read_str(buf, size, &pos, key, sizeof(key))) { REPORT("kv key overflow\n"); free(buf); return -8; }
        if (pos + 4 > size) { free(buf); return -9; }
        uint32_t vt = rd32(buf + pos); pos += 4;
        if (vt == GGUF_VAL_U32) {
            if (pos + 4 > size) { free(buf); return -10; }
            uint32_t v = rd32(buf + pos); pos += 4;
            if (!strcmp(key, "ai.dim")) dim = v;
            else if (!strcmp(key, "ai.vocab")) vocab = v;
            else if (!strcmp(key, "ai.prompt_token")) prompt = v;
        } else if (vt == GGUF_VAL_STR) {
            char s[256];
            if (read_str(buf, size, &pos, s, sizeof(s))) { free(buf); return -11; }
            if (!strcmp(key, "general.architecture")) strcpy(arch, s);
        } else {
            /* 其它值类型：数组/float/bool 等，按 GGUF 规范跳过所需字节较复杂，
               本探针只接受 U32/STR；未知类型明确报错而不是猜测。 */
            REPORT("unsupported kv value type %u for %s\n", vt, key);
            free(buf); return -12;
        }
    }
    REPORT("arch=%s dim=%u vocab=%u prompt=%u\n", arch, dim, vocab, prompt);
    if (strcmp(arch, "ai-tiny") || !dim || !vocab || prompt >= vocab || dim > 4096 || vocab > 65536) {
        REPORT("bad model metadata\n"); free(buf); return -13;
    }

    struct tensor_info ts[TENSOR_MAX];
    memset(ts, 0, sizeof(ts));
    for (uint64_t i = 0; i < n_tensors; ++i) {
        struct tensor_info *t = &ts[i];
        if (read_str(buf, size, &pos, t->name, sizeof(t->name))) { free(buf); return -14; }
        if (pos + 4 > size) { free(buf); return -15; }
        t->ndim = rd32(buf + pos); pos += 4;
        if (t->ndim > 4) { free(buf); return -16; }
        for (uint32_t d = 0; d < t->ndim; ++d) {
            if (pos + 8 > size) { free(buf); return -17; }
            t->dims[d] = rd64(buf + pos); pos += 8;
        }
        if (pos + 12 > size) { free(buf); return -18; }
        t->type = rd32(buf + pos); pos += 4;
        t->off = rd64(buf + pos); pos += 8;
        REPORT("tensor %s type=%u dims=%llu,%llu off=%llu\n", t->name, t->type,
               (unsigned long long)t->dims[0],
               (unsigned long long)(t->ndim > 1 ? t->dims[1] : 0),
               (unsigned long long)t->off);
    }
    uint64_t data_off = (pos + GGUF_ALIGN - 1) & ~(uint64_t)(GGUF_ALIGN - 1);
    REPORT("data_off=%llu align=%s\n", (unsigned long long)data_off,
           (data_off & (GGUF_ALIGN - 1)) ? "BAD" : "ok-32");
    if (data_off & (GGUF_ALIGN - 1)) { free(buf); return -19; }

    const struct tensor_info *emb = find_tensor(ts, (int)n_tensors, "tok_embeddings.weight");
    const struct tensor_info *nrm = find_tensor(ts, (int)n_tensors, "norm.weight");
    const struct tensor_info *out = find_tensor(ts, (int)n_tensors, "output.weight");
    if (!emb || !nrm || !out || emb->type != GGML_TYPE_F32 ||
        nrm->type != GGML_TYPE_F32 || out->type != GGML_TYPE_Q8_0) {
        REPORT("required tensors missing/wrong type\n"); free(buf); return -20;
    }
    uint64_t eb = data_off + emb->off, nb = data_off + nrm->off, ob = data_off + out->off;
    if (eb + (uint64_t)vocab * dim * 4 > size ||
        nb + dim * 4 > size ||
        ob + (uint64_t)vocab * (dim / 32) * 34 > size) {
        REPORT("tensor data out of range\n"); free(buf); return -21;
    }

    /* ---- 计算图 ---- */
    double *x = (double *)malloc(sizeof(double) * dim);
    double *logits = (double *)malloc(sizeof(double) * vocab);
    if (!x || !logits) { REPORT("compute buffer alloc failed\n"); free(x); free(logits); free(buf); return -22; }
    const uint8_t *erow = buf + eb + (uint64_t)prompt * dim * 4;
    double ss = 0;
    for (uint32_t i = 0; i < dim; ++i) { x[i] = (double)rdf32(erow + i * 4); ss += x[i] * x[i]; }
    double inv = 1.0 / sqrt(ss / dim + 1e-5);
    for (uint32_t i = 0; i < dim; ++i) x[i] = x[i] * inv * (double)rdf32(buf + nb + i * 4);

    /* Q8_0 反量化 + GEMV：每 32 个元素一块，block = f16 d + int8 qs[32] */
    for (uint32_t v = 0; v < vocab; ++v) {
        double acc = 0;
        for (uint32_t b = 0; b < dim / 32; ++b) {
            const uint8_t *blk = buf + ob + ((uint64_t)v * (dim / 32) + b) * 34;
            uint16_t h = (uint16_t)(blk[0] | ((uint16_t)blk[1] << 8));
            double d = half_to_double(h);
            for (uint32_t k = 0; k < 32; ++k)
                acc += x[b * 32 + k] * d * (double)(int8_t)blk[2 + k];
        }
        logits[v] = acc;
    }
    uint32_t best = 0;
    for (uint32_t v = 1; v < vocab; ++v) if (logits[v] > logits[best]) best = v;
    REPORT("logits[0]=%.6f logits[best]=%.6f\n", logits[0], logits[best]);
    REPORT("AI OS first token: %u\n", best);

    /* P2 回收验证：释放后再次反复分配，确认分配器没有泄漏或崩 */
    free(x); free(logits); free(buf);
    int recycled = 1;
    for (int i = 0; i < 64; ++i) {
        void *p = malloc(1024 + (size_t)i);
        if (!p) { recycled = 0; break; }
        memset(p, i, 1024);
        free(p);
    }
    REPORT("alloc/free recycle=%s\n", recycled ? "ok" : "FAIL");
    if (report && cap) printf("%s", report);
    return recycled ? (int)best : -23;
#undef REPORT
}
