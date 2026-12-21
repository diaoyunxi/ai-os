/* ==========================================================================
 * P18：上游 llama.cpp 的 llama-hparams.cpp（未修改）在 AI OS ring3 跑通
 *
 * 这是 llama.cpp 上层本体的第一块真实源码：llama_model 加载 GGUF 后用来
 * 描述每层超参的 llama_hparams。测试直接调用上游的
 *   set_swa_pattern / set_recr_pattern / n_head / n_head_kv / n_ff /
 *   n_ff_exp / n_expert_used(_max) / n_gqa / n_rot / n_embd_head_k(v) /
 *   n_embd_k(v)_gqa(_max) / is_n_embd_k(v)_gqa_variable / is_swa /
 *   is_swa_any / is_recr / n_layer / n_embd_inp(_enc) / n_embd_out /
 *   n_embd_r / n_embd_s / ple_conv_state / is_ple / n_pos_per_embd /
 *   has_rope / has_kv / kv_source / is_indexer_full / is_mla /
 *   n_embd_head_k(v)_mla / use_mrope / n_head()
 * 共 30+ 个方法，3 份不同规格模型配置逐层比对。
 *
 * 期望值由 tools/make_llama_hparams_ref.py 按上游 cpp 语义用纯 Python
 * 独立重算，不调用任何 C / ggml / llama 代码。宿主回归与 AI OS ring3
 * 实机共用本文件；上游源码不做任何修改。
 * ========================================================================== */
#include "llama-hparams.h"
#include "llama_hparams_ref.h"
#include <stdio.h>
#include <string.h>

static char *g_rp; static size_t g_cp;
static int g_checks, g_fails;
#define REPORT(...) do { \
    char l_[256]; int n_ = snprintf(l_, sizeof(l_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < g_cp) { memcpy(g_rp, l_, (size_t)n_); g_rp += n_; g_cp -= (size_t)n_; } \
} while (0)
#define CHECK(c, msg) do { ++g_checks; if (!(c)) { ++g_fails; \
    REPORT("llama hparams FAIL: cfg=%d %s\n", g_cfg, msg); } } while (0)
static int g_cfg;

/* 逐层比对：SUF 为参考头里配置编号后缀，expr 可引用 il */
#define VEC(name, SUF, expr) do { \
    for (int il = 0; il < maxl; ++il) { \
        unsigned got_ = (unsigned)(expr); \
        unsigned want_ = ai_p18_ref_##name##_##SUF[il]; \
        CHECK(got_ == want_, #name "(il)"); \
    } } while (0)
#define SCAL(name, SUF, expr) do { \
    unsigned got_ = (unsigned)(expr); \
    CHECK(got_ == ai_p18_ref_##name[SUF], #name "()"); \
} while (0)

#define P18_ALL(SUF) do { \
    VEC(n_head, SUF, h.n_head(il)); \
    VEC(n_head_kv, SUF, h.n_head_kv(il)); \
    VEC(n_ff, SUF, h.n_ff(il)); \
    VEC(n_ff_exp, SUF, h.n_ff_exp(il)); \
    VEC(n_expert_used, SUF, h.n_expert_used(il)); \
    VEC(n_gqa, SUF, h.n_gqa(il)); \
    VEC(n_rot, SUF, h.n_rot(il)); \
    VEC(n_embd_head_k, SUF, h.n_embd_head_k(il)); \
    VEC(n_embd_head_v, SUF, h.n_embd_head_v(il)); \
    VEC(n_embd_k_gqa, SUF, h.n_embd_k_gqa(il)); \
    VEC(n_embd_v_gqa, SUF, h.n_embd_v_gqa(il)); \
    VEC(is_swa, SUF, h.is_swa(il)); \
    VEC(is_recr, SUF, h.is_recr(il)); \
    VEC(is_ple, SUF, h.is_ple(il)); \
    VEC(has_rope, SUF, h.has_rope(il)); \
    VEC(kv_source, SUF, h.kv_source(il)); \
    VEC(has_kv, SUF, h.has_kv(il)); \
    /* is_indexer_full 上游要求 il < n_layer() */ \
    for (int il = 0; il < nl; ++il) \
        CHECK((unsigned)h.is_indexer_full(il) == ai_p18_ref_is_indexer_full_##SUF[il], \
              "is_indexer_full(il)"); \
    SCAL(n_layer, SUF, h.n_layer()); \
    SCAL(n_expert_used_max, SUF, h.n_expert_used_max()); \
    SCAL(n_embd_k_gqa_max, SUF, h.n_embd_k_gqa_max()); \
    SCAL(n_embd_v_gqa_max, SUF, h.n_embd_v_gqa_max()); \
    SCAL(variable_k, SUF, h.is_n_embd_k_gqa_variable()); \
    SCAL(variable_v, SUF, h.is_n_embd_v_gqa_variable()); \
    SCAL(is_swa_any, SUF, h.is_swa_any()); \
    SCAL(n_embd_inp, SUF, h.n_embd_inp()); \
    SCAL(n_embd_inp_enc, SUF, h.n_embd_inp_enc()); \
    SCAL(n_embd_out, SUF, h.n_embd_out()); \
    SCAL(n_pos_per_embd, SUF, h.n_pos_per_embd()); \
    SCAL(use_mrope, SUF, h.use_mrope()); \
    SCAL(is_mla, SUF, h.is_mla()); \
    SCAL(n_embd_head_k_mla, SUF, h.n_embd_head_k_mla()); \
    SCAL(n_embd_head_v_mla, SUF, h.n_embd_head_v_mla()); \
    SCAL(n_embd_r, SUF, h.n_embd_r()); \
    SCAL(n_embd_s, SUF, h.n_embd_s()); \
    SCAL(ple_conv_state, SUF, h.ple_conv_state()); \
    SCAL(n_head0, SUF, h.n_head()); \
} while (0)

extern "C" int ai_llama_hparams_run(char *report, size_t cap)
{
    g_rp = report; g_cp = cap; g_checks = g_fails = 0;
    if (report && cap) report[0] = 0;
    static struct llama_hparams h;
    for (int i = 0; i < AI_P18_CFG_N; ++i) {
        g_cfg = i;
        memset(&h, 0, sizeof(h));
        unsigned swa_p = 0, recr_p = 0;
        bool swa_df = false, recr_df = false;
        ai_p18_init(i, h, &swa_p, &swa_df, &recr_p, &recr_df);
        /* 上游 setter 真实计算 is_swa_impl / is_recr_impl */
        h.set_swa_pattern(swa_p, swa_df);
        h.set_recr_pattern(recr_p, recr_df);
        int maxl = (int)ai_p18_ref_maxl[i];
        int nl = (int)ai_p18_ref_n_layer[i];
        CHECK(maxl == (int)h.n_layer_all, "n_layer_all input");
        switch (i) {
        case 0: P18_ALL(0); break;
        case 1: P18_ALL(1); break;
        case 2: P18_ALL(2); break;
        }
        REPORT("llama hparams cfg%d: %d layers, %d checks so far\n",
               i, maxl, g_checks);
    }
    REPORT("llama.cpp upstream hparams: %s (%d checks, %d failures)\n",
           g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    REPORT("AI OS llama.cpp hparams: upstream llama-hparams.cpp %s (3 configs, 30+ methods)\n",
           g_fails ? "FAIL" : "PASS");
    return g_fails ? -1 : 0;
}
