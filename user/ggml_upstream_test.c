/* ==========================================================================
 * ggml 上游量化层在 AI OS 目标 ABI 上的实机自测
 *
 * 直接调用 third_party/ggml/src/ggml-quants.c 里未经修改的上游实现
 * （quantize_row_*_ref / dequantize_row_*），覆盖 Q4_0 / Q8_0 / Q2_K / Q4_K /
 * Q6_K 等主流量化。参考值由同一份上游代码在宿主编译运行后生成
 * （tools/make_ggml_upstream_ref.py），因此本测试检验的是
 *   "AI OS 的 libc/libm/syscall/ISA 足以让真实 ggml 代码产生与宿主一致的结果"
 * 而不是自研算子与参考值自证。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "ggml.h"
#include "ggml-quants.h"
#include "ggml_upstream_ref.h"

#define AI_NS 256          /* QK_K 的倍数，覆盖所有 block 大小 */
static float g_x[AI_NS], g_out[AI_NS];

static void make_input(void)
{
    for (int i = 0; i < AI_NS; ++i) {
        /* 确定性、不依赖 libm：整数组合成 [-2, 2] 的 float */
        int v = (i * 37 + i * i * 13) % 401 - 200;
        g_x[i] = (float)v / 100.0f;
    }
}

static uint32_t fnv(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 16777619u; }
    return h;
}

/* 返回 (校验和, 量化块字节数)，name/type 用于诊断 */
static uint32_t run_case(const char *name, enum ggml_type type,
                         void (*qfn)(const float *, void *, int64_t),
                         void (*dfn)(const void *, float *, int64_t),
                         char *diag, size_t cap)
{
    size_t row = ggml_row_size(type, AI_NS);
    int64_t blck = ggml_blck_size(type);
    void *b = row ? malloc(row) : 0;
    uint32_t h = 0;
    if (!b) {
        snprintf(diag, cap, "  %-12s NO-ROW type=%d\n", name, (int)type);
        return 0;
    }
    memset(b, 0, row);
    qfn(g_x, b, AI_NS);
    uint32_t qh = fnv(b, row);
    dfn(b, g_out, AI_NS);
    h = fnv(g_out, sizeof(g_out));
    snprintf(diag, cap, "  %-12s row=%zu blck=%lld q=0x%08x d=0x%08x\n",
             name, row, (long long)blck, qh, h);
    free(b);
    return qh ^ (h << 3) ^ (h >> 29);   /* 量化块与反量化输出都纳入校验 */
}

#define CASE(name, type, blk_t, qfn, dfn) do {                                \
        char d[160];                                                          \
        uint32_t v = run_case(#name, type,                                   \
            (void (*)(const float *, void *, int64_t))qfn,                   \
            (void (*)(const void *, float *, int64_t))dfn, d, sizeof(d));    \
        if (report && cap > 1) { size_t used = strlen(report);                \
            if (used + strlen(d) + 1 < cap) strcat(report, d); }              \
        if (v == REF_##name) ++ok;                                           \
        else { if (report && cap > 1) { size_t used = strlen(report);         \
            char e[128]; snprintf(e, sizeof(e), "    MISMATCH got=0x%08x "    \
                "want=0x%08x\n", v, (uint32_t)REF_##name);                   \
            if (used + strlen(e) + 1 < cap) strcat(report, e); } }            \
        ++total;                                                              \
    } while (0)

/* 供参考值生成器使用：逐项输出 CASE 名与校验值 */
#ifdef AI_GGML_REF_GEN
static void gen(void)
{
    make_input();
#define GEN(name, type, blk_t, qfn, dfn) do {                                 \
        char d[160];                                                          \
        uint32_t v = run_case(#name, type,                                   \
            (void (*)(const float *, void *, int64_t))qfn,                   \
            (void (*)(const void *, float *, int64_t))dfn, d, sizeof(d));    \
        printf("%s 0x%08x\n", #name, v);                                     \
    } while (0)
    GEN(q4_0, GGML_TYPE_Q4_0, block_q4_0, quantize_row_q4_0_ref, dequantize_row_q4_0);
    GEN(q4_1, GGML_TYPE_Q4_1, block_q4_1, quantize_row_q4_1_ref, dequantize_row_q4_1);
    GEN(q5_0, GGML_TYPE_Q5_0, block_q5_0, quantize_row_q5_0_ref, dequantize_row_q5_0);
    GEN(q8_0, GGML_TYPE_Q8_0, block_q8_0, quantize_row_q8_0_ref, dequantize_row_q8_0);
    GEN(q2_K, GGML_TYPE_Q2_K, block_q2_K, quantize_row_q2_K_ref, dequantize_row_q2_K);
    GEN(q3_K, GGML_TYPE_Q3_K, block_q3_K, quantize_row_q3_K_ref, dequantize_row_q3_K);
    GEN(q4_K, GGML_TYPE_Q4_K, block_q4_K, quantize_row_q4_K_ref, dequantize_row_q4_K);
    GEN(q5_K, GGML_TYPE_Q5_K, block_q5_K, quantize_row_q5_K_ref, dequantize_row_q5_K);
    GEN(q6_K, GGML_TYPE_Q6_K, block_q6_K, quantize_row_q6_K_ref, dequantize_row_q6_K);
    GEN(iq4_nl, GGML_TYPE_IQ4_NL, block_iq4_nl, quantize_row_iq4_nl_ref, dequantize_row_iq4_nl);
#undef GEN
}
#endif

int ai_ggml_upstream_selftest(char *report, size_t cap)
{
    int ok = 0, total = 0;
    if (report && cap) report[0] = 0;
    make_input();
    CASE(q4_0, GGML_TYPE_Q4_0, block_q4_0, quantize_row_q4_0_ref, dequantize_row_q4_0);
    CASE(q4_1, GGML_TYPE_Q4_1, block_q4_1, quantize_row_q4_1_ref, dequantize_row_q4_1);
    CASE(q5_0, GGML_TYPE_Q5_0, block_q5_0, quantize_row_q5_0_ref, dequantize_row_q5_0);
    CASE(q8_0, GGML_TYPE_Q8_0, block_q8_0, quantize_row_q8_0_ref, dequantize_row_q8_0);
    CASE(q2_K, GGML_TYPE_Q2_K, block_q2_K, quantize_row_q2_K_ref, dequantize_row_q2_K);
    CASE(q3_K, GGML_TYPE_Q3_K, block_q3_K, quantize_row_q3_K_ref, dequantize_row_q3_K);
    CASE(q4_K, GGML_TYPE_Q4_K, block_q4_K, quantize_row_q4_K_ref, dequantize_row_q4_K);
    CASE(q5_K, GGML_TYPE_Q5_K, block_q5_K, quantize_row_q5_K_ref, dequantize_row_q5_K);
    CASE(q6_K, GGML_TYPE_Q6_K, block_q6_K, quantize_row_q6_K_ref, dequantize_row_q6_K);
    CASE(iq4_nl, GGML_TYPE_IQ4_NL, block_iq4_nl, quantize_row_iq4_nl_ref, dequantize_row_iq4_nl);
    return ok * 1000 + total;    /* 打包返回，调用方拆出 N/M */
}

#ifdef AI_GGML_REF_GEN
int main(void) { gen(); return 0; }
#endif
