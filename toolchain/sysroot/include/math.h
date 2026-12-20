#ifndef _AI_MATH_H
#define _AI_MATH_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

double fabs(double x);
double floor(double x);
double ceil(double x);
double sqrt(double x);
double pow(double x, double y);
double log(double x);
double log2(double x);
double exp(double x);
double fmod(double x, double y);

/* ggml / llama.cpp 标量后端所需的单精度 libm 子集（toolchain/sysroot/src/libc.c） */
float fabsf(float x);
float copysignf(float x, float y);
float sqrtf(float x);
float floorf(float x);
float ceilf(float x);
float truncf(float x);
float roundf(float x);
float fmaf(float a, float b, float c);
float fmodf(float x, float y);
float frexpf(float x, int *e);
float ldexpf(float x, int e);
float modff(float x, float *ip);
float expf(float x);
float exp2f(float x);
float expm1f(float x);
float fminf(float x, float y);
float fmaxf(float x, float y);
float erff(float x);
float logf(float x);
float log1pf(float x);
float log2f(float x);
float powf(float x, float y);
float tanhf(float x);
float sinf(float x);
float cosf(float x);
float hypotf(float a, float b);
float coshf(float x);
long lroundf(float x);

/* IEEE 754 binary16 <-> binary32（ggml_fp16_t 软件转换） */
float    ai_half_to_float(uint16_t h);
uint16_t ai_float_to_half(float f);

#define HUGE_VAL  1.7976931348623157e308
#define HUGE_VALF 3.402823466e38f
#define INFINITY  (__builtin_inff())
#define NAN       (__builtin_nanf(""))
#define M_PI      3.14159265358979323846
#define M_E       2.7182818284590452354
#define signbit(x) __builtin_signbit(x)
#define isfinite(x) __builtin_isfinite(x)
#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#ifdef __cplusplus
}
#endif
#endif
