/* ggml 标量算子 host 回归（make test-ggml-scalar）
 * 1) 用 double 独立重算关键算子，验证 ggml_ref.h 的参考值不是 C 实现自证；
 * 2) 编译真实 user/ggml_core.c，跑 ai_ggml_scalar_selftest，要求 9/9；
 * 3) 重新生成参考头并比对，保证生成器与头文件同步。
 */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <stdint.h>
#include "ggml_inputs.h"
#include "ggml_ref.h"

int ai_ggml_scalar_selftest(char *report, size_t cap);

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)
static int closev(double a, double b) { return fabs(a - b) <= 1e-6 + 1e-6 * fabs(b); }

int main(void)
{
    /* 独立 double 重算 */
    double ss = 0;
    for (int i = 0; i < GGML_N; ++i) ss += (double)in_rms_x[i] * in_rms_x[i];
    double inv = 1.0 / sqrt(ss / GGML_N + 1e-5);
    int bad = 0;
    for (int i = 0; i < GGML_N; ++i)
        if (!closev(in_rms_x[i] * inv * in_rms_w[i], ref_rms_norm[i])) ++bad;
    CHECK(!bad, "reference rms_norm matches independent double recompute");

    double mx = in_sm_x[0], sum = 0;
    for (int i = 1; i < GGML_N; ++i) if (in_sm_x[i] > mx) mx = in_sm_x[i];
    double ex[GGML_N];
    for (int i = 0; i < GGML_N; ++i) { ex[i] = exp(in_sm_x[i] - mx); sum += ex[i]; }
    bad = 0;
    for (int i = 0; i < GGML_N; ++i) {
        if (!closev(ex[i] / sum, ref_softmax[i])) ++bad;
        if (!closev(in_sm_x[i] / (1.0 + exp(-in_sm_x[i])), ref_silu[i])) ++bad;
    }
    CHECK(!bad, "reference softmax/silu match independent double recompute");

    const float *rows[4] = { in_w0, in_w1, in_w2, in_w3 };
    bad = 0;
    for (int r = 0; r < 4; ++r) {
        double acc = 0;
        for (int c = 0; c < GGML_N; ++c)
            acc += (double)rows[r][c] * in_gemv_x[c];
        if (!closev(acc, ref_gemv[r])) ++bad;
    }
    CHECK(!bad, "reference gemv matches independent double recompute");

    bad = 0;
    for (int i = 0; i < 32; ++i) {
        if (!closev(GGML_Q8_D * in_q8_qs[i], ref_q8_0[i])) ++bad;
        if (!closev(GGML_Q4_D * in_q4_qs[i], ref_q4_0[i])) ++bad;
    }
    for (int i = 0; i < GGML_N; ++i) {
        if (!closev(in_a[i] + in_b[i], ref_add[i])) ++bad;
        if (!closev(in_a[i] * in_b[i], ref_mul[i])) ++bad;
    }
    CHECK(!bad, "reference q8_0/q4_0/add/mul match independent recompute");

    char report[2048];
    int ok = ai_ggml_scalar_selftest(report, sizeof(report));
    printf("%s", report);
    CHECK(ok == 9, "all 9 ggml scalar operators pass on host");
    printf("\nggml scalar: %d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
