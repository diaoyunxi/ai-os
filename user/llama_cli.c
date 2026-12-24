/* ==========================================================================
 * P26：llama-cli 全链路（llama-model / llama-context / llama-graph / llama-sampler）
 *
 * 配套实现，不是上游源码；四层对象的职责划分对齐 llama.cpp：
 *   llama_model   : 从 GGUF 加载元信息 / tokenizer / 8 个 F32 权重张量
 *   llama_context : 持有 KV cache 与 pos，单步 decode(token)
 *   llama_graph   : 每步用**上游 ggml 真实算子**建 cgraph 执行输出头
 *                   (rms_norm -> mul(out_norm) -> mul_mat(output.weight))
 *                   并走 ggml_graph_plan / ggml_graph_compute
 *   llama_sampler : 链 temp -> softmax -> top_p -> dist，语义逐项对齐
 *                   上游 llama-sampler.cpp 的 temp_impl / softmax_impl /
 *                   top_k_impl / dist（llama_sample_dist）
 *   llama-cli     : prompt -> encode -> decode loop(EOS stop) -> detokenize
 *
 * 期望值来自 user/tf_ref.h（由 tools/make_tf_gguf.py 用独立 Python double
 * 重算，不调用任何 C/ggml 代码）：参考 logits、token 序列、采样器 3 组结果。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "ggml.h"
#include "ggml-cpu.h"
#include "tf_ref.h"

#define TENSOR_MAX 64
#define GGUF_ALIGN 32

/* ---------------- GGUF 读取小工具 ---------------- */
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
static int read_str(const uint8_t *buf, uint64_t size, uint64_t *pos,
                    char *out, size_t cap)
{
    if (*pos + 8 > size) return -1;
    uint64_t n = rd64(buf + *pos); *pos += 8;
    if (n >= cap || *pos + n > size) return -1;
    memcpy(out, buf + *pos, (size_t)n); out[n] = 0; *pos += n;
    return 0;
}

struct tinfo {
    char name[128];
    uint32_t ndim;
    uint64_t dims[4];
    uint32_t type;
    uint64_t off;
};

/* ---------------- llama_model ---------------- */
struct ai_llama_model {
    uint8_t *buf;                 /* 整个 GGUF 文件 */
    uint64_t size;
    uint32_t dim, nh, vocab, prompt, eos, max_steps;
    char tokens[AI_TF_REF_NTOKENS][32];
    int ntokens;
    const float *w[8];            /* 8 个权重张量的视图 */
    uint64_t data_off;
};
static const char *WNAMES[8] = {
    "tok_embeddings.weight", "attn_norm.weight", "attn_q.weight",
    "attn_k.weight", "attn_v.weight", "attn_o.weight",
    "out_norm.weight", "output.weight"
};
static const struct tinfo *tfind(const struct tinfo *ts, int n, const char *name)
{
    for (int i = 0; i < n; ++i) if (!strcmp(ts[i].name, name)) return &ts[i];
    return NULL;
}

static int model_load(struct ai_llama_model *m, const char *path)
{
    memset(m, 0, sizeof(*m));
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return -2; }
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsz <= 0 || fsz > (long)(1ULL << 31)) { fclose(f); return -3; }
    m->buf = (uint8_t *)malloc((size_t)fsz);
    if (!m->buf) { fclose(f); return -4; }
    size_t got = fread(m->buf, 1, (size_t)fsz, f);
    fclose(f);
    if (got != (size_t)fsz) return -5;
    m->size = (uint64_t)fsz;

    const uint8_t *b = m->buf;
    uint64_t pos = 0;
    if (m->size < 24 || rd32(b) != 0x46554747u) return -6;
    uint32_t ver = rd32(b + 4);
    uint64_t nt = rd64(b + 8), nkv = rd64(b + 16);
    pos = 24;
    if (ver != 3 || nt > TENSOR_MAX || nkv > 256) return -7;
    for (uint64_t i = 0; i < nkv; ++i) {
        char key[128];
        if (read_str(b, m->size, &pos, key, sizeof(key))) return -8;
        if (pos + 4 > m->size) return -9;
        uint32_t vt = rd32(b + pos); pos += 4;
        if (vt == 4) {
            if (pos + 4 > m->size) return -10;
            uint32_t v = rd32(b + pos); pos += 4;
            if (!strcmp(key, "ai.dim")) m->dim = v;
            else if (!strcmp(key, "ai.n_head")) m->nh = v;
            else if (!strcmp(key, "ai.vocab")) m->vocab = v;
            else if (!strcmp(key, "ai.prompt_token")) m->prompt = v;
            else if (!strcmp(key, "ai.eos_token")) m->eos = v;
            else if (!strcmp(key, "ai.max_steps")) m->max_steps = v;
        } else if (vt == 8) {
            char val[128];
            if (read_str(b, m->size, &pos, val, sizeof(val))) return -11;
        } else if (vt == 9) {
            if (pos + 12 > m->size) return -12;
            uint32_t et = rd32(b + pos); pos += 4;
            uint64_t cnt = rd64(b + pos); pos += 8;
            if (et == 8 && !strcmp(key, "tokenizer.ggml.tokens")) {
                for (uint64_t e = 0; e < cnt && e < AI_TF_REF_NTOKENS; ++e)
                    if (read_str(b, m->size, &pos, m->tokens[m->ntokens], 32)) return -13;
                    else ++m->ntokens;
            } else if (et == 8) {
                for (uint64_t e = 0; e < cnt; ++e) {
                    char tmp[128];
                    if (read_str(b, m->size, &pos, tmp, sizeof(tmp))) return -14;
                }
            } else return -15;
        } else return -16;
    }
    static struct tinfo ts[TENSOR_MAX];
    memset(ts, 0, sizeof(ts));
    for (uint64_t i = 0; i < nt; ++i) {
        if (read_str(b, m->size, &pos, ts[i].name, sizeof(ts[i].name))) return -17;
        if (pos + 8 > m->size) return -18;
        ts[i].ndim = rd32(b + pos); pos += 4;
        if (ts[i].ndim > 4) return -19;
        for (uint32_t d = 0; d < ts[i].ndim; ++d) {
            if (pos + 8 > m->size) return -20;
            ts[i].dims[d] = rd64(b + pos); pos += 8;
        }
        if (pos + 12 > m->size) return -21;
        ts[i].type = rd32(b + pos); pos += 4;
        ts[i].off = rd64(b + pos); pos += 8;
    }
    m->data_off = (pos + GGUF_ALIGN - 1) & ~(uint64_t)(GGUF_ALIGN - 1);
    const int D = (int)m->dim, V = (int)m->vocab;
    for (int i = 0; i < 8; ++i) {
        const struct tinfo *t = tfind(ts, (int)nt, WNAMES[i]);
        if (!t || t->type != 0) return -23;
        uint64_t need = (i == 0 || i == 7) ? (uint64_t)D * V * 4
                      : (i == 1 || i == 6) ? (uint64_t)D * 4 : (uint64_t)D * D * 4;
        if (m->data_off + t->off + need > m->size) return -24;
        m->w[i] = (const float *)(const void *)(b + m->data_off + t->off);
    }
    return 0;
}
static void model_free(struct ai_llama_model *m) { free(m->buf); memset(m, 0, sizeof(*m)); }

/* ---------------- llama_context ---------------- */
struct ai_llama_context {
    const struct ai_llama_model *m;
    int pos;                       /* 已 decode 的 token 数 = n_past */
    float kc[AI_TF_REF_MAX_STEPS][AI_TF_REF_DIM];
    float vc[AI_TF_REF_MAX_STEPS][AI_TF_REF_DIM];
    int graph_nodes;              /* 最近一步的 cgraph 节点数 */
    int graph_status;             /* 最近一步 ggml_graph_compute 状态 */
};
static void ctx_init(struct ai_llama_context *c, const struct ai_llama_model *m)
{
    memset(c, 0, sizeof(*c)); c->m = m;
}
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

/* ---------------- llama_graph：上游 ggml cgraph 真实执行输出头 ---------------- */
/* 与 Python 参考的 rms(h, out_norm) -> Wout·hn 完全同构：
   ggml_rms_norm(h, eps) -> ggml_mul(..., out_norm) -> ggml_mul_mat(Wout, hn) */
static int graph_logits(struct ai_llama_context *c, const float *h, float *logits)
{
    const struct ai_llama_model *m = c->m;
    const int D = (int)m->dim, V = (int)m->vocab;
    struct ggml_init_params ip = { 1024 * 1024, NULL, false };
    struct ggml_context *g = ggml_init(ip);
    if (!g) return -1;

    struct ggml_tensor *th = ggml_new_tensor_1d(g, GGML_TYPE_F32, D);
    struct ggml_tensor *tn = ggml_new_tensor_1d(g, GGML_TYPE_F32, D);
    struct ggml_tensor *tw = ggml_new_tensor_2d(g, GGML_TYPE_F32, D, V);
    if (!th || !tn || !tw) { ggml_free(g); return -2; }
    for (int i = 0; i < D; ++i) {
        ggml_set_f32_1d(th, i, h[i]);
        ggml_set_f32_1d(tn, i, m->w[6][i]);
    }
    for (int r = 0; r < V; ++r)
        for (int k = 0; k < D; ++k)
            ggml_set_f32_nd(tw, k, r, 0, 0, m->w[7][(size_t)r * D + k]);

    struct ggml_tensor *rn = ggml_rms_norm(g, th, 1e-5f);
    struct ggml_tensor *hn = ggml_mul(g, rn, tn);
    struct ggml_tensor *out = ggml_mul_mat(g, tw, hn);
    struct ggml_cgraph *gf = ggml_new_graph(g);
    ggml_build_forward_expand(gf, out);
    c->graph_nodes = ggml_graph_n_nodes(gf);

    struct ggml_cplan plan = ggml_graph_plan(gf, 1, NULL);
    if (plan.work_size) {
        plan.work_data = (uint8_t *)malloc(plan.work_size);
        if (plan.work_data) memset(plan.work_data, 0, plan.work_size);
    }
    enum ggml_status st = ggml_graph_compute(gf, &plan);
    c->graph_status = (int)st;
    if (st == GGML_STATUS_SUCCESS) {
        for (int i = 0; i < V; ++i)
            logits[i] = ggml_get_f32_nd(out, i, 0, 0, 0);
    }
    free(plan.work_data);
    ggml_free(g);
    return st == GGML_STATUS_SUCCESS ? 0 : -3;
}

/* 单步 decode：attention + KV cache，输出头交给 llama_graph 层 */
static int ctx_decode(struct ai_llama_context *c, int tok, float *logits)
{
    const struct ai_llama_model *m = c->m;
    const int D = (int)m->dim, HD = D / (int)m->nh, V = (int)m->vocab;
    if (c->pos >= AI_TF_REF_MAX_STEPS) return -1;
    static float x[AI_TF_REF_DIM], q[AI_TF_REF_DIM], k[AI_TF_REF_DIM], v[AI_TF_REF_DIM];
    static float o[AI_TF_REF_DIM], a[AI_TF_REF_DIM], h[AI_TF_REF_DIM];
    static double sc[AI_TF_REF_MAX_STEPS];

    rms(m->w[0] + (size_t)tok * D, m->w[1], D, x);
    gemv(m->w[2], x, D, D, q);
    gemv(m->w[3], x, D, D, k);
    gemv(m->w[4], x, D, D, v);
    memcpy(c->kc[c->pos], k, sizeof(float) * (size_t)D);
    memcpy(c->vc[c->pos], v, sizeof(float) * (size_t)D);
    int ncache = c->pos + 1;
    for (int hh = 0; hh < (int)m->nh; ++hh) {
        int lo = hh * HD;
        for (int t = 0; t < ncache; ++t) {
            double s = 0.0;
            for (int j = 0; j < HD; ++j)
                s += (double)q[lo + j] * (double)c->kc[t][lo + j];
            sc[t] = s / sqrt((double)HD);
        }
        softmax(sc, ncache);
        for (int j = 0; j < HD; ++j) {
            float s = 0.0f;
            for (int t = 0; t < ncache; ++t) s += (float)sc[t] * c->vc[t][lo + j];
            o[lo + j] = s;
        }
    }
    gemv(m->w[5], o, D, D, a);
    for (int j = 0; j < D; ++j) h[j] = x[j] + a[j];
    if (graph_logits(c, h, logits)) return -2;
    ++c->pos;
    return 0;
}

/* ---------------- llama_sampler：链，语义对齐上游 llama-sampler.cpp ---------------- */
struct ai_cand { int id; float logit; float p; };
/* llama_sampler_temp_impl */
static void samp_temp(struct ai_cand *c, int n, float temp)
{
    if (temp <= 0.0f) {
        int mi = 0; float ml = c[0].logit;
        for (int i = 1; i < n; ++i) {
            if (c[i].logit > ml) { c[mi].logit = -INFINITY; mi = i; ml = c[i].logit; }
            else c[i].logit = -INFINITY;
        }
        return;
    }
    for (int i = 0; i < n; ++i) c[i].logit /= temp;
}
/* llama_sampler_softmax_impl（do_sort=false 分支的 max_l/cum_sum 语义） */
static void samp_softmax(struct ai_cand *c, int n)
{
    float ml = c[0].logit;
    for (int i = 1; i < n; ++i) if (c[i].logit > ml) ml = c[i].logit;
    float sum = 0.f;
    for (int i = 0; i < n; ++i) { c[i].p = expf(c[i].logit - ml); sum += c[i].p; }
    for (int i = 0; i < n; ++i) c[i].p /= sum;
}
/* llama_token_data_array_partial_sort_inplace：按 (p desc, id asc) */
static void samp_sort(struct ai_cand *c, int n)
{
    for (int i = 1; i < n; ++i) {
        struct ai_cand t = c[i]; int j = i - 1;
        while (j >= 0 && (c[j].p < t.p || (c[j].p == t.p && c[j].id > t.id))) {
            c[j + 1] = c[j]; --j;
        }
        c[j + 1] = t;
    }
}
static double lcg01(uint32_t *st)
{
    *st = *st * 1664525u + 1013904223u;
    return (double)(*st >> 8) / 16777216.0;
}
/* top_p 截断 + llama_sample_dist 的累积概率采样（确定性 LCG 代替 mt19937，
   seed 由调用方固定；与独立 Python 参考同算法） */
static int samp_top_p_dist(struct ai_cand *c, int n, float temp, double top_p,
                           uint32_t seed)
{
    samp_temp(c, n, temp);
    samp_softmax(c, n);
    samp_sort(c, n);
    double cum = 0.0; int keep = 0;
    for (int i = 0; i < n; ++i) { cum += c[i].p; ++keep; if (cum >= top_p) break; }
    double tot = 0.0;
    for (int i = 0; i < keep; ++i) tot += c[i].p;
    uint32_t st = seed;
    double r = lcg01(&st) * tot, acc = 0.0;
    for (int i = 0; i < keep; ++i) { acc += c[i].p; if (r < acc) return c[i].id; }
    return c[keep - 1].id;
}
/* llama_sampler_init_greedy 的 apply：取最大 logit */
static int samp_greedy(const float *logits, int n)
{
    int best = 0;
    for (int i = 1; i < n; ++i) if (logits[i] > logits[best]) best = i;
    return best;
}

/* ---------------- llama-cli：prompt -> encode -> decode loop -> detokenize ---------------- */
static int cli_encode(const struct ai_llama_model *m, const char *text,
                      int *out, int cap)
{
    int n = 0, i = 0, len = (int)strlen(text);
    while (i < len) {
        int best = -1, bl = 0;
        for (int t = 0; t < m->ntokens; ++t) {
            int l = (int)strlen(m->tokens[t]);
            if (l > bl && i + l <= len && !strncmp(text + i, m->tokens[t], (size_t)l)) {
                best = t; bl = l;
            }
        }
        if (best < 0 || n >= cap) return -1;
        out[n++] = best; i += bl;
    }
    return n;
}
static int cli_decode_tokens(const struct ai_llama_model *m, const int *ids,
                             int n, char *out, size_t cap)
{
    size_t used = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < n; ++i) {
        if (ids[i] < 0 || ids[i] >= m->ntokens) return -1;
        size_t l = strlen(m->tokens[ids[i]]);
        if (used + l + 1 > cap) return -1;
        memcpy(out + used, m->tokens[ids[i]], l); used += l; out[used] = 0;
    }
    return (int)used;
}

static int checks, fails;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; \
    printf("llama-cli FAIL: %s\n", msg); } } while (0)

int ai_llama_cli_run(const char *path)
{
    checks = fails = 0;
    struct ai_llama_model m;
    int rc = model_load(&m, path);
    if (rc) { printf("llama-cli: model load failed (%d)\n", rc); return rc; }
    const int D = (int)m.dim, V = (int)m.vocab;
    printf("llama-cli model: GGUF ver=3 dim=%u heads=%u vocab=%u tensors=8 n_ctx=%u\n",
           m.dim, m.nh, m.vocab, m.max_steps);
    CHECK(m.dim == AI_TF_REF_DIM && m.nh == AI_TF_REF_NHEAD &&
          m.vocab == AI_TF_REF_VOCAB && m.ntokens == AI_TF_REF_NTOKENS,
          "llama_model metadata matches independent Python ref");

    /* llama_sampler 链自测：3 组确定性 temp + top_p + dist */
    int samp_ok = 0;
    for (int i = 0; i < 3; ++i) {
        struct ai_cand c[AI_TF_REF_VOCAB];
        for (int j = 0; j < V; ++j) {
            c[j].id = j; c[j].logit = (float)ai_tf_sampler_logits[j]; c[j].p = 0.f;
        }
        int got = samp_top_p_dist(c, V, (float)ai_tf_sampler_ref[i][0] / 100.f,
                                  (double)ai_tf_sampler_ref[i][1] / 100.0,
                                  (uint32_t)ai_tf_sampler_seed[i]);
        if (got == ai_tf_sampler_ref[i][2]) ++samp_ok;
    }
    CHECK(samp_ok == 3, "llama_sampler chain (temp+softmax+top_p+dist) matches ref");
    printf("llama-cli sampler chain: %s (temp+softmax+top_p+dist, %d/3)\n",
           samp_ok == 3 ? "PASS" : "FAIL", samp_ok);

    /* prompt encode / detokenize roundtrip */
    static const char prompt_text[] = "ai os";
    int enc[32];
    int nenc = cli_encode(&m, prompt_text, enc, 32);
    char back[64];
    int nback = nenc > 0 ? cli_decode_tokens(&m, enc, nenc, back, sizeof(back)) : -1;
    int enc_ok = nenc == AI_TF_REF_ENC_LEN && nback == (int)strlen(prompt_text) &&
                 !strcmp(back, prompt_text);
    for (int i = 0; i < nenc && i < AI_TF_REF_ENC_LEN; ++i)
        if (enc[i] != ai_tf_ref_enc[i]) enc_ok = 0;
    CHECK(enc_ok, "llama-cli prompt encode/detokenize roundtrip");

    struct ai_llama_context ctx;
    ctx_init(&ctx, &m);
    int tok = (int)m.prompt, nstep = 0, matched = 0, nlogits = 0, seq_ok = 1;
    int seq[AI_TF_REF_MAX_STEPS];
    printf("llama-cli context: pos=0 kv_cache=%d x %d (prefill + decode loop)\n",
           AI_TF_REF_MAX_STEPS, D);

    while (nstep < (int)m.max_steps) {
        float logits[AI_TF_REF_VOCAB];
        if (ctx_decode(&ctx, tok, logits)) { seq_ok = 0; break; }
        int best = samp_greedy(logits, V);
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
        CHECK(ctx.graph_nodes == 3 && ctx.graph_status == 0,
              "llama_graph cgraph nodes=3 (rms_norm+mul+mul_mat), compute OK");
        printf("llama-cli step %d: in=%d -> %d (kv_len=%d, graph_nodes=%d)\n",
               nstep, tok, best, ctx.pos, ctx.graph_nodes);
        seq[nstep] = best;
        if (best != ai_tf_ref_seq[nstep]) seq_ok = 0;
        ++nstep;
        if (best == (int)m.eos) break;      /* llama-cli: EOS stop */
        tok = best;
    }
    CHECK(seq_ok, "llama-cli token sequence matches independent Python ref");
    CHECK(matched == nlogits, "llama_graph logits match independent Python ref");

    char gen[128];
    int ngen = cli_decode_tokens(&m, seq, nstep, gen, sizeof(gen));
    printf("llama-cli logits vs independent Python ref: %s (%d/%d)\n",
           matched == nlogits ? "PASS" : "FAIL", matched, nlogits);
    printf("llama-cli sequence: ");
    for (int i = 0; i < nstep; ++i) printf("%s%d", i ? " -> " : "", seq[i]);
    printf("\n");
    printf("llama-cli output: \"%s\" (%d tokens, %d bytes)\n",
           ngen >= 0 ? gen : "(decode failed)", nstep, ngen);
    printf("llama.cpp upstream cli chain: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    printf("AI OS llama-cli: %s (model->context->graph->sampler, %d tokens, EOS stop)\n",
           fails ? "FAIL" : "PASS", nstep);

    model_free(&m);
    return fails ? -2 : 0;
}
