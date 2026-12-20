/* ==========================================================================
 * P6：用上游 ggml-cpu 的量化点积算子跑一次完整 GGUF 推理
 *
 * 与 infer_core.c（自研算子链）不同，这里的 GEMV 完全由**未修改的上游**
 *   quantize_row_q8_K   (ggml-cpu/quants.c, GGML_CPU_GENERIC 重命名)
 *   ggml_vec_dot_q6_K_q8_K (同上，整数点积路径)
 * 完成：读真实 GGUF v3 → F32 tok_embeddings / norm.weight → RMSNorm →
 * Q8_K 量化激活 → 逐行 Q6_K × Q8_K 点积 → argmax → 第一个 token。
 *
 * 参考 logits 来自 tools/make_tiny_gguf_q6k.py 的独立 Python double 累加
 * （自己反量化 Q6_K 块，不调用任何 ggml/vec_dot 代码），见 quant_ref.h。
 * 同一份源码既用宿主 libc 编译做数值回归，也交叉进 AI OS 用户态 ELF。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "ggml.h"
#include "ggml-quants.h"
#include "ggml-cpu/quants.h"
#include "quant_ref.h"
#include <ai/syscall.h>

#define TENSOR_MAX 32
#define GGUF_ALIGN 32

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

struct tinfo {
    char     name[128];
    uint32_t ndim, type;
    uint64_t dims[4];
    uint64_t off;
};

static const struct tinfo *find(const struct tinfo *ts, int n, const char *name)
{
    for (int i = 0; i < n; ++i) if (!strcmp(ts[i].name, name)) return &ts[i];
    return (const struct tinfo *)0;
}

extern void ai_ggml_vecdot_tables_init(void);

/* 返回 token id（>=0）或负错误码；report 写多行诊断 */
int ai_quant_infer_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;
#define TRACE(str) ai_syscall3(0, 1, (uint64_t)(uintptr_t)(str), (uint64_t)sizeof(str) - 1)
    TRACE("infer stage ENTER\n");
    ai_ggml_vecdot_tables_init();

    TRACE("infer stage TABLES\n");
    TRACE("infer stage FOPEN-IN\n");
    FILE *f = fopen(path, "rb");
    TRACE("infer stage FOPEN-OUT\n");
    if (!f) { REPORT("quant: open failed: %s\n", path); return -1; }
    if (fseek(f, 0, SEEK_END)) { fclose(f); return -2; }
    TRACE("infer stage SEEK-END\n");
    long fsz = ftell(f);
    if (fsz <= 0 || fsz > (long)(1ULL << 31)) { fclose(f); return -3; }
    fseek(f, 0, SEEK_SET);
    TRACE("infer stage MALLOC-IN\n");
    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    TRACE("infer stage MALLOC-OUT\n");
    printf("quant: malloc buf=%p size=%ld\n", (void *)buf, fsz);
    if (!buf) { fclose(f); return -4; }
    TRACE("infer stage FREAD-IN\n");
    size_t got = fread(buf, 1, (size_t)fsz, f);
    TRACE("infer stage FREAD-OUT\n");
    fclose(f);
    TRACE("infer stage READ\n");
    if (got != (size_t)fsz) { free(buf); return -5; }

    uint64_t size = (uint64_t)fsz, pos = 0;
    if (size < 24 || rd32(buf) != 0x46554747u) { free(buf); return -6; }
    uint32_t ver = rd32(buf + 4);
    uint64_t nt = rd64(buf + 8), nkv = rd64(buf + 16);
    pos = 24;
    if (ver != 3 || nt > TENSOR_MAX || nkv > 256) { free(buf); return -7; }

    uint32_t dim = 0, vocab = 0, prompt = 0;
    char wtype[64] = "";
    for (uint64_t i = 0; i < nkv; ++i) {
        char key[128];
        if (read_str(buf, size, &pos, key, sizeof(key))) { free(buf); return -8; }
        if (pos + 4 > size) { free(buf); return -9; }
        uint32_t vt = rd32(buf + pos); pos += 4;
        if (vt == 4) {                       /* UINT32 */
            if (pos + 4 > size) { free(buf); return -10; }
            uint32_t v = rd32(buf + pos); pos += 4;
            if (!strcmp(key, "ai.dim")) dim = v;
            else if (!strcmp(key, "ai.vocab")) vocab = v;
            else if (!strcmp(key, "ai.prompt_token")) prompt = v;
        } else if (vt == 8) {               /* STRING */
            char val[128];
            if (read_str(buf, size, &pos, val, sizeof(val))) { free(buf); return -11; }
            if (!strcmp(key, "ai.weight_type")) strcpy(wtype, val);
        } else {
            free(buf); return -12;           /* 本模型只有 U32/STR KV */
        }
    }
    struct tinfo ts[TENSOR_MAX];
    memset(ts, 0, sizeof(ts));
    for (uint64_t i = 0; i < nt; ++i) {
        if (read_str(buf, size, &pos, ts[i].name, sizeof(ts[i].name))) { free(buf); return -13; }
        if (pos + 8 > size) { free(buf); return -14; }
        ts[i].ndim = rd32(buf + pos); pos += 4;
        if (ts[i].ndim > 4) { free(buf); return -15; }
        for (uint32_t d = 0; d < ts[i].ndim; ++d) {
            if (pos + 8 > size) { free(buf); return -16; }
            ts[i].dims[d] = rd64(buf + pos); pos += 8;
        }
        if (pos + 12 > size) { free(buf); return -17; }
        ts[i].type = rd32(buf + pos); pos += 4;
        ts[i].off = rd64(buf + pos); pos += 8;
    }
    uint64_t data_off = (pos + GGUF_ALIGN - 1) & ~(uint64_t)(GGUF_ALIGN - 1);
    REPORT("quant GGUF: ver=%u tensors=%llu kv=%llu weight=%s dim=%u vocab=%u\n",
           ver, (unsigned long long)nt, (unsigned long long)nkv, wtype, dim, vocab);

    const struct tinfo *emb = find(ts, (int)nt, "tok_embeddings.weight");
    const struct tinfo *nrm = find(ts, (int)nt, "norm.weight");
    const struct tinfo *out = find(ts, (int)nt, "output.weight");
    if (!emb || !nrm || !out || strcmp(wtype, "Q6_K") ||
        out->type != GGML_TYPE_Q6_K || emb->type != GGML_TYPE_F32 ||
        nrm->type != GGML_TYPE_F32 || dim != AI_QUANT_REF_DIM ||
        vocab != AI_QUANT_REF_VOCAB || dim % QK_K) {
        REPORT("quant: unsupported tensor layout\n"); free(buf); return -18;
    }
    size_t row = ggml_row_size(GGML_TYPE_Q6_K, dim);
    uint64_t need = out->off + row * vocab;
    if (data_off + need > size) { REPORT("quant: truncated data\n"); free(buf); return -19; }

    /* ---- RMSNorm：F32 输入，与独立 Python 参考同一公式 ---- */
    const uint8_t *eb = buf + data_off + emb->off + (uint64_t)prompt * dim * 4;
    const uint8_t *nb = buf + data_off + nrm->off;
    float *x = (float *)malloc((size_t)dim * sizeof(float));
    float *q8 = (float *)malloc((size_t)dim * sizeof(float));
    void *q8k = malloc(ggml_row_size(GGML_TYPE_Q8_K, dim));
    if (!x || !q8 || !q8k) { free(x); free(q8); free(q8k); free(buf); return -20; }
    double ss = 0.0;
    for (uint32_t j = 0; j < dim; ++j) {
        float v = rdf32(eb + j * 4);
        x[j] = v; ss += (double)v * (double)v;
    }
    float inv = (float)(1.0 / sqrt(ss / dim + 1e-5));
    for (uint32_t j = 0; j < dim; ++j)
        x[j] = x[j] * rdf32(nb + j * 4) * inv;

    /* ---- 上游量化器 + 上游整数点积（P5 接入的 ggml-cpu 后端） ---- */
    TRACE("infer stage NORM\n");
    quantize_row_q8_K(x, q8k, dim);
    const uint8_t *w = buf + data_off + out->off;
    float logits[AI_QUANT_REF_VOCAB];
    int best = 0, matched = 0;
    for (uint32_t r = 0; r < vocab; ++r) {
        float s = 0.0f;
        ggml_vec_dot_q6_K_q8_K((int)dim, &s, 0, w + (size_t)r * row, 0, q8k, 0, 1);
        logits[r] = s;
        if (s > logits[best]) best = (int)r;
        double ref = ai_quant_ref_logits[r];
        double tol = 0.03 * (1.0 + (ref < 0 ? -ref : ref));
        double err = (double)s - ref;
        if (err < 0) err = -err;
        if (err <= tol) ++matched;
        REPORT("  logit[%u]=%+.4f ref=%+.4f\n", r, s, ref);
    }
    TRACE("infer stage DOT\n");
    printf("quant logits vs independent Python ref: %s (%d/%d)\n",
           matched == (int)vocab ? "PASS" : "FAIL", matched, (int)vocab);
    printf("AI OS quant token: %d (Q6_K x Q8_K, upstream ggml vec_dot)\n", best);
    if (best != AI_QUANT_REF_TOKEN) {
        REPORT("quant: token mismatch, expected %d\n", AI_QUANT_REF_TOKEN);
        free(x); free(q8); free(q8k); free(buf);
        return -21;
    }
    free(x); free(q8); free(q8k); free(buf);
    return best;
#undef REPORT
}
