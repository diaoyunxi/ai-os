/* AI OS sysroot libm 子集 vs 宿主 libm 数值比对（make test-libm）
 * libm.c 以 -D 重命名符号后编译，避免与 glibc 冲突；逐函数做相对/绝对误差断言。
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define AI(name) ai_##name
float ai_fabsf(float), ai_copysignf(float, float), ai_sqrtf(float);
float ai_floorf(float), ai_ceilf(float), ai_truncf(float), ai_roundf(float);
float ai_fmaf(float, float, float), ai_fmodf(float, float);
float ai_frexpf(float, int *), ai_ldexpf(float, int), ai_modff(float, float *);
float ai_expf(float), ai_exp2f(float), ai_logf(float), ai_log2f(float);
float ai_powf(float, float), ai_tanhf(float), ai_sinf(float), ai_cosf(float);
float ai_hypotf(float, float), ai_coshf(float);
float ai_half_to_float(uint16_t);
uint16_t ai_float_to_half(float);

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

static int closef(float got, float want, float rtol, float atol)
{
    if (isnan(want)) return isnan(got);
    if (isinf(want)) return got == want;
    float d = fabsf(got - want);
    return d <= atol + rtol * fabsf(want);
}

/* 独立的 binary16 参考解码（走宿主 ldexpf，不复用被测位运算） */
static float host_half_to_float(uint16_t h)
{
    int sign = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = ldexpf((float)m, -24);
    else if (e == 31) v = m ? NAN : INFINITY;
    else v = ldexpf(1.0f + (float)m / 1024.0f, e - 15);
    return sign ? -v : v;
}

static const float xs[] = {
    -8.0f, -3.5f, -1.25f, -0.5f, -0.001f, 0.0f, 0.001f, 0.25f,
    0.5f, 0.7071f, 1.0f, 1.4142f, 2.0f, 3.5f, 7.25f, 20.0f, 64.0f
};
#define NX ((int)(sizeof(xs)/sizeof(xs[0])))

#define CMP1(fn, rtol, atol) do {                                   \
        int bad = 0;                                                \
        for (int i = 0; i < NX; ++i) {                              \
            float g = AI(fn)(xs[i]), w = fn(xs[i]);                  \
            if (!closef(g, w, rtol, atol)) {                         \
                if (!bad) printf("     %s first diff x=%g got=%g want=%g\n", \
                                 #fn, (double)xs[i], (double)g, (double)w); \
                ++bad;                                               \
            }                                                        \
        }                                                            \
        CHECK(!bad, #fn " matches host libm");                        \
    } while (0)

int main(void)
{
    CMP1(fabsf, 0, 0);
    CMP1(sqrtf, 1e-6f, 1e-6f);
    CMP1(floorf, 0, 0);
    CMP1(ceilf, 0, 0);
    CMP1(truncf, 0, 0);
    CMP1(roundf, 0, 0);
    CMP1(expf, 2e-5f, 1e-6f);
    CMP1(exp2f, 3e-5f, 1e-6f);
    CMP1(logf, 2e-5f, 1e-6f);
    CMP1(log2f, 3e-5f, 1e-6f);
    CMP1(tanhf, 2e-5f, 1e-6f);
    CMP1(sinf, 5e-5f, 1e-6f);
    CMP1(cosf, 5e-5f, 1e-6f);
    CMP1(coshf, 3e-5f, 1e-6f);

    /* 双输入函数 */
    int bad = 0;
    for (int i = 0; i < NX; ++i) for (int j = 0; j < NX; ++j) {
        float a = xs[i], b = xs[j];
        if (!closef(ai_powf(a, b), powf(a, b), 1e-4f, 1e-5f)) ++bad;
        if (!closef(ai_hypotf(a, b), hypotf(a, b), 1e-6f, 1e-6f)) ++bad;
        if (!closef(ai_copysignf(a, b), copysignf(a, b), 0, 0)) ++bad;
        if (b != 0.0f && !closef(ai_fmodf(a, b), fmodf(a, b), 1e-5f, 1e-5f)) ++bad;
        if (!closef(ai_fmaf(a, b, 0.25f), fmaf(a, b, 0.25f), 1e-6f, 1e-6f)) ++bad;
    }
    CHECK(!bad, "powf/hypotf/copysignf/fmodf/fmaf match host libm");

    bad = 0;
    for (int i = 0; i < NX; ++i) {
        int e1, e2; float ip1, ip2;
        float m1 = ai_frexpf(xs[i], &e1), m2 = frexpf(xs[i], &e2);
        if (e1 != e2 || !closef(m1, m2, 0, 0)) ++bad;
        float frac1 = ai_modff(xs[i], &ip1), frac2 = modff(xs[i], &ip2);
        if (!closef(frac1, frac2, 0, 0) || !closef(ip1, ip2, 0, 0)) ++bad;
        for (int e = -20; e <= 20; e += 7)
            if (!closef(ai_ldexpf(xs[i], e), ldexpf(xs[i], e), 1e-6f, 1e-30f)) ++bad;
    }
    CHECK(!bad, "frexpf/ldexpf/modff match host libm");

    /* fp16 <-> fp32：与独立软件参考（ldexpf 路径）比对，不用被测实现自证 */
    bad = 0;
    uint16_t patterns[] = { 0x0000, 0x0001, 0x03ff, 0x0400, 0x3c00, 0x3e00,
                           0x3800, 0x7bff, 0x7c00, 0x8000, 0xbc00, 0xfc00 };
    for (unsigned i = 0; i < sizeof(patterns)/sizeof(patterns[0]); ++i) {
        uint16_t h = patterns[i];
        float want = host_half_to_float(h);
        float got = ai_half_to_float(h);
        if (isnan(want)) { if (!isnan(got)) ++bad; }
        else if (!closef(got, want, 0, 0)) ++bad;
        if ((h & 0x7c00u) != 0x7c00u) {
            uint16_t back = ai_float_to_half(want);
            if (back != h && !(want == 0.0f && back == 0x8000u)) ++bad;
        }
    }
    for (int i = 0; i < NX; ++i) {
        uint16_t got = ai_float_to_half(xs[i]);
        float back = ai_half_to_float(got);
        if (!closef(back, xs[i], 1e-3f, 1e-3f)) ++bad;
    }
    CHECK(!bad, "ai_half_to_float / ai_float_to_half match independent reference");

    printf("\nlibm subset: %d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
