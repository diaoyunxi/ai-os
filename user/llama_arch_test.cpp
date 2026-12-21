/* ==========================================================================
 * P19：上游 llama.cpp 的 llama-arch.cpp（未修改）在 AI OS ring3 跑通
 *
 * 这是 llama.cpp 里把 GGUF 架构名 / KV 键 / 张量名与枚举互转的核心表：
 * 4 张静态 std::map（189 架构名、321 KV 名、427 张量名、422 张量 info）
 * + 8 个架构分类函数 + LLM_KV / LLM_TN 张量名构造器。
 *
 * 逐一调用上游 llama_arch_all / llama_arch_name / llama_arch_from_string /
 * llama_arch_kv_name / llm_arch_name / llm_arch_from_string /
 * llm_tensor_info_for / LLM_KV::operator() / LLM_TN_IMPL::str /
 * 8 个分类函数（含 llama_arch_supports_* 包装）。
 *
 * 期望值由 tools/make_llama_arch_ref.py 独立解析**上游源码文本**并用纯
 * Python 重算 ::format 的 %s/%d 语义生成，不编译、不调用任何 C 代码。
 * 宿主回归与 AI OS ring3 实机共用本文件；上游源码不做任何修改。
 * ========================================================================== */
#include "llama-arch.h"
#include "llama-ext.h"
#include "llama_arch_ref.h"
#include <stdio.h>
#include <string.h>

static char *g_rp; static size_t g_cp;
static int g_checks, g_fails;
#define REPORT(...) do { \
    char l_[256]; int n_ = snprintf(l_, sizeof(l_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < g_cp) { memcpy(g_rp, l_, (size_t)n_); g_rp += n_; g_cp -= (size_t)n_; } \
} while (0)
#define CHECK(c, msg) do { ++g_checks; if (!(c)) { ++g_fails; \
    if (g_fails <= 8) REPORT("llama arch FAIL: %s\n", msg); } } while (0)

#define CLASSIFY(fn) do { \
    for (int a = 0; a < AI_P19_N_ARCH; ++a) { \
        bool got = fn((llm_arch) a); \
        CHECK((unsigned)got == ai_p19_true_##fn[a], #fn "(arch)"); \
    } } while (0)

extern "C" int ai_llama_arch_run(char *report, size_t cap)
{
    g_rp = report; g_cp = cap; g_checks = g_fails = 0;
    if (report && cap) report[0] = 0;
    printf("llama arch step: enter\n");

    /* 1. 架构枚举表：数量、名字、双向转换 */
    std::vector<llm_arch> all = llama_arch_all();
    CHECK(all.size() == (size_t)AI_P19_N_ARCH_NAMES, "llama_arch_all size");
    printf("llama arch step: all() done\n");
    REPORT("llama arch: all=%zu arch names=%d kv=%d tensors=%d infos=%d\n",
           all.size(), AI_P19_N_ARCH_NAMES, AI_P19_N_KV_NAMES,
           AI_P19_N_TENSOR_NAMES, AI_P19_N_TENSOR_INFOS);
    for (size_t i = 0; i < all.size(); ++i) {
        int a = (int)all[i];
        CHECK(a >= 0 && a < AI_P19_N_ARCH, "llama_arch_all value range");
        if (a >= 0 && a < AI_P19_N_ARCH)
            CHECK(!strcmp(llama_arch_name(all[i]), ai_p19_arch_names[a]),
                  "llama_arch_name");
    }
    for (int a = 0; a < AI_P19_N_ARCH; ++a) {
        CHECK(!strcmp(llama_arch_name((llm_arch)a), ai_p19_arch_names[a]),
              "llm_arch_name(enum)");
        CHECK((int)llama_arch_from_string(ai_p19_arch_names[a]) == a,
              "llama_arch_from_string roundtrip");
    }
    CHECK((int)llama_arch_from_string("definitely-not-an-arch") == AI_P19_ARCH_UNKNOWN,
          "llama_arch_from_string unknown");
    CHECK(!strcmp(llama_arch_name((llm_arch)9999), "unknown"), "unknown arch name");

    printf("llama arch step: names done\n");
    /* 2. KV 名：两种架构 × 32 个键，与 Python 重算的期望字符串比对 */
    const llm_arch A[2] = { (llm_arch)AI_P19_ARCH_LLAMA,
                            (llm_arch)AI_P19_ARCH_QWEN3 };
    const char * const *want[2] = { ai_p19_kv_want_llama, ai_p19_kv_want_qwen3 };
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < AI_P19_KVSEL; ++i) {
            std::string got = llama_arch_kv_name(A[c], (llm_kv)ai_p19_kv_keys[i]);
            CHECK(!strcmp(got.c_str(), want[c][i]), "llama_arch_kv_name");
            std::string got2 = LLM_KV(A[c])((llm_kv)ai_p19_kv_keys[i]);
            CHECK(!strcmp(got2.c_str(), want[c][i]), "LLM_KV::operator()");
            std::string got3 = LLM_KV(A[c], "suffix")((llm_kv)ai_p19_kv_keys[i]);
            CHECK(got3.size() == got.size() + 7 &&
                  !strncmp(got3.c_str(), got.c_str(), got.size()), "LLM_KV suffix");
        }

    printf("llama arch step: kv done\n");
    /* 3. 张量名构造器：33 个键 × (bid=3,xid=1) 与 (suffix,bid=2,xid=1) */
    for (int i = 0; i < AI_P19_TNSEL; ++i) {
        llm_tensor t = (llm_tensor)ai_p19_tn_keys[i];
        std::string n = LLM_TN(A[0])(t, 3, 1).str();
        CHECK(!strcmp(n.c_str(), ai_p19_tn_want[i]), "LLM_TN::str()");
        std::string s = (std::string) LLM_TN(A[0])(t, "weight", 2, 1);
        CHECK(!strcmp(s.c_str(), ai_p19_tn_want_suf[i]), "LLM_TN::str() with suffix");
        CHECK(n == LLM_TN(A[0])(t, 3, 1), "LLM_TN friend operator==");
    }

    printf("llama arch step: tensor names done\n");
    /* 4. 张量 info：layer / ggml_op 数值 */
    for (int i = 0; i < AI_P19_TISEL; ++i) {
        const llm_tensor_info &ti = llm_tensor_info_for((llm_tensor)ai_p19_ti_keys[i]);
        CHECK((unsigned)ti.layer == ai_p19_ti_layer[i], "tensor info layer");
        CHECK((unsigned)ti.op == ai_p19_ti_op[i], "tensor info op");
    }

    printf("llama arch step: tensor infos done\n");
    /* 5. 8 个架构分类函数：189 个架构逐个比对 */
    CLASSIFY(llm_arch_is_recurrent);
    CLASSIFY(llm_arch_is_hybrid);
    CLASSIFY(llm_arch_is_diffusion);
    CLASSIFY(llm_arch_supports_rs_rollback);
    CLASSIFY(llm_arch_supports_mixed_batch);
    CLASSIFY(llm_arch_supports_sm_tensor);
    CLASSIFY(llm_arch_mmid_down_bf16);
    CLASSIFY(llama_arch_supports_save);
    for (int a = 0; a < AI_P19_N_ARCH; ++a) {
        CHECK((unsigned)llama_arch_supports_sm_tensor((llm_arch)a) ==
              ai_p19_true_llm_arch_supports_sm_tensor[a], "wrapper sm_tensor");
        CHECK((unsigned)llama_arch_supports_mixed_batch((llm_arch)a) ==
              ai_p19_true_llm_arch_supports_mixed_batch[a], "wrapper mixed_batch");
    }

    printf("llama arch step: classifiers done\n");
    REPORT("llama.cpp upstream arch: %s (%d checks, %d failures)\n",
           g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    REPORT("AI OS llama.cpp arch: upstream llama-arch.cpp %s (189 arch, 8 classifiers, 4 tables)\n",
           g_fails ? "FAIL" : "PASS");
    return g_fails ? -1 : 0;
}
