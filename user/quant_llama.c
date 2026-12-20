/* ==========================================================================
 * P13：量化权重的元数据驱动 Llama 推理（真实张量命名 + 上游 Q4_0 整数点积）
 *
 * 与 P11 的区别：线性层权重不再只吃 F32。matvec() 按 GGUF 张量 type 分派：
 *   F32   -> 普通 float GEMV
 *   Q4_0  -> 上游 quantize_row_q8_0 量化激活，
 *            上游 ggml_vec_dot_q4_0_q8_0 逐行整数点积
 * 张量命名与主流 Llama GGUF 一致；dim/层数/ff/vocab/theta 全从 KV 读。
 *
 * 参考 logits 与 token 序列由 tools/make_quant_llama.py 用「上游反量化后的
 * 实际生效权重」独立 Python double 逐层重算（q13_ref.h），不调用 C 推理代码。
 * 同一份源码宿主回归 + 交叉进 gguf_infer.elf 在 ring3 实跑。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "gguf_loader.h"
#include "ggml.h"
#include "ggml-quants.h"
#include "q13_ref.h"

#define NSUFFIX 9
static const char *suffix[NSUFFIX] = {
    "attn_norm.weight", "attn_q.weight", "attn_k.weight", "attn_v.weight",
    "attn_o.weight", "ffn_norm.weight", "ffn_gate.weight", "ffn_up.weight",
    "ffn_down.weight"
};

/* 上游 ggml-cpu 标量后端（-DGGML_CPU_GENERIC 把 *_generic 宏重命名为下列符号） */
extern void quantize_row_q8_0(const float *x, void *y, int64_t k);
extern void ggml_vec_dot_q4_0_q8_0(int n, float *s, size_t bs,
                                          const void *vx, size_t bx,
                                          const void *vy, size_t by, int nrc);

static void rms(const float *x, const float *nrm, int n, float *out)
{
    double ss = 0.0;
    for (int j = 0; j < n; ++j) ss += (double)x[j] * x[j];
    float inv = (float)(1.0 / sqrt(ss / n + 1e-5));
    for (int j = 0; j < n; ++j) out[j] = x[j] * nrm[j] * inv;
}
static void gemv_f32(const float *mat, const float *x, int n, int rows, float *out)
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

static void rope(float *vec, int pos, int nh, int hd, float theta_base)
{
    for (int h = 0; h < nh; ++h)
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

/* 按张量类型分派到 F32 GEMV 或上游 Q4_0 x Q8_0 整数点积 */
static int matvec(const struct gguf *g, const char *name, const float *x,
                  int n, int rows, float *out)
{
    const struct gguf_tensor *t = gguf_tensor(g, name);
    if (!t) return -1;
    uint64_t nb = 0;
    const uint8_t *w = (const uint8_t *)gguf_tensor_data(g, name, &nb);
    if (!w) return -2;
    if (t->type == 0) {                        /* GGML_TYPE_F32 */
        if (nb != (uint64_t)rows * (uint64_t)n * 4) return -3;
        gemv_f32((const float *)(const void *)w, x, n, rows, out);
        return 0;
    }
    if (t->type == GGML_TYPE_Q4_0) {
        size_t row = ggml_row_size(GGML_TYPE_Q4_0, n);
        if (!row || n % QK4_0 || nb != (uint64_t)rows * row) return -4;
        void *q8 = malloc(ggml_row_size(GGML_TYPE_Q8_0, n));
        if (!q8) return -5;
        quantize_row_q8_0(x, q8, n);
        for (int r = 0; r < rows; ++r) {
            float s = 0.0f;
            ggml_vec_dot_q4_0_q8_0(n, &s, 0, w + (size_t)r * row, 0,
                                           q8, 0, 1);
            out[r] = s;
        }
        free(q8);
        return 0;
    }
    return -6;   /* 不支持的量化类型：如实拒绝，不猜布局 */
}

struct qbufs {
    float *x, *xn, *h, *q, *k, *v, *o, *ao, *hn, *fin, *g, *u, *act, *ff;
    float *logits, *kc, *vc;
    double *sc;
};
static int alloc_bufs(struct qbufs *b, int D, int F, int V, int L, int S)
{
    memset(b, 0, sizeof(*b));
    float **p[] = { &b->x, &b->xn, &b->h, &b->q, &b->k, &b->v, &b->o,
                    &b->ao, &b->hn, &b->fin, &b->logits, 0 };
    int dims[] = { D, D, D, D, D, D, D, D, D, D, V, 0 };
    for (int i = 0; p[i]; ++i) {
        *p[i] = (float *)calloc((size_t)dims[i], sizeof(float));
        if (!*p[i]) return -1;
    }
    float **q[] = { &b->g, &b->u, &b->act, &b->ff, 0 };
    int fd[] = { F, F, F, D, 0 };
    for (int i = 0; q[i]; ++i) {
        *q[i] = (float *)calloc((size_t)fd[i], sizeof(float));
        if (!*q[i]) return -1;
    }
    size_t cache = (size_t)L * (size_t)S * (size_t)D;
    b->kc = (float *)calloc(cache, sizeof(float));
    b->vc = (float *)calloc(cache, sizeof(float));
    b->sc = (double *)calloc((size_t)S, sizeof(double));
    return (b->kc && b->vc && b->sc) ? 0 : -1;
}
static void free_bufs(struct qbufs *b)
{
    float **p[] = { &b->x, &b->xn, &b->h, &b->q, &b->k, &b->v, &b->o,
                    &b->ao, &b->hn, &b->fin, &b->logits, &b->g, &b->u,
                    &b->act, &b->ff, &b->kc, &b->vc, 0 };
    for (int i = 0; p[i]; ++i) { free(*p[i]); *p[i] = (float *)0; }
    free(b->sc); b->sc = (double *)0;
}

static int layer_matvec(const struct gguf *g, int l, int k, const float *x,
                        int n, int rows, float *out)
{
    char name[GGUF_NAME_CAP];
    snprintf(name, sizeof(name), "blk.%d.%s", l, suffix[k]);
    return matvec(g, name, x, n, rows, out);
}

int ai_quant_llama_run(const char *path, char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;
    /* 上游 vec_dot 的 fp16->f32 查找表由 ggml_cpu_init() 填充；本系统没有
       ggml-cpu.c，用 ai_ggml_vecdot_tables_init() 做等价初始化。 */
    extern void ai_ggml_vecdot_tables_init(void);
    ai_ggml_vecdot_tables_init();

    struct gguf *g = gguf_open(path);
    if (!g) { REPORT("q4: gguf_open failed: %s\n", path); return -1; }
    uint32_t dim = 0, nh = 0, nl = 0, ff = 0, vocab = 0;
    uint32_t prompt = 0, eos = 0, ms = 0;
    float theta = 0.0f;
    char arch[GGUF_STR_CAP], wtype[GGUF_STR_CAP];
    if (gguf_kv_u32(g, "ai.dim", &dim) ||
        gguf_kv_u32(g, "ai.n_head", &nh) ||
        gguf_kv_u32(g, "ai.n_layer", &nl) ||
        gguf_kv_u32(g, "ai.n_ff", &ff) ||
        gguf_kv_u32(g, "ai.vocab", &vocab) ||
        gguf_kv_u32(g, "ai.prompt_token", &prompt) ||
        gguf_kv_u32(g, "ai.eos_token", &eos) ||
        gguf_kv_u32(g, "ai.max_steps", &ms) ||
        gguf_kv_f32(g, "ai.rope_theta", &theta) ||
        gguf_kv_str(g, "general.architecture", arch, sizeof(arch)) ||
        gguf_kv_str(g, "ai.weight_type", wtype, sizeof(wtype))) {
        REPORT("q4: metadata missing\n"); gguf_close(g); return -2;
    }
    /* 统计 Q4_0 张量数量，确认确实是量化模型 */
    int nq4 = 0;
    for (uint64_t i = 0; i < g->n_tensors; ++i)
        if (g->tensors[i].type == GGML_TYPE_Q4_0) ++nq4;
    REPORT("q4 GGUF: ver=%u tensors=%llu q4=%d arch=%s wtype=%s dim=%u layers=%u ff=%u vocab=%u\n",
           g->version, (unsigned long long)g->n_tensors, nq4, arch, wtype,
           dim, nl, ff, vocab);
    if (dim != AI_Q13_REF_DIM || nh != AI_Q13_REF_NHEAD ||
        nl != AI_Q13_REF_NLAYER || ff != AI_Q13_REF_NFF ||
        vocab != AI_Q13_REF_VOCAB || prompt != AI_Q13_REF_PROMPT ||
        eos != AI_Q13_REF_EOS || ms != AI_Q13_REF_MAX_STEPS ||
        theta != (float)AI_Q13_REF_ROPE_THETA ||
        strcmp(arch, "ai-llama-q4_0") || strcmp(wtype, "Q4_0") ||
        g->n_tensors != (uint64_t)AI_Q13_REF_NTENSOR ||
        nq4 != AI_Q13_REF_NQ4) {
        REPORT("q4: metadata mismatch\n"); gguf_close(g); return -3;
    }
    const int D = (int)dim, HD = D / (int)nh, V = (int)vocab;
    const int F = (int)ff, L = (int)nl, S = (int)ms;
    if (!HD || HD % 2 || (int)nh * HD != D || V > 64 || S > 16 || L > 8) {
        REPORT("q4: unsupported dims\n"); gguf_close(g); return -4;
    }
    struct qbufs b;
    if (alloc_bufs(&b, D, F, V, L, S)) {
        REPORT("q4: malloc failed\n"); gguf_close(g); return -5;
    }
    int tok = (int)prompt, nstep = 0, matched = 0, nlogits = 0;
    while (nstep < S) {
        /* embedding 是 F32 张量，直接按 tok 取一行 */
        uint64_t eb = 0;
        const float *emb = (const float *)gguf_tensor_data(
            g, "tok_embeddings.weight", &eb);
        if (!emb || eb != (uint64_t)V * (uint64_t)D * 4) {
            REPORT("q4: bad embedding\n"); free_bufs(&b); gguf_close(g); return -6;
        }
        memcpy(b.x, emb + (size_t)tok * D, sizeof(float) * (size_t)D);
        int ncache = nstep + 1;
        for (int l = 0; l < L; ++l) {
            uint64_t nb = 0;
            char nm[GGUF_NAME_CAP];
            snprintf(nm, sizeof(nm), "blk.%d.attn_norm.weight", l);
            const float *nrm = (const float *)gguf_tensor_data(g, nm, &nb);
            if (!nrm || nb != (uint64_t)D * 4) {
                REPORT("q4: bad attn_norm\n"); free_bufs(&b); gguf_close(g); return -7;
            }
            rms(b.x, nrm, D, b.xn);
            if (layer_matvec(g, l, 1, b.xn, D, D, b.q) ||
                layer_matvec(g, l, 2, b.xn, D, D, b.k) ||
                layer_matvec(g, l, 3, b.xn, D, D, b.v)) {
                REPORT("q4: qkv matvec failed\n"); free_bufs(&b); gguf_close(g); return -8;
            }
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
            if (layer_matvec(g, l, 4, b.o, D, D, b.ao)) {
                REPORT("q4: attn_o failed\n"); free_bufs(&b); gguf_close(g); return -9;
            }
            for (int j = 0; j < D; ++j) b.h[j] = b.xn[j] + b.ao[j];
            snprintf(nm, sizeof(nm), "blk.%d.ffn_norm.weight", l);
            nrm = (const float *)gguf_tensor_data(g, nm, &nb);
            if (!nrm || nb != (uint64_t)D * 4) {
                REPORT("q4: bad ffn_norm\n"); free_bufs(&b); gguf_close(g); return -10;
            }
            rms(b.h, nrm, D, b.hn);
            if (layer_matvec(g, l, 6, b.hn, D, F, b.g) ||
                layer_matvec(g, l, 7, b.hn, D, F, b.u)) {
                REPORT("q4: gate/up failed\n"); free_bufs(&b); gguf_close(g); return -11;
            }
            for (int j = 0; j < F; ++j) b.act[j] = silu(b.g[j]) * b.u[j];
            if (layer_matvec(g, l, 8, b.act, F, D, b.ff)) {
                REPORT("q4: ffn_down failed\n"); free_bufs(&b); gguf_close(g); return -12;
            }
            for (int j = 0; j < D; ++j) b.x[j] = b.h[j] + b.ff[j];
        }
        uint64_t nb = 0;
        const float *onrm = (const float *)gguf_tensor_data(g, "out_norm.weight", &nb);
        if (!onrm || nb != (uint64_t)D * 4) {
            REPORT("q4: bad out_norm\n"); free_bufs(&b); gguf_close(g); return -13;
        }
        rms(b.x, onrm, D, b.fin);
        if (matvec(g, "output.weight", b.fin, D, V, b.logits)) {
            REPORT("q4: output failed\n"); free_bufs(&b); gguf_close(g); return -14;
        }
        int best = 0;
        for (int r = 1; r < V; ++r) if (b.logits[r] > b.logits[best]) best = r;
        double scale = 0.0;
        for (int r = 0; r < V; ++r) {
            double av = b.logits[r] < 0 ? -b.logits[r] : b.logits[r];
            if (av > scale) scale = av;
        }
        for (int r = 0; r < V; ++r) {
            double ref = ai_q13_ref_logits[nstep][r];
            double tol = 0.06 * (1.0 + (ref < 0 ? -ref : ref)) + 0.03 * scale;
            double err = (double)b.logits[r] - ref;
            if (err < 0) err = -err;
            if (err <= tol) ++matched;
            ++nlogits;
        }
        printf("q4 step %d: in=%d -> %d (RoPE pos=%d kv_len=%d logit=%.3f)\n",
               nstep, tok, best, nstep, ncache, b.logits[best]);
        if (best != ai_q13_ref_seq[nstep]) {
            REPORT("q4: token mismatch step %d: got %d want %d\n",
                   nstep, best, ai_q13_ref_seq[nstep]);
            printf("q4 logits vs independent Python ref: FAIL\n");
            free_bufs(&b); gguf_close(g); return -15;
        }
        tok = best; ++nstep;
        if (tok == (int)eos) break;
    }
    printf("q4 logits vs independent Python ref: %s (%d/%d)\n",
           matched == nlogits ? "PASS" : "FAIL", matched, nlogits);
    int ok = (nstep == AI_Q13_REF_SEQ_LEN && matched == nlogits);
    printf("AI OS quant Llama: Q4_0 upstream vec_dot %s (%d tokens)\n",
           ok ? "PASS" : "FAIL", nstep);
    free_bufs(&b);
    gguf_close(g);
    if (!ok) { REPORT("q4: selftest mismatch\n"); return -16; }
    return nstep;
#undef REPORT
}
