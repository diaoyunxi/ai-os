/* P25 host 回归：强制跑全部 3 个 SIMD 变体，验证运行期分发与独立 Python 参考。 */
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include "simd_variants_ref.h"

int ai_simd_available(void);
int ai_simd_selected(void);
const char *ai_simd_variant_name(int id);
float ai_simd_dot(int id, const float *a, const float *b, int n);
int ai_simd_probe_run(char *report, size_t cap, int force_avx2);

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

int main(void)
{
    static char rep[4096];
    int av = ai_simd_available();
    CHECK((av & 1) != 0, "SSE2 baseline is reported available");
    printf("simd host: cpuid=0x%x selected=%s\n",
           (unsigned)av, ai_simd_variant_name(ai_simd_selected()));

    /* 三个变体逐个与独立 Python double 参考比对（含强制 AVX2） */
    float a[AI_SIMD_N], b[AI_SIMD_N];
    for (int i = 0; i < AI_SIMD_N; ++i) {
        a[i] = (float)ai_simd_ref_q1[i];
        b[i] = (float)ai_simd_ref_q2[i];
    }
    for (int id = 0; id < 3; ++id) {
        float got = ai_simd_dot(id, a, b, AI_SIMD_N) *
                    (float)AI_SIMD_D1 * (float)AI_SIMD_D2;
        double err = (double)got - ai_simd_ref_dot;
        if (err < 0) err = -err;
        CHECK(err <= 2e-5 + 1e-5 * fabs(ai_simd_ref_dot),
              "variant matches independent Python double ref");
        printf("  variant %-6s dot=%.9g ref=%.9g err=%.9g\n",
               ai_simd_variant_name(id), (double)got, ai_simd_ref_dot, err);
    }
    CHECK(ai_simd_selected() == 2 || ai_simd_selected() == 1,
          "runtime dispatch selected a legal variant");
    if (av & 4)
        CHECK(ai_simd_selected() == 2, "AVX2 host dispatches to the AVX2 variant");
    else
        CHECK(ai_simd_selected() == 1, "non-AVX2 host falls back to baseline SSE2");

    int rc = ai_simd_probe_run(rep, sizeof(rep), 1);
    printf("%s", rep);
    CHECK(rc == 0, "probe report passes all internal checks");
    CHECK(strstr(rep, "3 variants") != NULL ||
          strstr(rep, "2 variants") != NULL, "probe reports compiled variant count");

    printf("simd variants host: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
