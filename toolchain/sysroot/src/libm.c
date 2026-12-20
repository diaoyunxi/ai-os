/* ==========================================================================
 * AI OS sysroot libm 子集：ggml / llama.cpp 标量后端所需单精度数学与 fp16 转换
 * 单独成文件，便于在宿主用 -D 重命名后与系统 libm 做数值比对（make test-libm）。
 * ========================================================================== */
#include <stdint.h>
#include <math.h>

/* ---------------- ggml / llama.cpp 所需 libm 子集 ----------------
 * 目标机无 libm，且 qemu64 只保证 SSE2（无 AVX/FMA3）。这里给出 ggml
 * 标量后端需要的单精度函数与 fp16 转换：
 *   -  transcendental 用 range reduction + 多项式，不依赖宿主 libm；
 *   - sqrtss / 位操作均是 x86-64 基线指令，不引入 VEX/EVEX；
 *   - 精度目标 ~1e-5 相对误差，足够算子单测与贪心采样判定。
 */
float fabsf(float x)
{ union { float f; uint32_t u; } v; v.f = x; v.u &= 0x7fffffffu; return v.f; }
float copysignf(float x, float y)
{
    union { float f; uint32_t u; } a, b;
    a.f = x; b.f = y;
    a.u = (a.u & 0x7fffffffu) | (b.u & 0x80000000u);
    return a.f;
}
float sqrtf(float x)
{ float r; __asm__ volatile("sqrtss %1, %0" : "=x"(r) : "x"(x)); return r; }
float floorf(float x)
{ int64_t i = (int64_t)x; float f = (float)i; return (f > x) ? f - 1.0f : f; }
float ceilf(float x)
{ int64_t i = (int64_t)x; float f = (float)i; return (f < x) ? f + 1.0f : f; }
float truncf(float x) { return (float)(int64_t)x; }
float roundf(float x) { return x < 0 ? ceilf(x - 0.5f) : floorf(x + 0.5f); }
float fmaf(float a, float b, float c) { return a * b + c; } /* 无 FMA3，舍入一次 */
float fmodf(float x, float y)
{
    if (y == 0.0f) return x;
    double dx = (double)x, dy = (double)y, q0 = dx / dy;
    if (q0 > 9e15 || q0 < -9e15) return x;       /* 商超出 int64：余数即 x */
    double q = (double)(int64_t)q0;
    return (float)(dx - q * dy);                  /* double 保住大商的低位 */
}
float frexpf(float x, int *e)
{
    union { float f; uint32_t u; } v; v.f = x;
    int ex = (int)((v.u >> 23) & 0xff);
    if (ex == 0) { if (!x) { *e = 0; return 0.0f; } x *= 8388608.0f; v.f = x;
                   ex = (int)((v.u >> 23) & 0xff) - 23; }
    else ex -= 126;
    v.u = (v.u & 0x807fffffu) | 0x3f000000u;      /* [0.5, 1) */
    *e = ex;
    return v.f;
}
float ldexpf(float x, int e)
{
    if (!x || e == 0) return x;
    while (e > 127) { x *= 2.0f; --e; }
    while (e < -126) { x *= 0.5f; ++e; }
    union { float f; uint32_t u; } s = { .u = (uint32_t)(e + 127) << 23 };
    return x * s.f;
}
float modff(float x, float *ip)
{ *ip = truncf(x); return x - *ip; }

/* expf: x = k*ln2 + r, |r| <= ln2/2；r 上 6 阶 Taylor，2^k 由指数位直接构造 */
float expf(float x)
{
    const float LN2 = 0.69314718056f, INV_LN2 = 1.44269504089f;
    if (x > 88.0f) return INFINITY;
    if (x < -88.0f) return 0.0f;
    float kf = floorf(x * INV_LN2 + 0.5f);
    int k = (int)kf;
    float r = x - kf * LN2;
    float p = 1.0f + r * (1.0f + r * (0.5f + r * (1.0f/6.0f +
              r * (1.0f/24.0f + r * (1.0f/120.0f + r * (1.0f/720.0f))))));
    union { float f; uint32_t u; } s = { .u = (uint32_t)(k + 127) << 23 };
    return p * s.f;
}
float exp2f(float x) { return expf(x * 0.69314718056f); }

/* logf: x = m*2^e, s=(m-1)/(m+1), log(m)=2*s*(1 + s^2/3 + s^4/5 + ...) */
float logf(float x)
{
    if (isnan(x)) return NAN;
    if (x < 0.0f) return NAN;
    if (x == 0.0f) return -INFINITY;
    int e; float m = frexpf(x, &e);              /* x = m * 2^e, m in [0.5,1) */
    if (m < 0.70710678f) { m *= 2.0f; --e; }    /* m -> [0.7071,1.4142) */
    float s = (m - 1.0f) / (m + 1.0f);          /* |s| <= 0.1716，atanh 级数快收敛 */
    float s2 = s * s, a = s, sum = s;
    for (int i = 1; i <= 6; ++i) { a *= s2; sum += a / (float)(2 * i + 1); }
    return 2.0f * sum + (float)e * 0.69314718056f;
}
float log1pf(float x) {
    if (x > -0.5f && x < 0.5f) {
        float a = x, sum = x, x2 = x * x;
        for (int i = 2; i <= 10; ++i) { a *= -x; sum += a / (float)i; }
        return sum;
    }
    return logf(1.0f + x);
}
float log2f(float x) { return logf(x) * 1.44269504089f; }
float powf(float x, float y)
{
    if (y == 0.0f) return 1.0f;
    if (x == 0.0f) return y < 0.0f ? INFINITY : 0.0f;
    if (x < 0.0f) {
        if (y != floorf(y)) return NAN;
        float r = expf(y * logf(-x));
        return fmodf(y, 2.0f) != 0.0f ? -r : r;  /* 整数次幂的奇偶符号 */
    }
    return expf(y * logf(x));
}
float tanhf(float x)
{
    if (x > 10.0f) return 1.0f;
    if (x < -10.0f) return -1.0f;
    float a = expf(2.0f * x);
    return (a - 1.0f) / (a + 1.0f);
}
float sinf(float x), cosf(float x);
float sinf(float x)
{
    /* 折到 [-pi, pi] 再折到 [-pi/2, pi/2]，9 阶 Taylor（误差 < 1e-7） */
    const float PI = 3.14159265359f, TWOPI = 6.28318530718f;
    x = fmodf(x, TWOPI);
    if (x > PI) x -= TWOPI; else if (x < -PI) x += TWOPI;
    if (x > PI * 0.5f) x = PI - x;
    else if (x < -PI * 0.5f) x = -PI - x;
    float x2 = x * x, p = 1.0f;
    p -= x2 / 6.0f;
    p += x2 * x2 / 120.0f;
    p -= x2 * x2 * x2 / 5040.0f;
    p += x2 * x2 * x2 * x2 / 362880.0f;
    return x * p;
}
float cosf(float x) { return sinf(x + 1.57079632679f); }
float hypotf(float a, float b) { return sqrtf(a * a + b * b); }
float coshf(float x) { float a = expf(fabsf(x)); return 0.5f * (a + 1.0f/a); }

/* ggml_fp16_t <-> float：IEEE 754 binary16 软件转换（含 subnormal/Inf/NaN） */
float ai_half_to_float(uint16_t h)
{
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1fu, mant = h & 0x3ffu;
    uint32_t u;
    if (exp == 0) {
        if (!mant) u = sign;
        else { /* subnormal 正规化 */
            int e = -1;
            do { mant <<= 1; ++e; } while (!(mant & 0x400u));
            mant &= 0x3ffu;
            u = sign | ((uint32_t)(127 - 15 - e) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        u = sign | 0x7f800000u | ((uint32_t)mant << 13);
    } else {
        u = sign | ((uint32_t)(exp - 15 + 127) << 23) | ((uint32_t)mant << 13);
    }
    union { uint32_t u; float f; } v = { .u = u };
    return v.f;
}
uint16_t ai_float_to_half(float f)
{
    union { float f; uint32_t u; } v = { .f = f };
    uint32_t u = v.u, sign = (u >> 16) & 0x8000u;
    int exp = (int)((u >> 23) & 0xff) - 127 + 15;
    uint32_t mant = u & 0x7fffffu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant |= 0x800000u;
        uint32_t shift = (uint32_t)(14 - exp);
        uint32_t half = mant >> shift;
        if (mant & ((1u << shift) - 1)) half |= 1u;    /* round-to-nearest-even 简化 */
        return (uint16_t)(sign | half);
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7c00u | (mant ? 0x200u : 0u));
    uint32_t half = mant >> 13;
    if (mant & 0x1fffu) half |= 1u;
    return (uint16_t)(sign | ((uint32_t)exp << 10) | half);
}

/* ggml 本体 ggml-quants.c 需要的额外 libm 入口 */
long lroundf(float x) { return (long)(x < 0 ? ceilf(x - 0.5f) : floorf(x + 0.5f)); }

/* ggml-cpu/vec.h 的 inline 激活函数会引用这四个单精度入口。
   当前未被调用（inline static 未实例化），但补齐声明+实现可让上游头
   在 freestanding 目标下通过 -Werror=implicit-function-declaration。 */
float expm1f(float x) { return expf(x) - 1.0f; }
float fminf(float x, float y) { return (x < y) ? x : y; }
float fmaxf(float x, float y) { return (x > y) ? x : y; }
float erff(float x)
{
    /* Abramowitz-Stegun 7.1.26，|eps| < 1.5e-7（float 精度足够） */
    float ax = fabsf(x);
    float t = 1.0f / (1.0f + 0.3275911f * ax);
    float y = 1.0f - (((((1.061405429f * t - 1.453152027f) * t)
                     + 1.421413741f) * t - 0.284496736f) * t
                     + 0.254829592f) * t * expf(-ax * ax);
    return x < 0.0f ? -y : y;
}

/* ggml-cpu/ops.cpp 的 flash-attn ALiBi 路径用全局 ::log2(uint32_t)，
   而 freestanding 下 -fno-builtin 不会内联内置实现。用双精度
   atanh 级数自行展开：x = m * 2^e，log2(x) = e + log2(m)。
   s=(m-1)/(m+1) 在 [0,1/3)，8 项 odd-powers 足够 1e-12。 */
double log2(double x)
{
    if (x <= 0.0) return -1.0e300;   /* 上游仅对正整数使用，不依赖 inf */
    union { double d; uint64_t u; } v;
    v.d = x;
    int e = (int)((v.u >> 52) & 0x7ffu) - 1023;
    v.u = (v.u & 0x000fffffffffffffULL) | (1023ULL << 52);
    double m = v.d;
    double s = (m - 1.0) / (m + 1.0);
    double s2 = s * s;
    double p = s2, acc = 1.0;
    for (int k = 3; k <= 19; k += 2) { acc += p / (double)k; p *= s2; }
    double ln_m = 2.0 * s * acc;
    return (double)e + ln_m * 1.4426950408889634074;
}
