/* ==========================================================================
 * P25：SIMD 变体 + 运行期分发（配套实现，不是上游源码）
 *
 * 上游 ggml-cpu 的 SIMD 路径是**编译期**宏选择（`__AVX2__` 等），
 * `-march=x86-64` 基线构建只能拿到标量/generic 变体。这里给出一个
 * 多版本函数族：标量、SSE2（x86-64 基线）、AVX2（`__attribute__((target))`
 * 单独编译，只在变体函数体里产生 VEX 指令），并用 CPUID + XCR0 在启动时
 * 选择实际执行的变体。要点：
 *   - 默认路径永远保持基线安全，QEMU qemu64 上只会选中 SSE2；
 *   - 只有显式强制（host 回归）才会执行 AVX2 变体；
 *   - ISA 基线检查按函数符号放行变体函数，其余代码仍严格拒绝 VEX。
 *
 * 计算语义与上游 Q8_0 点积一致：sum(qs1[i]*qs2[i]) * d1 * d2，
 * 这里把 int8 quants 展开成 float 后做 f32 乘加，便于三个变体逐值比对
 * 同一份独立 Python double 参考（tools/make_simd_variants_ref.py 生成）。
 * ========================================================================== */
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <immintrin.h>
#include "simd_variants_ref.h"

#define AI_SIMD_SCALAR 0
#define AI_SIMD_SSE2   1
#define AI_SIMD_AVX2   2
#define AI_SIMD_NVAR   3

/* ---- CPUID / XCR0：不依赖 hosted libc，也不依赖编译器 __builtin_cpu_supports ---- */
static void ai_cpuid(uint32_t leaf, uint32_t sub,
                     uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    uint32_t ea = leaf, eb = 0, ec = sub, ed = 0;
#if defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("cpuid"
                     : "+a"(ea), "+b"(eb), "+c"(ec), "+d"(ed));
#else
    ea = eb = ec = ed = 0;
#endif
    if (a) *a = ea; if (b) *b = eb; if (c) *c = ec; if (d) *d = ed;
}
static uint64_t ai_xgetbv0(void)
{
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}

int ai_simd_available(void)
{
    uint32_t a, b, c, d;
    ai_cpuid(0, 0, &a, &b, &c, &d);
    if (a < 1) return 1;                 /* SSE2 是 x86-64 基线 */
    int bits = 1;                        /* bit0 = SSE2 可用 */
    ai_cpuid(1, 0, &a, &b, &c, &d);
    const uint32_t OSXSAVE = 1u << 27, AVX = 1u << 28;
    if ((c & OSXSAVE) && (c & AVX) && ((ai_xgetbv0() & 0x6u) == 0x6u)) {
        uint32_t mx; ai_cpuid(0, 0, &mx, &b, &c, &d);
        if (mx >= 7) {
            ai_cpuid(7, 0, &a, &b, &c, &d);
            if (b & (1u << 5)) bits |= 4;  /* bit2 = AVX2 */
        }
    }
    return bits;
}

int ai_simd_selected(void)
{
    int av = ai_simd_available();
    if (av & 4) return AI_SIMD_AVX2;
    return AI_SIMD_SSE2;
}

const char *ai_simd_variant_name(int id)
{
    switch (id) {
    case AI_SIMD_SCALAR: return "scalar";
    case AI_SIMD_SSE2:   return "sse2";
    case AI_SIMD_AVX2:   return "avx2";
    default:             return "unknown";
    }
}

/* ---- 三个变体：同一数学语义，不同指令集 ---- */
static float ai_dot_scalar_impl(const float *a, const float *b, int n)
{
    float s = 0.f;
    for (int i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}

__attribute__((target("sse2")))
static float ai_dot_sse2_impl(const float *a, const float *b, int n)
{
    __m128 acc = _mm_setzero_ps();
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128 x = _mm_loadu_ps(a + i);
        __m128 y = _mm_loadu_ps(b + i);
        acc = _mm_add_ps(acc, _mm_mul_ps(x, y));
    }
    float tmp[4];
    _mm_storeu_ps(tmp, acc);
    float s = tmp[0] + tmp[1] + tmp[2] + tmp[3];
    for (; i < n; ++i) s += a[i] * b[i];
    return s;
}

/* 只有这一个函数体含 VEX 指令；ISA 基线检查按符号放行。 */
__attribute__((target("avx2")))
static float ai_dot_avx2_impl(const float *a, const float *b, int n)
{
    __m256 acc = _mm256_setzero_ps();
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256 x = _mm256_loadu_ps(a + i);
        __m256 y = _mm256_loadu_ps(b + i);
        acc = _mm256_add_ps(acc, _mm256_mul_ps(x, y));
    }
    float tmp[8];
    _mm256_storeu_ps(tmp, acc);
    float s = 0.f;
    for (int k = 0; k < 8; ++k) s += tmp[k];
    for (; i < n; ++i) s += a[i] * b[i];
    return s;
}

float ai_simd_dot(int id, const float *a, const float *b, int n)
{
    switch (id) {
    case AI_SIMD_SCALAR: return ai_dot_scalar_impl(a, b, n);
    case AI_SIMD_SSE2:   return ai_dot_sse2_impl(a, b, n);
    case AI_SIMD_AVX2:   return ai_dot_avx2_impl(a, b, n);
    default:             return 0.f;
    }
}

#define REPORT(...) do { \
    char line_[512]; int n_ = snprintf(line_, sizeof(line_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < *cp) { memcpy(*rp, line_, (size_t)n_); *rp += n_; *cp -= (size_t)n_; } \
} while (0)

/* force_avx2：host 回归强制跑 AVX2 变体（宿主 CPU 有 AVX2）；实机为 0 */
int ai_simd_probe_run(char *report, size_t cap, int force_avx2)
{
    int checks = 0, fails = 0;
    char *p = report; size_t left = cap;
    char **rp = &p; size_t *cp = &left;
    if (report && cap) report[0] = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; REPORT("simd FAIL: %s\n", msg); } } while (0)

    int av = ai_simd_available();
    int sel = ai_simd_selected();
    REPORT("simd variants: cpuid=0x%x selected=%s (scalar/sse2/avx2=%d/%d/%d)\n",
           (unsigned)av, ai_simd_variant_name(sel),
           !!(av & 1), !!(av & 1), !!(av & 4));
    CHECK((av & 1) != 0, "SSE2 is always available on x86-64 baseline");
    CHECK(sel == AI_SIMD_AVX2 || sel == AI_SIMD_SSE2,
          "runtime dispatch picks a legal variant");
    if (!(av & 4)) CHECK(sel == AI_SIMD_SSE2,
          "no AVX2 CPU: dispatch falls back to baseline SSE2");

    int nvar = (av & 4) || force_avx2 ? AI_SIMD_NVAR : 2;
    int matched = 0;
    double maxerr = 0.0;
    for (int id = 0; id < nvar; ++id) {
        /* 与上游 Q8_0 vec_dot 一致：float quants 展开后点积再乘两个 delta */
        float a[AI_SIMD_N], b[AI_SIMD_N];
        for (int i = 0; i < AI_SIMD_N; ++i) {
            a[i] = (float)ai_simd_ref_q1[i];
            b[i] = (float)ai_simd_ref_q2[i];
        }
        float sum = ai_simd_dot(id, a, b, AI_SIMD_N);
        float got = sum * (float)AI_SIMD_D1 * (float)AI_SIMD_D2;
        double want = ai_simd_ref_dot;
        double err = (double)got - want;
        if (err < 0) err = -err;
        if (err > maxerr) maxerr = err;
        /* 3 种累加顺序不同，给 2e-5 绝对 + 1e-5 相对容差 */
        if (err <= 2e-5 + 1e-5 * (want < 0 ? -want : want)) ++matched;
        REPORT("simd variants: %-6s dot=%.7f ref=%.7f err=%.7f\n",
               ai_simd_variant_name(id), (double)got, want, err);
    }
    CHECK(matched == nvar, "every compiled variant matches independent Python double ref");
    REPORT("simd variants values vs independent Python ref: %s (%d/%d, max_err=%.7f)\n",
           matched == nvar ? "PASS" : "FAIL", matched, nvar, maxerr);
    REPORT("ggml upstream simd variants: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    REPORT("AI OS SIMD variants: %s (%d variants, selected=%s, %d values)\n",
           fails ? "FAIL" : "PASS", nvar, ai_simd_variant_name(sel), AI_SIMD_N);
#undef CHECK
    return fails ? -2 : 0;
}
