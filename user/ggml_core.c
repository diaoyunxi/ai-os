/* ==========================================================================
 * AI OS ggml 风格标量算子后端（llama.cpp 迁移的 P3 阶段载体）
 *
 * 这是"ggml 算子子集"的独立实现，不是 llama.cpp/ggml 本体：
 *   - 全部单线程标量循环，只用 x86-64 基线 ISA 与 SSE2（无 AVX/FMA/线程）；
 *   - 只依赖 sysroot libm 子集与 libc，无异常/RTTI/libstdc++；
 *   - 算子语义对齐 ggml：Q8_0/Q4_0 反量化、fp16 转换、RMSNorm、softmax、
 *     SiLU、GEMV、add、mul；
 *   - ai_ggml_scalar_selftest() 用独立 Python 生成的双精度参考值逐元素比对，
 *     同一份源码在宿主（make test-ggml-scalar）与 AI OS ring3（gguf_infer.elf）
 *     都能跑，用来证明"目标 ABI 上跑真实算子"而非 only 编译通过。
 * ========================================================================== */
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include "ggml_inputs.h"
#include "ggml_ref.h"

/* ggml 的 block_q8_0 / block_q4_0 布局 */
struct block_q8_0 { float d; int8_t qs[32]; };
struct block_q4_0 { float d; uint8_t qs[16]; };

void ggml_dequant_q8_0(const void *vbuf, float *out, int n)
{
    const struct block_q8_0 *b = (const struct block_q8_0 *)vbuf;
    for (int i = 0; i < n; ++i)
        out[i] = b[i / 32].d * (float)b[i / 32].qs[i % 32];
}
void ggml_dequant_q4_0(const void *vbuf, float *out, int n)
{
    const struct block_q4_0 *b = (const struct block_q4_0 *)vbuf;
    for (int i = 0; i < n; ++i) {
        uint8_t byte = b[i / 32].qs[(i % 32) / 2];
        int8_t q = (i % 2) ? (int8_t)(byte >> 4) : (int8_t)(byte & 0xf);
        if (q >= 8) q -= 16;
        out[i] = b[i / 32].d * (float)q;
    }
}
void ggml_f16_to_f32(const uint16_t *h, float *out, int n)
{ for (int i = 0; i < n; ++i) out[i] = ai_half_to_float(h[i]); }
void ggml_f32_to_f16(const float *x, uint16_t *out, int n)
{ for (int i = 0; i < n; ++i) out[i] = ai_float_to_half(x[i]); }

void ai_scalar_rms_norm(const float *x, const float *w, float *out, int n, float eps)
{
    float ss = 0.0f;
    for (int i = 0; i < n; ++i) ss += x[i] * x[i];
    float inv = 1.0f / sqrtf(ss / (float)n + eps);
    for (int i = 0; i < n; ++i) out[i] = x[i] * inv * w[i];
}
void ggml_softmax(const float *x, float *out, int n)
{
    float mx = x[0];
    for (int i = 1; i < n; ++i) if (x[i] > mx) mx = x[i];
    float sum = 0.0f;
    for (int i = 0; i < n; ++i) { out[i] = expf(x[i] - mx); sum += out[i]; }
    for (int i = 0; i < n; ++i) out[i] /= sum;
}
void ai_scalar_silu(const float *x, float *out, int n)
{ for (int i = 0; i < n; ++i) out[i] = x[i] / (1.0f + expf(-x[i])); }

void ggml_gemv(const float *w, const float *x, float *out, int rows, int cols)
{
    for (int r = 0; r < rows; ++r) {
        float acc = 0.0f;
        for (int c = 0; c < cols; ++c) acc += w[r * cols + c] * x[c];
        out[r] = acc;
    }
}
void ai_scalar_add(const float *a, const float *b, float *out, int n)
{ for (int i = 0; i < n; ++i) out[i] = a[i] + b[i]; }
void ai_scalar_mul(const float *a, const float *b, float *out, int n)
{ for (int i = 0; i < n; ++i) out[i] = a[i] * b[i]; }

/* ---------------- 自测 ---------------- */
static int near(const float *got, const float *ref, int n)
{
    for (int i = 0; i < n; ++i) {
        float d = fabsf(got[i] - ref[i]);
        if (d > 2e-4f + 2e-4f * fabsf(ref[i])) return 0;
    }
    return 1;
}

/* 返回通过的算子数（最多 9）；report 写每项诊断 */
int ai_ggml_scalar_selftest(char *report, size_t cap)
{
    float out[64];
    int ok = 0;
    char line[128];
#define EMIT(fmt, ...) do { int k = snprintf(line, sizeof(line), fmt, __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
#define VERIFY(name, ref) do {                                   \
        int pass = near(out, ref, (int)(sizeof(ref)/sizeof(ref[0]))); \
        EMIT("  %-10s %s\n", name, pass ? "PASS" : "FAIL");       \
        ok += pass;                                               \
    } while (0)

    if (report && cap) report[0] = 0;

    /* Q8_0：把 32 个 int8 + d 组装成一个标准 block */
    {
        struct block_q8_0 blk;
        blk.d = GGML_Q8_D;
        memcpy(blk.qs, in_q8_qs, 32);
        ggml_dequant_q8_0(&blk, out, 32);
        VERIFY("q8_0", ref_q8_0);
    }
    /* Q4_0：32 个 nibble 打包进 16 字节 */
    {
        struct block_q4_0 blk;
        blk.d = GGML_Q4_D;
        for (int i = 0; i < 16; ++i)
            blk.qs[i] = (uint8_t)((in_q4_qs[2*i] & 0xf) |
                                  ((in_q4_qs[2*i+1] & 0xf) << 4));
        ggml_dequant_q4_0(&blk, out, 32);
        VERIFY("q4_0", ref_q4_0);
    }
    ggml_f16_to_f32(in_f16, out, 8);
    VERIFY("f16->f32", ref_f16);
    ai_scalar_rms_norm(in_rms_x, in_rms_w, out, GGML_N, GGML_EPS);
    VERIFY("rms_norm", ref_rms_norm);
    ggml_softmax(in_sm_x, out, GGML_N);
    VERIFY("softmax", ref_softmax);
    ai_scalar_silu(in_sm_x, out, GGML_N);
    VERIFY("silu", ref_silu);
    {
        float w[4 * GGML_N];
        memcpy(w + 0 * GGML_N, in_w0, sizeof(in_w0));
        memcpy(w + 1 * GGML_N, in_w1, sizeof(in_w1));
        memcpy(w + 2 * GGML_N, in_w2, sizeof(in_w2));
        memcpy(w + 3 * GGML_N, in_w3, sizeof(in_w3));
        ggml_gemv(w, in_gemv_x, out, 4, GGML_N);
        VERIFY("gemv", ref_gemv);
    }
    ai_scalar_add(in_a, in_b, out, GGML_N);
    VERIFY("add", ref_add);
    ai_scalar_mul(in_a, in_b, out, GGML_N);
    VERIFY("mul", ref_mul);
    return ok;
}
