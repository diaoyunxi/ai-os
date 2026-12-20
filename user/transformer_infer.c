/* ==========================================================================
 * P8：带 attention + KV cache 的单层 Transformer 解码
 *      + GGUF tokenizer 数组 + temperature/top-p 采样器
 *
 * 结构（真实 GGUF v3，F32 权重）：
 *   x = RMSNorm(emb[tok], attn_norm)
 *   q/k/v = Wq/Wk/Wv · x                (GEMV)
 *   KV cache append(k,v)                <-- 逐步增长的 cache
 *   head: softmax(q·k_cache/√hd)·v_cache
 *   h = x + Wo·concat(heads)
 *   hn = RMSNorm(h, out_norm)
 *   logits = Wout·hn  -> greedy / EOS 停止
 *
 * 参考 logits、token 序列、采样器结果、tokenizer 编码期望由
 * tools/make_tf_gguf.py 用独立 Python double 重算给出（tf_ref.h），
 * 不调用任何 C/ggml 代码。同一份源码既宿主回归，也交叉进 AI OS
 * 用户态 ELF 在 ring3 实跑。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "tf_ref.h"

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

/* ---------------- tokenizer（GGUF tokenizer.ggml.tokens STRING ARRAY） --------------- */
static char g_tokens[AI_TF_REF_NTOKENS][32];
static int g_ntokens;

static int tokenizer_encode(const char *text, int *out, int cap)
{
    int n = 0, i = 0, len = (int)strlen(text);
    while (i < len) {
        int best = -1, bl = 0;
        for (int t = 0; t < g_ntokens; ++t) {
            int l = (int)strlen(g_tokens[t]);
            if (l > bl && i + l <= len && !strncmp(text + i, g_tokens[t], (size_t)l)) {
                best = t; bl = l;
            }
        }
        if (best < 0 || n >= cap) return -1;
        out[n++] = best; i += bl;
    }
    return n;
}

static int tokenizer_decode(const int *ids, int n, char *out, size_t cap)
{
    size_t used = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < n; ++i) {
        if (ids[i] < 0 || ids[i] >= g_ntokens) return -1;
        size_t l = strlen(g_tokens[ids[i]]);
        if (used + l + 1 > cap) return -1;
        memcpy(out + used, g_tokens[ids[i]], l);
        used += l; out[used] = 0;
    }
    return (int)used;
}

/* ---------------- 采样器：greedy / temperature + top-p ---------------- */
static uint32_t g_rng;
static double rand01(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (double)(g_rng >> 8) / 16777216.0;
}

static int sampler_greedy(const float *logits, int n)
{
    int best = 0;
    for (int i = 1; i < n; ++i) if (logits[i] > logits[best]) best = i;
    return best;
}

/* 与 Python sampler_ref 同算法：/temp -> softmax -> 按 (p desc, idx asc)
   排序累加到 top_p -> 截断集合内按概率累积采样（确定性 LCG） */
static int sampler_top_p(const float *logits, int n, float temp, double top_p,
                         uint32_t seed)
{
    double z[64], p[64];
    int order[64];
    if (n > 64) n = 64;
    double mx = -1e300;
    for (int i = 0; i < n; ++i) { z[i] = (double)logits[i] / temp; if (z[i] > mx) mx = z[i]; }
    double sum = 0.0;
    for (int i = 0; i < n; ++i) { p[i] = exp(z[i] - mx); sum += p[i]; }
    for (int i = 0; i < n; ++i) p[i] /= sum;
    for (int i = 0; i < n; ++i) order[i] = i;
    for (int i = 1; i < n; ++i) {          /* 稳定插入排序 */
        int v = order[i], j = i - 1;
        while (j >= 0 && (p[order[j]] < p[v] ||
               (p[order[j]] == p[v] && order[j] > v))) {
            order[j + 1] = order[j]; --j;
        }
        order[j + 1] = v;
    }
    double cum = 0.0; int nk = 0;
    for (int i = 0; i < n; ++i) {
        cum += p[order[i]]; ++nk;
        if (cum >= top_p) break;
    }
    double tot = 0.0;
    for (int i = 0; i < nk; ++i) tot += p[order[i]];
    g_rng = seed;
    double r = rand01() * tot, acc = 0.0;
    for (int i = 0; i < nk; ++i) {
        acc += p[order[i]];
        if (r < acc) return order[i];
    }
    return order[nk - 1];
}

/* ---------------- 数值内核 ---------------- */
static void rms(const float *raw, const float *nrm, int n, float *out)
{
    double ss = 0.0;
    for (int j = 0; j < n; ++j) ss += (double)raw[j] * raw[j];
    float inv = (float)(1.0 / sqrt(ss / n + 1e-5));
    for (int j = 0; j < n; ++j) out[j] = raw[j] * nrm[j] * inv;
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

/* 返回生成 token 数或负错误码 */
int ai_transformer_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;

    FILE *f = fopen(path, "rb");
    if (!f) { REPORT("tf: open failed: %s\n", path); return -1; }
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

    uint32_t dim = 0, nh = 0, vocab = 0, prompt = 0, eos = 0, max_steps = 0;
    g_ntokens = 0;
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
            else if (!strcmp(key, "ai.vocab")) vocab = v;
            else if (!strcmp(key, "ai.prompt_token")) prompt = v;
            else if (!strcmp(key, "ai.eos_token")) eos = v;
            else if (!strcmp(key, "ai.max_steps")) max_steps = v;
        } else if (vt == 8) {
            char val[128];
            if (read_str(buf, size, &pos, val, sizeof(val))) { free(buf); return -11; }
        } else if (vt == 9) {                 /* GGUF_TYPE_ARRAY */
            if (pos + 12 > size) { free(buf); return -12; }
            uint32_t et = rd32(buf + pos); pos += 4;
            uint64_t cnt = rd64(buf + pos); pos += 8;
            if (et == 8 && !strcmp(key, "tokenizer.ggml.tokens")) {
                for (uint64_t e = 0; e < cnt && e < AI_TF_REF_NTOKENS; ++e)
                    if (read_str(buf, size, &pos, g_tokens[g_ntokens], 32)) { free(buf); return -13; }
                    else ++g_ntokens;
            } else if (et == 8) {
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
    REPORT("tf GGUF: ver=%u tensors=%llu kv=%llu dim=%u heads=%u vocab=%u\n",
           ver, (unsigned long long)nt, (unsigned long long)nkv, dim, nh, vocab);

    if (dim != AI_TF_REF_DIM || nh != AI_TF_REF_NHEAD ||
        vocab != AI_TF_REF_VOCAB || prompt != AI_TF_REF_PROMPT ||
        eos != AI_TF_REF_EOS || max_steps != AI_TF_REF_MAX_STEPS ||
        g_ntokens != AI_TF_REF_NTOKENS || dim % nh) {
        REPORT("tf: metadata mismatch\n"); free(buf); return -22;
    }
    const int D = (int)dim, HD = D / (int)nh, V = (int)vocab;
    static const char *names[] = {
        "tok_embeddings.weight", "attn_norm.weight", "attn_q.weight",
        "attn_k.weight", "attn_v.weight", "attn_o.weight",
        "out_norm.weight", "output.weight"
    };
    const float *w[8];
    for (int i = 0; i < 8; ++i) {
        const struct tinfo *t = find(ts, (int)nt, names[i]);
        if (!t || t->type != 0) { REPORT("tf: missing F32 tensor %s\n", names[i]); free(buf); return -23; }
        uint64_t need = (i == 0 || i == 7) ? (uint64_t)D * V * 4
                      : (i == 1 || i == 6) ? (uint64_t)D * 4 : (uint64_t)D * D * 4;
        if (data_off + t->off + need > size) { REPORT("tf: truncated data\n"); free(buf); return -24; }
        w[i] = (const float *)(const void *)(buf + data_off + t->off);
    }

    /* ---- tokenizer 自测：GGUF tokenizer.ggml.tokens 的 encode/decode roundtrip ---- */
    static const char text[] = "ai os";
    static int enc[32];
    int nenc = tokenizer_encode(text, enc, 32);
    static char back[64];
    int nback = nenc > 0 ? tokenizer_decode(enc, nenc, back, sizeof(back)) : -1;
    int tok_ok = (nenc == AI_TF_REF_ENC_LEN && nback == (int)strlen(text) &&
                  !strcmp(back, text));
    for (int i = 0; i < nenc && i < AI_TF_REF_ENC_LEN; ++i)
        if (enc[i] != ai_tf_ref_enc[i]) tok_ok = 0;
    printf("AI OS tokenizer: encode/decode roundtrip %s (%d tokens)\n",
           tok_ok ? "PASS" : "FAIL", nenc);

    /* ---- 采样器自测：与独立 Python 采样结果逐项比对 ---- */
    static float slog[AI_TF_REF_VOCAB];
    for (int i = 0; i < AI_TF_REF_VOCAB; ++i)
        slog[i] = (float)ai_tf_sampler_logits[i];
    int samp_ok = 0;
    for (int i = 0; i < 3; ++i) {
        float temp = (float)ai_tf_sampler_ref[i][0] / 100.0f;
        double tp = (double)ai_tf_sampler_ref[i][1] / 100.0;
        int got = sampler_top_p(slog, AI_TF_REF_VOCAB, temp, tp,
                                (uint32_t)ai_tf_sampler_seed[i]);
        if (got == ai_tf_sampler_ref[i][2]) ++samp_ok;
    }
    printf("AI OS sampler: temperature+top-p %s (%d/3)\n",
           samp_ok == 3 ? "PASS" : "FAIL", samp_ok);

    /* ---- attention + KV cache decode ---- */
    static float kc[AI_TF_REF_MAX_STEPS][AI_TF_REF_DIM];
    static float vc[AI_TF_REF_MAX_STEPS][AI_TF_REF_DIM];
    static float x[AI_TF_REF_DIM], q[AI_TF_REF_DIM], k[AI_TF_REF_DIM], v[AI_TF_REF_DIM];
    static float o[AI_TF_REF_DIM], a[AI_TF_REF_DIM], h[AI_TF_REF_DIM], hn[AI_TF_REF_DIM];
    static double sc[AI_TF_REF_MAX_STEPS];
    int tok = (int)prompt, nstep = 0, matched = 0, nlogits = 0;

    while (nstep < (int)max_steps) {
        rms(w[0] + (size_t)tok * D, w[1], D, x);
        gemv(w[2], x, D, D, q);
        gemv(w[3], x, D, D, k);
        gemv(w[4], x, D, D, v);
        memcpy(kc[nstep], k, sizeof(float) * (size_t)D);
        memcpy(vc[nstep], v, sizeof(float) * (size_t)D);
        int ncache = nstep + 1;
        for (int hh = 0; hh < (int)nh; ++hh) {
            int lo = hh * HD;
            for (int t = 0; t < ncache; ++t) {
                double s = 0.0;
                for (int j = 0; j < HD; ++j)
                    s += (double)q[lo + j] * (double)kc[t][lo + j];
                sc[t] = s / sqrt((double)HD);
            }
            softmax(sc, ncache);
            for (int j = 0; j < HD; ++j) {
                float s = 0.0f;
                for (int t = 0; t < ncache; ++t) s += (float)sc[t] * vc[t][lo + j];
                o[lo + j] = s;
            }
        }
        gemv(w[5], o, D, D, a);
        for (int j = 0; j < D; ++j) h[j] = x[j] + a[j];
        rms(h, w[6], D, hn);
        float logits[AI_TF_REF_VOCAB];
        gemv(w[7], hn, D, V, logits);
        int best = sampler_greedy(logits, V);
        double scale = 0.0;
        for (int r = 0; r < V; ++r) {
            double av = logits[r] < 0 ? -logits[r] : logits[r];
            if (av > scale) scale = av;
        }
        for (int r = 0; r < V; ++r) {
            double ref = ai_tf_ref_logits[nstep][r];
            double tol = 0.03 * (1.0 + (ref < 0 ? -ref : ref)) + 0.01 * scale;
            double err = (double)logits[r] - ref;
            if (err < 0) err = -err;
            if (err <= tol) ++matched;
            ++nlogits;
        }
        printf("tf step %d: in=%d -> %d (kv_len=%d, logit=%+.3f)\n",
               nstep, tok, best, ncache, logits[best]);
        if (best != ai_tf_ref_seq[nstep]) {
            REPORT("tf: token mismatch at step %d: got %d want %d\n",
                   nstep, best, ai_tf_ref_seq[nstep]);
            printf("transformer logits vs independent Python ref: FAIL\n");
            free(buf); return -25;
        }
        tok = best; ++nstep;
        if (tok == (int)eos) break;
    }
    printf("transformer logits vs independent Python ref: %s (%d/%d)\n",
           matched == nlogits ? "PASS" : "FAIL", matched, nlogits);
    printf("AI OS transformer: attention + KV cache %s (%d tokens)\n",
           nstep == AI_TF_REF_SEQ_LEN ? "PASS" : "FAIL", nstep);
    printf("AI OS transformer tokens: ");
    for (int i = 0; i < AI_TF_REF_SEQ_LEN; ++i)
        printf("%d%s", ai_tf_ref_seq[i],
               i + 1 < AI_TF_REF_SEQ_LEN ? " -> " : "\n");
    if (!tok_ok || samp_ok != 3 || nstep != AI_TF_REF_SEQ_LEN || matched != nlogits) {
        REPORT("tf: selftest mismatch\n"); free(buf); return -26;
    }
    free(buf);
    return nstep;
#undef REPORT
}
