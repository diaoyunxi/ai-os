/* ==========================================================================
 * ggml 上游类型元数据 glue（由上游 src/ggml.c 的 type_traits 表派生）
 * 上游 ggml-quants.c 链接需要 ggml_type_size / ggml_row_size / ggml_type_name /
 * ggml_abort 四个符号，它们原本定义在 ggml-base（ggml.c，依赖完整 C++ 运行时）。
 * 这里只给出等量元数据与 abort 桩，使量化层可独立交叉编译到 AI OS。
 * 来源：ggml-org/ggml @ 1b7fc2e968acd728a254926a97e673ce375e0942
 * ========================================================================== */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "ggml.h"
#include "ggml-quants.h"

/* 链接上游 ggml-base（ggml.c）时，这 4 个元数据函数与 ggml_abort 由上游
   本体提供；只有单独使用量化层/CPU 后端的旧回归才需要本 glue 的等价实现。 */
#ifndef AI_GGML_BASE_PRESENT
struct ai_trait { const char * name; size_t blck; size_t size; };
static const struct ai_trait ai_traits[GGML_TYPE_COUNT] = {
    [GGML_TYPE_I16] = { "i16", (size_t)(1), (size_t)(sizeof(int16_t)) },
    [GGML_TYPE_I32] = { "i32", (size_t)(1), (size_t)(sizeof(int32_t)) },
    [GGML_TYPE_I64] = { "i64", (size_t)(1), (size_t)(sizeof(int64_t)) },
    [GGML_TYPE_F64] = { "f64", (size_t)(1), (size_t)(sizeof(double)) },
    [GGML_TYPE_F32] = { "f32", (size_t)(1), (size_t)(sizeof(float)) },
    [GGML_TYPE_F16] = { "f16", (size_t)(1), (size_t)(sizeof(ggml_fp16_t)) },
    [GGML_TYPE_Q1_0] = { "q1_0", (size_t)(QK1_0), (size_t)(sizeof(block_q1_0)) },
    [GGML_TYPE_Q2_0] = { "q2_0", (size_t)(QK2_0), (size_t)(sizeof(block_q2_0)) },
    [GGML_TYPE_Q4_0] = { "q4_0", (size_t)(QK4_0), (size_t)(sizeof(block_q4_0)) },
    [GGML_TYPE_Q4_1] = { "q4_1", (size_t)(QK4_1), (size_t)(sizeof(block_q4_1)) },
    [GGML_TYPE_Q5_0] = { "q5_0", (size_t)(QK5_0), (size_t)(sizeof(block_q5_0)) },
    [GGML_TYPE_Q5_1] = { "q5_1", (size_t)(QK5_1), (size_t)(sizeof(block_q5_1)) },
    [GGML_TYPE_Q8_0] = { "q8_0", (size_t)(QK8_0), (size_t)(sizeof(block_q8_0)) },
    [GGML_TYPE_Q8_1] = { "q8_1", (size_t)(QK8_1), (size_t)(sizeof(block_q8_1)) },
    [GGML_TYPE_MXFP4] = { "mxfp4", (size_t)(QK_MXFP4), (size_t)(sizeof(block_mxfp4)) },
    [GGML_TYPE_NVFP4] = { "nvfp4", (size_t)(QK_NVFP4), (size_t)(sizeof(block_nvfp4)) },
    [GGML_TYPE_F8_E4M3] = { "f8_e4m3", (size_t)(1), (size_t)(sizeof(ggml_fp8_e4m3_t)) },
    [GGML_TYPE_Q2_K] = { "q2_K", (size_t)(QK_K), (size_t)(sizeof(block_q2_K)) },
    [GGML_TYPE_Q3_K] = { "q3_K", (size_t)(QK_K), (size_t)(sizeof(block_q3_K)) },
    [GGML_TYPE_Q4_K] = { "q4_K", (size_t)(QK_K), (size_t)(sizeof(block_q4_K)) },
    [GGML_TYPE_Q5_K] = { "q5_K", (size_t)(QK_K), (size_t)(sizeof(block_q5_K)) },
    [GGML_TYPE_Q6_K] = { "q6_K", (size_t)(QK_K), (size_t)(sizeof(block_q6_K)) },
    [GGML_TYPE_IQ2_XXS] = { "iq2_xxs", (size_t)(QK_K), (size_t)(sizeof(block_iq2_xxs)) },
    [GGML_TYPE_IQ2_XS] = { "iq2_xs", (size_t)(QK_K), (size_t)(sizeof(block_iq2_xs)) },
    [GGML_TYPE_IQ3_XXS] = { "iq3_xxs", (size_t)(QK_K), (size_t)(sizeof(block_iq3_xxs)) },
    [GGML_TYPE_IQ3_S] = { "iq3_s", (size_t)(QK_K), (size_t)(sizeof(block_iq3_s)) },
    [GGML_TYPE_IQ2_S] = { "iq2_s", (size_t)(QK_K), (size_t)(sizeof(block_iq2_s)) },
    [GGML_TYPE_IQ1_S] = { "iq1_s", (size_t)(QK_K), (size_t)(sizeof(block_iq1_s)) },
    [GGML_TYPE_IQ1_M] = { "iq1_m", (size_t)(QK_K), (size_t)(sizeof(block_iq1_m)) },
    [GGML_TYPE_IQ4_NL] = { "iq4_nl", (size_t)(QK4_NL), (size_t)(sizeof(block_iq4_nl)) },
    [GGML_TYPE_IQ4_XS] = { "iq4_xs", (size_t)(QK_K), (size_t)(sizeof(block_iq4_xs)) },
    [GGML_TYPE_Q8_K] = { "q8_K", (size_t)(QK_K), (size_t)(sizeof(block_q8_K)) },
    [GGML_TYPE_BF16] = { "bf16", (size_t)(1), (size_t)(sizeof(ggml_bf16_t)) },
    [GGML_TYPE_TQ1_0] = { "tq1_0", (size_t)(QK_K), (size_t)(sizeof(block_tq1_0)) },
    [GGML_TYPE_TQ2_0] = { "tq2_0", (size_t)(QK_K), (size_t)(sizeof(block_tq2_0)) },
    [GGML_TYPE_PTQ1_0] = { "ptq1_0", (size_t)(QK_PTQ1_0), (size_t)(sizeof(block_ptq1_0)) },
};

size_t ggml_type_size(enum ggml_type type) {
    if (type < 0 || (size_t)type >= GGML_TYPE_COUNT) return 0;
    return ai_traits[type].size;
}
int64_t ggml_blck_size(enum ggml_type type) {
    if (type < 0 || (size_t)type >= GGML_TYPE_COUNT) return 0;
    return (int64_t)ai_traits[type].blck;
}
size_t ggml_row_size(enum ggml_type type, int64_t ne) {
    int64_t b = ggml_blck_size(type);
    if (!b || ne % b) return 0;
    return ggml_type_size(type) * (size_t)(ne / b);
}
const char * ggml_type_name(enum ggml_type type) {
    if (type < 0 || (size_t)type >= GGML_TYPE_COUNT) return "unknown";
    return ai_traits[type].name;
}
void ggml_abort(const char * file, int line, const char * fmt, ...) {
    (void)file; (void)line; (void)fmt;
    abort();
}
#endif
