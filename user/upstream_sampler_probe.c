/* ==========================================================================
 * P29：调用**未修改上游 llama-sampler.cpp** 的真实 API 走采样链。
 *
 * 这条链完全由上游源码执行：
 *   llama_sampler_chain_init -> llama_sampler_chain_add(temp/top_k/dist/greedy)
 *   -> llama_sampler_apply -> llama_sampler_name -> llama_sampler_free
 * 覆盖上游 llama_sampler_temp_impl / llama_sampler_top_k_impl /
 * llama_sampler_softmax_impl / llama_sample_dist / greedy_apply。
 *
 * 输入 logits 来自 user/tf_ref.h（tools/make_tf_gguf.py 用独立 Python
 * double 生成，不调用任何 C/ggml 代码）。期望 token 由同一份上游源码在
 * host 上运行得到（见 tools/test_upstream_sampler_host.c，用完整 libstdc++
 * 与 mini-std 双路交叉），写死在此；目标 ABI 实机复现同一结果。
 * ========================================================================== */
#include "llama.h"
#include <stdio.h>
#include <string.h>
#include "tf_ref.h"

struct case_def {
    float temp;
    int32_t top_k;
    uint32_t seed;
    int greedy;
    int want;                 /* 期望 token id（上游 dist/greedy 的 selected） */
};

/* 由 host 侧同一份上游 llama-sampler.cpp 运行产出，勿手改 */
static const struct case_def CASES[] = {
    { 0.80f,  10, 12345u, 0, 3  },
    { 1.00f,  16, 999u,   0, 11 },
    { 0.50f,   5, 4242u,  0, 2  },
    { 1.00f,  16, 0u,     1, 11 },
};

int ai_upstream_sampler_probe(void)
{
    int checks = 0, fails = 0;
    const int n = (int)(sizeof(CASES) / sizeof(CASES[0]));
    printf("upstream llama-sampler chain: %d cases (temp -> top_k -> dist/greedy)\n", n);

    for (int i = 0; i < n; ++i) {
        const struct case_def *c = &CASES[i];
        struct llama_token_data d[AI_TF_REF_VOCAB];
        for (int j = 0; j < AI_TF_REF_VOCAB; ++j) {
            d[j].id = j;
            d[j].logit = (float)ai_tf_sampler_logits[j];
            d[j].p = 0.0f;
        }
        struct llama_token_data_array cur = { d, AI_TF_REF_VOCAB, -1, false };

        struct llama_sampler_chain_params sp;
        sp.no_perf = true;
        struct llama_sampler *chain = llama_sampler_chain_init(sp);
        if (!chain) { printf("upstream sampler FAIL: chain_init returned null\n"); return -1; }

        struct llama_sampler *s_temp = llama_sampler_init_temp(c->temp);
        struct llama_sampler *s_topk = llama_sampler_init_top_k(c->top_k);
        struct llama_sampler *s_last = c->greedy ? llama_sampler_init_greedy()
                                                : llama_sampler_init_dist(c->seed);
        llama_sampler_chain_add(chain, s_temp);
        llama_sampler_chain_add(chain, s_topk);
        llama_sampler_chain_add(chain, s_last);

        ++checks;
        if (strcmp(llama_sampler_name(chain), "chain") ||
            strcmp(llama_sampler_name(s_temp), c->temp == 1.0f ? "?temp" : "temp") ||
            strcmp(llama_sampler_name(s_topk), "top-k") ||
            strcmp(llama_sampler_name(s_last), c->greedy ? "greedy" : "dist")) {
            ++fails;
            printf("upstream sampler FAIL: chain names (chain=%s temp=%s topk=%s last=%s)\n",
                   llama_sampler_name(chain), llama_sampler_name(s_temp),
                   llama_sampler_name(s_topk), llama_sampler_name(s_last));
        }

        llama_sampler_apply(chain, &cur);
        int64_t sel = cur.selected;
        int got = (sel >= 0 && sel < cur.size) ? cur.data[sel].id : -1;

        ++checks;
        if (c->want >= 0 && got != c->want) {
            ++fails;
            printf("upstream sampler FAIL case %d: got %d want %d\n", i, got, c->want);
        }
        printf("upstream sampler case %d: temp=%.2f top_k=%d seed=%u %s -> token=%d (selected=%ld, size=%zu)\n",
               i, c->temp, c->top_k, c->seed, c->greedy ? "greedy" : "dist",
               got, (long)sel, cur.size);

        /* 上游 softmax 数值：dist/greedy 链写回的概率应归一且非负 */
        double sum = 0.0; int pok = 1;
        for (size_t j = 0; j < cur.size; ++j) {
            if (!(cur.data[j].p >= 0.0f)) pok = 0;
            sum += cur.data[j].p;
        }
        ++checks;
        if (!pok || (sum > 0.0 && (sum < 0.98 || sum > 1.02))) {
            ++fails;
            printf("upstream sampler FAIL case %d: probability sum=%.6f\n", i, sum);
        }

        llama_sampler_free(chain);
    }
    printf("upstream llama.cpp sampler: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    printf("AI OS upstream sampler API: %s (chain/temp/top_k/dist/greedy, %d cases)\n",
           fails ? "FAIL" : "PASS", n);
    return fails ? -2 : 0;
}
