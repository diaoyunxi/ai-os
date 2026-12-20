/* ==========================================================================
 * P9：2 层 Llama 风格 Transformer 解码
 *      RoPE + 多层 KV cache + SwiGLU FFN + 双残差
 *
 * 每层：RMSNorm -> Wq/Wk/Wv -> RoPE(q,k,pos) -> 多头 causal attention
 *       (KV cache) -> Wo -> 残差 -> RMSNorm -> SiLU(Wgate·x)·(Wup·x)
 *       -> Wdown -> 残差
 * 末层后 RMSNorm(out_norm) -> Wout -> logits -> greedy / EOS 停止。
 *
 * 真实 GGUF v3（21 张量 F32，含 ARRAY/STRING 与 FLOAT32 KV 类型）；
 * 参考 logits 与 token 序列由 tools/make_llama_gguf.py 独立 Python double
 * 逐层重算给出（llama_ref.h），不调用任何 C/ggml 代码。
 * 同一份源码既宿主回归，也交叉进 AI OS 用户态 ELF 在 ring3 实跑。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "llama_ref.h"

#define TENSOR_MAX 64
#define GGUF_ALIGN 32
#define NT_PER_LAYER 10

static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t rd64(const uint8_t *p)
{ return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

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

/* ---------------- 数值内核 ---------------- */
static void rms(const float *x, const float *nrm, int n, float *out)
{
    double ss = 0.0;
    for (int j = 0; j < n; ++j) ss += (double)x[j] * x[j];
    float inv = (float)(1.0 / sqrt(ss / n + 1e-5));
    for (int j = 0; j < n; ++j) out[j] = x[j] * nrm[j] * inv;
}
static void gemv(const float *mat, const float *x, int n, int rows, float *out)
{
    for (int i = 0; i < rows; ++i) {
        float s = 0.0f;
        for (int j = 0; j < n; ++j) s += mat[(size_t)i * n + j] * x[j];
        out[i] = s;
    }
}
static void softmax(double *v, int n)
{
    double mx = v[0];
    for (int i = 1; i < n; ++i) if (v[i] > mx) mx = v[i];
    double z = 0.0;
    for (int i = 0; i < n; ++i) { v[i] = exp(v[i] - mx); z += v[i]; }
    for (int i = 0; i < n; ++i) v[i] /= z;
}
static float silu(float z) { return z / (1.0f + (float)exp(-(double)z)); }

/* 标准 RoPE：每个 head 内相邻两维一组按 pos*theta_i 旋转，与 Python 同式 */
static void rope(float *vec, int pos)
{
    const int HD = AI_LLAMA_REF_HEADDIM;
    for (int h = 0; h < AI_LLAMA_REF_NHEAD; ++h) {
        for (int i = 0; i < HD / 2; ++i) {
            double theta = 1.0 / pow(AI_LLAMA_REF_ROPE_THETA, 2.0 * i / HD);
            double ang = (double)pos * theta;
            double c = (double)cosf((float)ang), sn = (double)sinf((float)ang);
            int a0 = h * HD + 2 * i;
            double a = vec[a0], b = vec[a0 + 1];
            vec[a0] = (float)(a * c - b * sn);
            vec[a0 + 1] = (float)(a * sn + b * c);
        }
    }
}
static int sampler_greedy(const float *logits, int n)
{
    int best = 0;
    for (int i = 1; i < n; ++i) if (logits[i] > logits[best]) best = i;
    return best;
}

/* 每层 10 张量顺序 */
static const char *layer_suffix[NT_PER_LAYER] = {
    "attn_norm.weight", "attn_q.weight", "attn_k.weight", "attn_v.weight",
    "attn_o.weight", "ffn_norm.weight", "ffn_gate.weight", "ffn_up.weight",
    "ffn_down.weight", "out_norm.weight"
};

/* 返回生成 token 数或负错误码 */
int ai_llama_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;

    FILE *f = fopen(path, "rb");
    if (!f) { REPORT("llama: open failed: %s\n", path); return -1; }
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

    uint32_t dim = 0, nh = 0, nl = 0, nff = 0, vocab = 0;
    uint32_t prompt = 0, eos = 0, max_steps = 0;
    float rope_theta = 0.0f;
    for (uint64_t i = 0; i < nkv; ++i) {
        char key[128];
        if (read_str(buf, size, &pos, key, sizeof(key))) { free(buf); return -8; }
        if (pos + 4 > size) { free(buf); return -9; }
        uint32_t vt = rd32(buf + pos); pos += 4;
        if (vt == 4) {
            if (pos + 4 > size) { free(buf); return -10; }
            uint32_t v = rd32(buf + pos); pos += 4;
            if (!strcmp(key, "ai.dim")) dim = v;
            else if (!strcmp(key, "ai.n_head")) nh = v;
            else if (!strcmp(key, "ai.n_layer")) nl = v;
            else if (!strcmp(key, "ai.n_ff")) nff = v;
            else if (!strcmp(key, "ai.vocab")) vocab = v;
            else if (!strcmp(key, "ai.prompt_token")) prompt = v;
            else if (!strcmp(key, "ai.eos_token")) eos = v;
            else if (!strcmp(key, "ai.max_steps")) max_steps = v;
        } else if (vt == 8) {
            char val[128];
            if (read_str(buf, size, &pos, val, sizeof(val))) { free(buf); return -11; }
        } else if (vt == 6) {                  /* GGUF_TYPE_FLOAT32 */
            if (pos + 4 > size) { free(buf); return -12; }
            uint32_t u = rd32(buf + pos); pos += 4;
            memcpy(&rope_theta, &u, 4);
        } else if (vt == 9) {                 /* GGUF_TYPE_ARRAY */
            if (pos + 12 > size) { free(buf); return -13; }
            uint32_t et = rd32(buf + pos); pos += 4;
            uint64_t cnt = rd64(buf + pos); pos += 8;
            if (et == 8) {
                for (uint64_t e = 0; e < cnt; ++e) {
                    char tmp[128];
                    if (read_str(buf, size, &pos, tmp, sizeof(tmp))) { free(buf); return -14; }
                }
            } else { free(buf); return -15; }
        } else { free(buf); return -16; }
    }
    static struct tinfo ts[TENSOR_MAX];
    memset(ts, 0, sizeof(ts));
    for (uint64_t i = 0; i < nt; ++i) {
        if (read_str(buf, size, &pos, ts[i].name, sizeof(ts[i].name))) { free(buf); return -17; }
        if (pos + 8 > size) { free(buf); return -18; }
        ts[i].ndim = rd32(buf + pos); pos += 4;
        if (ts[i].ndim > 4) { free(buf); return -19; }
        for (uint32_t d = 0; d < ts[i].ndim; ++d) {
            if (pos + 8 > size) { free(buf); return -20; }
            ts[i].dims[d] = rd64(buf + pos); pos += 8;
        }
        if (pos + 12 > size) { free(buf); return -21; }
        ts[i].type = rd32(buf + pos); pos += 4;
        ts[i].off = rd64(buf + pos); pos += 8;
    }
    uint64_t data_off = (pos + GGUF_ALIGN - 1) & ~(uint64_t)(GGUF_ALIGN - 1);
    REPORT("llama GGUF: ver=%u tensors=%llu kv=%llu dim=%u heads=%u layers=%u ff=%u vocab=%u\n",
           ver, (unsigned long long)nt, (unsigned long long)nkv, dim, nh, nl, nff, vocab);

    if (dim != AI_LLAMA_REF_DIM || nh != AI_LLAMA_REF_NHEAD ||
        nl != AI_LLAMA_REF_NLAYER || nff != AI_LLAMA_REF_NFF ||
        vocab != AI_LLAMA_REF_VOCAB || prompt != AI_LLAMA_REF_PROMPT ||
        eos != AI_LLAMA_REF_EOS || max_steps != AI_LLAMA_REF_MAX_STEPS ||
        rope_theta != (float)AI_LLAMA_REF_ROPE_THETA) {
        REPORT("llama: metadata mismatch\n"); free(buf); return -22;
    }
    const int D = (int)dim, HD = D / (int)nh, V = (int)vocab;
    const int F = (int)nff, L = (int)nl;

    const float *emb = 0, *onrm = 0, *wout = 0;
    static const float *W[AI_LLAMA_REF_NLAYER][NT_PER_LAYER];
    memset(W, 0, sizeof(W));
    for (uint64_t i = 0; i < nt; ++i) {
        if (ts[i].type != 0) { REPORT("llama: non-F32 tensor\n"); free(buf); return -23; }
        const float *p = (const float *)(const void *)(buf + data_off + ts[i].off);
        if (!strcmp(ts[i].name, "tok_embeddings.weight")) emb = p;
        else if (!strcmp(ts[i].name, "out_norm.weight")) onrm = p;
        else if (!strcmp(ts[i].name, "output.weight")) wout = p;
        else if (!strncmp(ts[i].name, "blk.", 4)) {
            int l = ts[i].name[4] - '0';
            if (l >= 0 && l < L && ts[i].name[5] == '.') {
                const char *suf = ts[i].name + 6;
                for (int k = 0; k < NT_PER_LAYER - 1; ++k)
                    if (!strcmp(suf, layer_suffix[k])) { W[l][k] = p; break; }
            }
        }
    }
    if (!emb || !onrm || !wout) { REPORT("llama: missing global tensor\n"); free(buf); return -24; }
    for (int l = 0; l < L; ++l)
        for (int k = 0; k < NT_PER_LAYER - 1; ++k)
            if (!W[l][k]) { REPORT("llama: missing blk tensor\n"); free(buf); return -25; }
    /* 边界：按每个张量 dims 乘积算实际字节数，off + 实际大小不得越界 */
    for (uint64_t i = 0; i < nt; ++i) {
        uint64_t n = 1;
        for (uint32_t d = 0; d < ts[i].ndim; ++d) n *= ts[i].dims[d];
        if (data_off + ts[i].off + n * 4 > size) {
            REPORT("llama: truncated data\n"); free(buf); return -26;
        }
    }

    /* ---- 多层 attention + KV cache + SwiGLU decode ---- */
    static float kc[AI_LLAMA_REF_NLAYER][AI_LLAMA_REF_MAX_STEPS][AI_LLAMA_REF_DIM];
    static float vc[AI_LLAMA_REF_NLAYER][AI_LLAMA_REF_MAX_STEPS][AI_LLAMA_REF_DIM];
    static float x[AI_LLAMA_REF_DIM], xn[AI_LLAMA_REF_DIM], h[AI_LLAMA_REF_DIM];
    static float q[AI_LLAMA_REF_DIM], k[AI_LLAMA_REF_DIM], v[AI_LLAMA_REF_DIM];
    static float o[AI_LLAMA_REF_DIM], ao[AI_LLAMA_REF_DIM], hn[AI_LLAMA_REF_DIM];
    static float g[AI_LLAMA_REF_NFF], u[AI_LLAMA_REF_NFF], act[AI_LLAMA_REF_NFF];
    static float ff[AI_LLAMA_REF_DIM], fin[AI_LLAMA_REF_DIM];
    static double sc[AI_LLAMA_REF_MAX_STEPS];
    int tok = (int)prompt, nstep = 0, matched = 0, nlogits = 0;

    while (nstep < (int)max_steps) {
        memcpy(x, emb + (size_t)tok * D, sizeof(float) * (size_t)D);
        int ncache = nstep + 1;
        for (int l = 0; l < L; ++l) {
            rms(x, W[l][0], D, xn);
            gemv(W[l][1], xn, D, D, q);
            gemv(W[l][2], xn, D, D, k);
            gemv(W[l][3], xn, D, D, v);
            rope(q, nstep);
            rope(k, nstep);
            memcpy(kc[l][nstep], k, sizeof(float) * (size_t)D);
            memcpy(vc[l][nstep], v, sizeof(float) * (size_t)D);
            for (int hh = 0; hh < (int)nh; ++hh) {
                int lo = hh * HD;
                for (int t = 0; t < ncache; ++t) {
                    double s = 0.0;
                    for (int j = 0; j < HD; ++j)
                        s += (double)q[lo + j] * (double)kc[l][t][lo + j];
                    sc[t] = s / sqrt((double)HD);
                }
                softmax(sc, ncache);
                for (int j = 0; j < HD; ++j) {
                    float s = 0.0f;
                    for (int t = 0; t < ncache; ++t)
                        s += (float)sc[t] * vc[l][t][lo + j];
                    o[lo + j] = s;
                }
            }
            gemv(W[l][4], o, D, D, ao);
            for (int j = 0; j < D; ++j) h[j] = xn[j] + ao[j];   /* 残差 1 */
            rms(h, W[l][5], D, hn);
            gemv(W[l][6], hn, D, F, g);
            gemv(W[l][7], hn, D, F, u);
            for (int j = 0; j < F; ++j) act[j] = silu(g[j]) * u[j];  /* SwiGLU */
            gemv(W[l][8], act, F, D, ff);
            for (int j = 0; j < D; ++j) x[j] = h[j] + ff[j];      /* 残差 2 */
        }
        rms(x, onrm, D, fin);
        float logits[AI_LLAMA_REF_VOCAB];
        gemv(wout, fin, D, V, logits);
        int best = sampler_greedy(logits, V);
        double scale = 0.0;
        for (int r = 0; r < V; ++r) {
            double av = logits[r] < 0 ? -logits[r] : logits[r];
            if (av > scale) scale = av;
        }
        for (int r = 0; r < V; ++r) {
            double ref = ai_llama_ref_logits[nstep][r];
            double tol = 0.03 * (1.0 + (ref < 0 ? -ref : ref)) + 0.02 * scale;
            double err = (double)logits[r] - ref;
            if (err < 0) err = -err;
            if (err <= tol) ++matched;
            ++nlogits;
        }
        printf("llama step %d: in=%d -> %d (RoPE pos=%d, kv_len=%d, logit=%+.3f)\n",
               nstep, tok, best, nstep, ncache, logits[best]);
        if (best != ai_llama_ref_seq[nstep]) {
            REPORT("llama: token mismatch at step %d: got %d want %d\n",
                   nstep, best, ai_llama_ref_seq[nstep]);
            printf("llama logits vs independent Python ref: FAIL\n");
            free(buf); return -27;
        }
        tok = best; ++nstep;
        if (tok == (int)eos) break;
    }
    printf("llama logits vs independent Python ref: %s (%d/%d)\n",
           matched == nlogits ? "PASS" : "FAIL", matched, nlogits);
    printf("AI OS llama: 2-layer RoPE + SwiGLU + KV cache %s (%d tokens)\n",
           nstep == AI_LLAMA_REF_SEQ_LEN ? "PASS" : "FAIL", nstep);
    printf("AI OS llama tokens: ");
    for (int i = 0; i < AI_LLAMA_REF_SEQ_LEN; ++i)
        printf("%d%s", ai_llama_ref_seq[i],
               i + 1 < AI_LLAMA_REF_SEQ_LEN ? " -> " : "\n");
    if (nstep != AI_LLAMA_REF_SEQ_LEN || matched != nlogits) {
        REPORT("llama: selftest mismatch\n"); free(buf); return -28;
    }
    free(buf);
    return nstep;
#undef REPORT
}
