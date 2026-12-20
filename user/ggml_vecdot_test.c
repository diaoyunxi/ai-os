/* ==========================================================================
 * ggml 上游 CPU 后端量化点积算子在 AI OS 目标 ABI 上的自测（P5 阶段）
 *
 * third_party/ggml/src/ggml-cpu/quants.c 是 ggml-org/ggml @ 1b7fc2e 的
 * 未修改上游源码；以 -DGGML_CPU_GENERIC 令 arch-fallback.h 把 27 个
 * *_generic 实现重命名为公开的 ggml_vec_dot_* 符号，走纯标量/SSE2 基线
 * 路径（无 AVX/FMA/线程依赖）。
 *
 * 验证方式不是"实现自证"：每个算子的输入块由上游 quantize_row_* 生成
 * （无对应量化器的 IQ 块用确定性字节模式 + 合法 fp16 尺度），期望值由
 * 另一份上游代码 ggml-quants.c 的 dequantize_row_* 反量化后用 double
 * 独立累加得到；再与 ggml_vec_dot_* 的整数点积结果比对。
 * ========================================================================== */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "ggml.h"
#include "ggml-quants.h"
#include "ggml-cpu/quants.h"

typedef void (*vdot_fn)(int, float *, size_t, const void *, size_t,
                        const void *, size_t, int);
typedef void (*vq_fn)(const float *, void *, int64_t);
typedef void (*vdq_fn)(const void *, float *, int64_t);

#define AI_N 256              /* QK_K 的倍数，也是所有 block 大小的倍数 */
static float g_x[AI_N], g_y[AI_N], g_fx[AI_N], g_fy[AI_N];
static uint8_t g_vx[8192], g_vy[8192];

/* 上游 dequantize_row_* 的 typed 签名统一包装 */
#define DQ(name, blk) \
    static void dq_##name(const void *p, float *o, int64_t k) \
    { dequantize_row_##name((const blk *)p, o, k); }
DQ(q1_0, block_q1_0)      DQ(q2_0, block_q2_0)
DQ(q4_0, block_q4_0)      DQ(q4_1, block_q4_1)
DQ(q5_0, block_q5_0)      DQ(q5_1, block_q5_1)
DQ(q8_0, block_q8_0)
DQ(mxfp4, block_mxfp4)    DQ(nvfp4, block_nvfp4)
DQ(f8_e4m3, ggml_fp8_e4m3_t)
DQ(q2_K, block_q2_K)      DQ(q3_K, block_q3_K)
DQ(q4_K, block_q4_K)      DQ(q5_K, block_q5_K)
DQ(q6_K, block_q6_K)      DQ(q8_K, block_q8_K)
DQ(tq1_0, block_tq1_0)    DQ(tq2_0, block_tq2_0)
DQ(ptq1_0, block_ptq1_0)
DQ(iq2_xxs, block_iq2_xxs) DQ(iq2_xs, block_iq2_xs)
DQ(iq2_s, block_iq2_s)    DQ(iq3_xxs, block_iq3_xxs)
DQ(iq3_s, block_iq3_s)    DQ(iq1_s, block_iq1_s)
DQ(iq1_m, block_iq1_m)    DQ(iq4_nl, block_iq4_nl)
DQ(iq4_xs, block_iq4_xs)
#undef DQ

/* 上游没有 dequantize_row_q8_1；这里用纯位操作独立反量化 q8_1，
   不调用任何 vec_dot 实现（q8_1: fp16 d + fp16 s + int8 qs[QK8_1]）。 */
static float half_to_float(uint16_t h)
{
    uint32_t s = (uint32_t)(h >> 15) & 1u;
    uint32_t e = (uint32_t)(h >> 10) & 0x1fu;
    uint32_t m = (uint32_t)h & 0x3ffu;
    if (e == 0) {
        double v = (double)m * (1.0 / 16777216.0); /* m * 2^-24 */
        return (float)(s ? -v : v);
    }
    if (e == 31) return 0.0f;                     /* 测试数据不含 inf/nan */
    uint32_t bits = (s << 31) | ((e - 15 + 127) << 23) | (m << 13);
    float f; memcpy(&f, &bits, 4); return f;
}
static void dq_q8_1(const void *p, float *o, int64_t k)
{
    const block_q8_1 *b = (const block_q8_1 *)p;
    float d = half_to_float(*(const uint16_t *)&b->d);
    for (int64_t i = 0; i < k; ++i) {
        const block_q8_1 *blk = b + i / QK8_1;
        o[i] = (float)blk->qs[i % QK8_1] * half_to_float(*(const uint16_t *)&blk->d);
    }
    (void)d;
}

/* 上游 quantize_row_* 的签名统一包装（GGML_CPU_GENERIC 下即 *_generic） */
#define Q(name) \
    static void q_##name(const float *x, void *y, int64_t k) \
    { quantize_row_##name(x, y, k); }
Q(q1_0) Q(q2_0) Q(ptq1_0) Q(q4_0) Q(q4_1) Q(q5_0) Q(q5_1)
Q(q8_0) Q(q8_1) Q(q8_K) Q(mxfp4) Q(nvfp4) Q(f8_e4m3)
Q(q2_K) Q(q3_K) Q(q4_K) Q(q5_K) Q(q6_K) Q(tq1_0) Q(tq2_0)
Q(iq4_nl) Q(iq4_xs)
#undef Q

struct dot_case {
    const char * name;
    vdot_fn      dot;
    vdq_fn       dx, dy;
    vq_fn        qx;            /* NULL -> 确定性字节模式 */
    enum ggml_type tx, ty;
};

#define C(suf, dx, dy, qx, tx, ty) \
    { #suf, ggml_vec_dot_##suf, dq_##dx, dq_##dy, qx, \
      GGML_TYPE_##tx, GGML_TYPE_##ty }
static const struct dot_case g_cases[] = {
    C(q1_0_q8_0,     q1_0,    q8_0, q_q1_0,    Q1_0,    Q8_0),
    C(q2_0_q8_0,     q2_0,    q8_0, q_q2_0,    Q2_0,    Q8_0),
    C(f8_e4m3_f32,   f8_e4m3, q8_0, q_f8_e4m3, F8_E4M3, F32), /* dy 占位，F32 不走反量化 */
    C(q4_0_q8_0,     q4_0,    q8_0, q_q4_0,    Q4_0,    Q8_0),
    C(q4_1_q8_1,     q4_1,    q8_1, q_q4_1,    Q4_1,    Q8_1),
    C(q5_0_q8_0,     q5_0,    q8_0, q_q5_0,    Q5_0,    Q8_0),
    C(q5_1_q8_1,     q5_1,    q8_1, q_q5_1,    Q5_1,    Q8_1),
    C(q8_0_q8_0,     q8_0,    q8_0, q_q8_0,    Q8_0,    Q8_0),
    C(mxfp4_q8_0,    mxfp4,   q8_0, q_mxfp4,   MXFP4,   Q8_0),
    C(nvfp4_q8_0,    nvfp4,   q8_0, q_nvfp4,   NVFP4,   Q8_0),
    C(q2_K_q8_K,     q2_K,    q8_K, q_q2_K,    Q2_K,    Q8_K),
    C(q3_K_q8_K,     q3_K,    q8_K, q_q3_K,    Q3_K,    Q8_K),
    C(q4_K_q8_K,     q4_K,    q8_K, q_q4_K,    Q4_K,    Q8_K),
    C(q5_K_q8_K,     q5_K,    q8_K, q_q5_K,    Q5_K,    Q8_K),
    C(q6_K_q8_K,     q6_K,    q8_K, q_q6_K,    Q6_K,    Q8_K),
    C(tq1_0_q8_K,    tq1_0,   q8_K, q_tq1_0,   TQ1_0,   Q8_K),
    C(ptq1_0_q8_0,   ptq1_0,  q8_0, q_ptq1_0,  PTQ1_0,  Q8_0),
    C(tq2_0_q8_K,    tq2_0,   q8_K, q_tq2_0,   TQ2_0,   Q8_K),
    C(iq2_xxs_q8_K,  iq2_xxs, q8_K, 0,         IQ2_XXS, Q8_K),
    C(iq2_xs_q8_K,   iq2_xs,  q8_K, 0,         IQ2_XS,  Q8_K),
    C(iq2_s_q8_K,    iq2_s,   q8_K, 0,         IQ2_S,   Q8_K),
    C(iq3_xxs_q8_K,  iq3_xxs, q8_K, 0,         IQ3_XXS, Q8_K),
    C(iq1_s_q8_K,    iq1_s,   q8_K, 0,         IQ1_S,   Q8_K),
    C(iq1_m_q8_K,    iq1_m,   q8_K, 0,         IQ1_M,   Q8_K),
    C(iq4_nl_q8_0,   iq4_nl,  q8_0, q_iq4_nl,  IQ4_NL,  Q8_0),
    C(iq4_xs_q8_K,   iq4_xs,  q8_K, q_iq4_xs,  IQ4_XS,  Q8_K),
    C(iq3_s_q8_K,    iq3_s,   q8_K, 0,         IQ3_S,   Q8_K),
};
#undef C

static void make_inputs(void)
{
    for (int i = 0; i < AI_N; ++i) {
        int a = (i * 37 + i * i * 13) % 401 - 200;
        int b = (i * 91 + i * i * 7)  % 397 - 198;
        g_x[i] = (float)a / 100.0f;
        g_y[i] = (float)b / 100.0f;
    }
}

/* 确定性字节模式；前 2 字节强制为 fp16 1.0 (0x3c00)，保证 IQ 块的
   ggml_half d 是有限值。参考值由同一份字节经 dequantize_row_* 得出，
   因此不依赖任何 vec_dot 实现细节。 */
static void fill_pattern(uint8_t *p, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        p[i] = (uint8_t)(seed >> 24);
    }
    if (n >= 2) { p[0] = 0x00; p[1] = 0x3c; }
}

static vq_fn q_for_y(enum ggml_type t)
{
    switch (t) {
    case GGML_TYPE_Q8_0: return q_q8_0;
    case GGML_TYPE_Q8_1: return q_q8_1;
    case GGML_TYPE_Q8_K: return q_q8_K;
    default: return 0;
    }
}

extern void ai_ggml_vecdot_tables_init(void);

int ggml_vecdot_selftest(int verbose)
{
    ai_ggml_vecdot_tables_init();
    make_inputs();
    int total = (int)(sizeof(g_cases) / sizeof(g_cases[0]));
    int pass = 0;
    for (int i = 0; i < total; ++i) {
        const struct dot_case *c = &g_cases[i];
        size_t nx = ggml_row_size(c->tx, AI_N);
        size_t ny = (c->ty == GGML_TYPE_F32)
                    ? sizeof(float) * AI_N : ggml_row_size(c->ty, AI_N);
        if (!nx || !ny || nx > sizeof(g_vx) || ny > sizeof(g_vy)) {
            if (verbose) printf("  %-20s SKIP bad row size\n", c->name);
            continue;
        }
        memset(g_vx, 0, sizeof(g_vx));
        memset(g_vy, 0, sizeof(g_vy));
        if (c->qx) c->qx(g_x, g_vx, AI_N);
        else fill_pattern(g_vx, nx, 0xa1b2c3d4u + (uint32_t)i);

        if (c->ty == GGML_TYPE_F32) {
            memcpy(g_vy, g_y, ny);
        } else {
            vq_fn qy = q_for_y(c->ty);
            if (!qy) continue;
            qy(g_y, g_vy, AI_N);
            c->dy(g_vy, g_fy, AI_N);
        }
        if (c->ty == GGML_TYPE_F32)
            memcpy(g_fy, g_y, ny);

        c->dx(g_vx, g_fx, AI_N);
        double ref = 0.0;
        for (int j = 0; j < AI_N; ++j) ref += (double)g_fx[j] * (double)g_fy[j];

        float got = 0.0f;
        c->dot(AI_N, &got, 0, g_vx, 0, g_vy, 0, 1);
        double tol = 5e-3 * (1.0 + (ref < 0 ? -ref : ref));
        double err = (double)got - ref;
        if (err < 0) err = -err;
        if (err <= tol) ++pass;
        if (verbose)
            printf("  %-20s got=%+.5f ref=%+.5f err=%.2e\n",
                   c->name, got, ref, err);
    }
    printf("ggml upstream vec_dot: %s (%d/%d)\n",
           pass == total ? "PASS" : "FAIL", pass, total);
    return pass == total ? 0 : -1;
}
