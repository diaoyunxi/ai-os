/* ==========================================================================
 * P11：元数据驱动的通用 GGUF 推理（不再有架构常量硬编码）
 *
 * 与 P9 的区别：dim / n_head / n_layer / n_ff / vocab / rope_theta /
 * prompt / eos / max_steps 全部经 user/gguf_loader.c 从 GGUF KV 读出；
 * 所有中间缓冲与 KV cache 按读到的维度 malloc；权重按张量名查表取指针
 * （mmap 按需分页，只有真正读到的权重页才分配物理内存）。
 *
 * 同一份代码跑两份不同规格模型，与 tools/make_llama_specs.py 独立 Python
 * double 逐层重算的参考（llama_specs_ref.h）比对逐步 logits 与 token 序列。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "gguf_loader.h"
#include "llama_specs_ref.h"

#define SUFFIX_N 9
static const char *suffix[SUFFIX_N] = {
    "attn_norm.weight", "attn_q.weight", "attn_k.weight", "attn_v.weight",
    "attn_o.weight", "ffn_norm.weight", "ffn_gate.weight", "ffn_up.weight",
    "ffn_down.weight"
};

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

/* 参数化的 RoPE：theta 与 head_dim 都来自 metadata */
static void rope(float *vec, int pos, int nh, int hd, float theta_base)
{
    for (int h = 0; h < nh; ++h) {
        for (int i = 0; i < hd / 2; ++i) {
            double theta = 1.0 / pow((double)theta_base, 2.0 * i / hd);
            double ang = (double)pos * theta;
            double c = (double)cosf((float)ang), sn = (double)sinf((float)ang);
            int a0 = h * hd + 2 * i;
            double a = vec[a0], b = vec[a0 + 1];
            vec[a0] = (float)(a * c - b * sn);
            vec[a0 + 1] = (float)(a * sn + b * c);
        }
    }
}

struct bufs {
    float *x, *xn, *h, *q, *k, *v, *o, *ao, *hn, *fin;
    float *g, *u, *act, *ff, *logits;
    float *kc, *vc;          /* [nl][max_steps][dim] 扁平化 */
    double *sc;
};

static int alloc_bufs(struct bufs *b, int D, int F, int V, int L, int S)
{
    memset(b, 0, sizeof(*b));
    float **p[] = { &b->x, &b->xn, &b->h, &b->q, &b->k, &b->v,
                    &b->o, &b->ao, &b->hn, &b->fin, &b->logits, 0 };
    int dims[] = { D, D, D, D, D, D, D, D, D, D, V, 0 };
    for (int i = 0; p[i]; ++i) {
        *p[i] = (float *)calloc((size_t)dims[i], sizeof(float));
        if (!*p[i]) return -1;
    }
    float **q[] = { &b->g, &b->u, &b->act, &b->ff, 0 };
    int fdims[] = { F, F, F, D, 0 };
    for (int i = 0; q[i]; ++i) {
        *q[i] = (float *)calloc((size_t)fdims[i], sizeof(float));
        if (!*q[i]) return -1;
    }
    size_t cache = (size_t)L * (size_t)S * (size_t)D;
    b->kc = (float *)calloc(cache, sizeof(float));
    b->vc = (float *)calloc(cache, sizeof(float));
    b->sc = (double *)calloc((size_t)S, sizeof(double));
    return (b->kc && b->vc && b->sc) ? 0 : -1;
}
static void free_bufs(struct bufs *b)
{
    float **p[] = { &b->x, &b->xn, &b->h, &b->q, &b->k, &b->v,
                    &b->o, &b->ao, &b->hn, &b->fin, &b->logits,
                    &b->g, &b->u, &b->act, &b->ff, &b->kc, &b->vc, 0 };
    for (int i = 0; p[i]; ++i) { free(*p[i]); *p[i] = (float *)0; }
    free(b->sc); b->sc = (double *)0;
}

static const float *layer_w(const struct gguf *g, int l, int k)
{
    char name[GGUF_NAME_CAP];
    snprintf(name, sizeof(name), "blk.%d.%s", l, suffix[k]);
    uint64_t n = 0;
    return (const float *)gguf_tensor_data(g, name, &n);
}

/* spec: 参考表索引（用于比对）；返回生成 token 数或负错误码 */
int ai_llama_generic_run(const char *path, int spec, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;
    if (spec < 0 || spec >= AI_SPECS) return -1;
    const struct ai_spec_ref *R = &ai_spec_refs[spec];

    struct gguf *g = gguf_open(path);
    if (!g) { REPORT("generic: gguf_open failed: %s\n", path); return -2; }

    /* ---- 元数据全部从文件读，并与独立 Python 生成时的规格核对 ---- */
    uint32_t dim = 0, nh = 0, nl = 0, ff = 0, vocab = 0;
    uint32_t prompt = 0, eos = 0, max_steps = 0;
    float theta = 0.0f;
    char arch[GGUF_STR_CAP];
    int boolv = -1;
    uint32_t et = 0, et2 = 0; uint64_t cnt = 0, cnt2 = 0;
    if (gguf_kv_u32(g, "ai.dim", &dim) ||
        gguf_kv_u32(g, "ai.n_head", &nh) ||
        gguf_kv_u32(g, "ai.n_layer", &nl) ||
        gguf_kv_u32(g, "ai.n_ff", &ff) ||
        gguf_kv_u32(g, "ai.vocab", &vocab) ||
        gguf_kv_u32(g, "ai.prompt_token", &prompt) ||
        gguf_kv_u32(g, "ai.eos_token", &eos) ||
        gguf_kv_u32(g, "ai.max_steps", &max_steps) ||
        gguf_kv_f32(g, "ai.rope_theta", &theta) ||
        gguf_kv_str(g, "general.architecture", arch, sizeof(arch)) ||
        gguf_kv_bool(g, "ai.t_bool", &boolv) ||
        gguf_array_info(g, "ai.t_array_u32", &et2, &cnt2) ||
        gguf_array_info(g, "tokenizer.ggml.tokens", &et, &cnt)) {
        REPORT("generic: metadata KV missing\n"); gguf_close(g); return -3;
    }
    char tok0[64], tokLast[64];
    if (gguf_array_str(g, "tokenizer.ggml.tokens", 0, tok0, sizeof(tok0)) ||
        gguf_array_str(g, "tokenizer.ggml.tokens", cnt - 1, tokLast, sizeof(tokLast))) {
        REPORT("generic: tokenizer array unreadable\n"); gguf_close(g); return -4;
    }
    REPORT("generic GGUF: ver=%u align=%u tensors=%llu kv=%llu dim=%u heads=%u layers=%u ff=%u vocab=%u\n",
           g->version, g->alignment, (unsigned long long)g->n_tensors,
           (unsigned long long)g->n_kv, dim, nh, nl, ff, vocab);
    if (dim != (uint32_t)R->dim || nh != (uint32_t)R->nh ||
        nl != (uint32_t)R->nl || ff != (uint32_t)R->ff ||
        vocab != (uint32_t)R->vocab || prompt != (uint32_t)R->prompt ||
        eos != (uint32_t)R->eos || max_steps != (uint32_t)R->max_steps ||
        theta != R->rope_theta || strcmp(arch, "ai-tiny-llama-generic") ||
        boolv != 1 || et2 != GGUF_TYPE_UINT32 || cnt2 != 4 ||
        et != GGUF_TYPE_STRING || cnt != (uint64_t)vocab ||
        strcmp(tok0, "<pad>") ||
        g->n_tensors != (uint64_t)R->ntensors || g->n_kv != (uint64_t)R->nkv) {
        REPORT("generic: metadata mismatch with reference spec\n");
        gguf_close(g); return -5;
    }
    const int D = (int)dim, HD = D / (int)nh, V = (int)vocab;
    const int F = (int)ff, L = (int)nl, S = (int)max_steps;
    if (!D || !HD || HD % 2 || (int)nh * HD != D || V > AI_SPEC_MAX_VOCAB ||
        S > AI_SPEC_MAX_STEPS || L > 16) {
        REPORT("generic: unsupported dimensions\n"); gguf_close(g); return -6;
    }
    const float *emb = (const float *)gguf_tensor_data(g, "tok_embeddings.weight", (uint64_t *)0);
    const float *onrm = (const float *)gguf_tensor_data(g, "out_norm.weight", (uint64_t *)0);
    const float *wout = (const float *)gguf_tensor_data(g, "output.weight", (uint64_t *)0);
    if (!emb || !onrm || !wout) {
        REPORT("generic: missing global tensor\n"); gguf_close(g); return -7;
    }
    static const float *W[16][SUFFIX_N];
    memset(W, 0, sizeof(W));
    for (int l = 0; l < L; ++l)
        for (int k = 0; k < SUFFIX_N; ++k) {
            W[l][k] = layer_w(g, l, k);
            if (!W[l][k]) {
                REPORT("generic: missing blk tensor\n"); gguf_close(g); return -8;
            }
        }

    struct bufs b;
    if (alloc_bufs(&b, D, F, V, L, S)) {
        REPORT("generic: malloc failed\n"); gguf_close(g); return -9;
    }
    int tok = (int)prompt, nstep = 0, matched = 0, nlogits = 0;
    while (nstep < S) {
        memcpy(b.x, emb + (size_t)tok * D, sizeof(float) * (size_t)D);
        int ncache = nstep + 1;
        for (int l = 0; l < L; ++l) {
            rms(b.x, W[l][0], D, b.xn);
            gemv(W[l][1], b.xn, D, D, b.q);
            gemv(W[l][2], b.xn, D, D, b.k);
            gemv(W[l][3], b.xn, D, D, b.v);
            rope(b.q, nstep, (int)nh, HD, theta);
            rope(b.k, nstep, (int)nh, HD, theta);
            size_t cbase = ((size_t)l * (size_t)S + (size_t)nstep) * (size_t)D;
            memcpy(b.kc + cbase, b.k, sizeof(float) * (size_t)D);
            memcpy(b.vc + cbase, b.v, sizeof(float) * (size_t)D);
            for (int hh = 0; hh < (int)nh; ++hh) {
                int lo = hh * HD;
                for (int t = 0; t < ncache; ++t) {
                    size_t tb = ((size_t)l * (size_t)S + (size_t)t) * (size_t)D;
                    double acc = 0.0;
                    for (int j = 0; j < HD; ++j)
                        acc += (double)b.q[lo + j] * (double)b.kc[tb + lo + j];
                    b.sc[t] = acc / sqrt((double)HD);
                }
                softmax(b.sc, ncache);
                for (int j = 0; j < HD; ++j) {
                    float acc = 0.0f;
                    for (int t = 0; t < ncache; ++t) {
                        size_t tb = ((size_t)l * (size_t)S + (size_t)t) * (size_t)D;
                        acc += (float)b.sc[t] * b.vc[tb + lo + j];
                    }
                    b.o[lo + j] = acc;
                }
            }
            gemv(W[l][4], b.o, D, D, b.ao);
            for (int j = 0; j < D; ++j) b.h[j] = b.xn[j] + b.ao[j];
            rms(b.h, W[l][5], D, b.hn);
            gemv(W[l][6], b.hn, D, F, b.g);
            gemv(W[l][7], b.hn, D, F, b.u);
            for (int j = 0; j < F; ++j) b.act[j] = silu(b.g[j]) * b.u[j];
            gemv(W[l][8], b.act, F, D, b.ff);
            for (int j = 0; j < D; ++j) b.x[j] = b.h[j] + b.ff[j];
        }
        rms(b.x, onrm, D, b.fin);
        gemv(wout, b.fin, D, V, b.logits);
        int best = 0;
        for (int r = 1; r < V; ++r) if (b.logits[r] > b.logits[best]) best = r;
        double scale = 0.0;
        for (int r = 0; r < V; ++r) {
            double av = b.logits[r] < 0 ? -b.logits[r] : b.logits[r];
            if (av > scale) scale = av;
        }
        for (int r = 0; r < V; ++r) {
            double ref = R->logits[nstep][r];
            double tol = 0.03 * (1.0 + (ref < 0 ? -ref : ref)) + 0.02 * scale;
            double err = (double)b.logits[r] - ref;
            if (err < 0) err = -err;
            if (err <= tol) ++matched;
            ++nlogits;
        }
        printf("generic step %d: in=%d -> %d (pos=%d kv_len=%d logit=%+.3f)\n",
               nstep, tok, best, nstep, ncache, b.logits[best]);
        if (best != R->seq[nstep]) {
            REPORT("generic: token mismatch step %d: got %d want %d\n",
                   nstep, best, R->seq[nstep]);
            printf("generic logits vs independent Python ref: FAIL\n");
            free_bufs(&b); gguf_close(g); return -10;
        }
        tok = best; ++nstep;
        if (tok == (int)eos) break;
    }
    printf("generic logits vs independent Python ref: %s (%d/%d)\n",
           matched == nlogits ? "PASS" : "FAIL", matched, nlogits);
    int ok = (nstep == R->seq_len && matched == nlogits);
    printf("AI OS generic GGUF: %s (spec %c dim=%d layers=%d ff=%d vocab=%d, %d tokens)\n",
           ok ? "PASS" : "FAIL", 'a' + spec, D, L, F, V, nstep);
    free_bufs(&b);
    gguf_close(g);
    if (!ok) { REPORT("generic: selftest mismatch\n"); return -11; }
    return nstep;
#undef REPORT
}
