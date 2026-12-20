/* ==========================================================================
 * P7：多步自回归逐 token 解码（greedy 采样器 + EOS 停止）
 *
 * 与 P6 的 ai_quant_infer_run 只出「第一个 token」不同，这里跑完整的
 * decode 循环：每步把上一步 greedy 出来的 token 再喂回
 *   tok_embeddings[token] -> RMSNorm -> quantize_row_q8_K (上游)
 *   -> ggml_vec_dot_q6_K_q8_K (上游整数点积) -> logits -> argmax
 * 直到命中 EOS 或达到 ai.max_steps。
 *
 * 模型是 AI OS 自造的无 attention 单向量模型，因此没有 KV cache；
 * 这一步验证的是真实 LLM 解码循环里「逐位置 logits 一致性 +
 * 采样器 + 停止条件」这一层。参考 logits / token 序列由
 * tools/make_steps_gguf.py 用独立 Python double 反量化累加生成，
 * 不调用任何 ggml/vec_dot 代码，写入 step_ref.h。
 *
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
#include "step_ref.h"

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

/* 返回生成 token 数（>=0）或负错误码 */
int ai_step_infer_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;
    ai_ggml_vecdot_tables_init();

    FILE *f = fopen(path, "rb");
    if (!f) { REPORT("step: open failed: %s\n", path); return -1; }
    if (fseek(f, 0, SEEK_END)) { fclose(f); return -2; }
    long fsz = ftell(f);
    if (fsz <= 0 || fsz > (long)(1ULL << 31)) { fclose(f); return -3; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) { fclose(f); return -4; }
    size_t got = fread(buf, 1, (size_t)fsz, f);
    fclose(f);
    if (got != (size_t)fsz) { free(buf); return -5; }

    uint64_t size = (uint64_t)fsz, pos = 0;
    if (size < 24 || rd32(buf) != 0x46554747u) { free(buf); return -6; }
    uint32_t ver = rd32(buf + 4);
    uint64_t nt = rd64(buf + 8), nkv = rd64(buf + 16);
    pos = 24;
    if (ver != 3 || nt > TENSOR_MAX || nkv > 256) { free(buf); return -7; }

    uint32_t dim = 0, vocab = 0, prompt = 0, eos = 0, max_steps = 0;
    char wtype[64] = "";
    for (uint64_t i = 0; i < nkv; ++i) {
        char key[128];
        if (read_str(buf, size, &pos, key, sizeof(key))) { free(buf); return -8; }
        if (pos + 4 > size) { free(buf); return -9; }
        uint32_t vt = rd32(buf + pos); pos += 4;
        if (vt == 4) {
            if (pos + 4 > size) { free(buf); return -10; }
            uint32_t v = rd32(buf + pos); pos += 4;
            if (!strcmp(key, "ai.dim")) dim = v;
            else if (!strcmp(key, "ai.vocab")) vocab = v;
            else if (!strcmp(key, "ai.prompt_token")) prompt = v;
            else if (!strcmp(key, "ai.eos_token")) eos = v;
            else if (!strcmp(key, "ai.max_steps")) max_steps = v;
        } else if (vt == 8) {
            char val[128];
            if (read_str(buf, size, &pos, val, sizeof(val))) { free(buf); return -11; }
            if (!strcmp(key, "ai.weight_type")) strcpy(wtype, val);
        } else { free(buf); return -12; }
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
    REPORT("step GGUF: ver=%u tensors=%llu kv=%llu weight=%s dim=%u vocab=%u\n",
           ver, (unsigned long long)nt, (unsigned long long)nkv, wtype, dim, vocab);

    const struct tinfo *emb = find(ts, (int)nt, "tok_embeddings.weight");
    const struct tinfo *nrm = find(ts, (int)nt, "norm.weight");
    const struct tinfo *out = find(ts, (int)nt, "output.weight");
    if (!emb || !nrm || !out || strcmp(wtype, "Q6_K") ||
        out->type != GGML_TYPE_Q6_K || emb->type != GGML_TYPE_F32 ||
        nrm->type != GGML_TYPE_F32 || dim != AI_STEP_REF_DIM ||
        vocab != AI_STEP_REF_VOCAB || prompt != AI_STEP_REF_PROMPT ||
        eos != AI_STEP_REF_EOS || max_steps != AI_STEP_REF_MAX_STEPS ||
        dim % QK_K) {
        REPORT("step: unsupported tensor layout / metadata\n"); free(buf); return -18;
    }
    size_t row = ggml_row_size(GGML_TYPE_Q6_K, dim);
    uint64_t need = out->off + row * vocab;
    if (data_off + need > size) { REPORT("step: truncated data\n"); free(buf); return -19; }

    float *x = (float *)malloc((size_t)dim * sizeof(float));
    void *q8k = malloc(ggml_row_size(GGML_TYPE_Q8_K, dim));
    if (!x || !q8k) { free(x); free(q8k); free(buf); return -20; }

    const uint8_t *nb = buf + data_off + nrm->off;
    const uint8_t *w = buf + data_off + out->off;
    int tok = (int)prompt, nstep = 0, matched = 0, nlogits = 0;

    /* ---- decode loop：greedy 采样器 + EOS 停止 ---- */
    while (nstep < (int)max_steps) {
        const uint8_t *eb = buf + data_off + emb->off + (uint64_t)tok * dim * 4;
        double ss = 0.0;
        for (uint32_t j = 0; j < dim; ++j) {
            float v = rdf32(eb + j * 4);
            x[j] = v; ss += (double)v * (double)v;
        }
        float inv = (float)(1.0 / sqrt(ss / dim + 1e-5));
        for (uint32_t j = 0; j < dim; ++j)
            x[j] = x[j] * rdf32(nb + j * 4) * inv;

        quantize_row_q8_K(x, q8k, dim);
        float logits[AI_STEP_REF_VOCAB];
        int best = 0;
        for (uint32_t r = 0; r < vocab; ++r) {
            float s = 0.0f;
            ggml_vec_dot_q6_K_q8_K((int)dim, &s, 0, w + (size_t)r * row, 0, q8k, 0, 1);
            logits[r] = s;
            if (s > logits[best]) best = (int)r;
        }
        /* 容差 = 数值相对误差 + 按整行 logits 尺度给的量化噪声余量：
           Q6_K 权重 + Q8_K 激活都是低比特量化，近零 logits 的绝对误差
           与本行主 logit 的量级成正比，不能只按 |ref| 给 3%。 */
        double scale = 0.0;
        for (uint32_t r = 0; r < vocab; ++r) {
            double a = logits[r] < 0 ? -logits[r] : logits[r];
            if (a > scale) scale = a;
        }
        for (uint32_t r = 0; r < vocab; ++r) {
            double ref = ai_step_ref_logits[nstep][r];
            double tol = 0.03 * (1.0 + (ref < 0 ? -ref : ref)) + 0.01 * scale;
            double err = (double)logits[r] - ref;
            if (err < 0) err = -err;
            if (err <= tol) ++matched;
            ++nlogits;
        }
        printf("step %d: in=%d -> %d (logit=%+.3f)\n",
               nstep, tok, best, logits[best]);
        if (best != ai_step_ref_seq[nstep]) {
            REPORT("step: token mismatch at step %d: got %d want %d\n",
                   nstep, best, ai_step_ref_seq[nstep]);
            printf("step tokens vs independent Python ref: FAIL\n");
            free(x); free(q8k); free(buf);
            return -21;
        }
        tok = best;
        ++nstep;
        if (tok == (int)eos) break;
    }
    printf("step logits vs independent Python ref: %s (%d/%d)\n",
           matched == nlogits ? "PASS" : "FAIL", matched, nlogits);
    printf("AI OS decode: %d tokens, greedy + EOS stop\n", nstep);
    printf("AI OS token sequence: ");
    for (int i = 0; i < AI_STEP_REF_SEQ_LEN; ++i)
        printf("%d%s", ai_step_ref_seq[i],
               i + 1 < AI_STEP_REF_SEQ_LEN ? " -> " : "\n");
    if (nstep != AI_STEP_REF_SEQ_LEN || matched != nlogits) {
        REPORT("step: sequence/logits mismatch\n");
        free(x); free(q8k); free(buf);
        return -22;
    }
    free(x); free(q8k); free(buf);
    return nstep;
#undef REPORT
}
