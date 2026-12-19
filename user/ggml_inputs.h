/* ggml 标量算子固定输入，由 tools/make_ggml_ref.py 同步 */
#ifndef AI_GGML_INPUTS_H
#define AI_GGML_INPUTS_H

static const float in_rms_x[] = {0.5f, -1.0f, 2.0f, 0.25f, -0.75f, 1.5f, -2.0f, 0.125f};

static const float in_rms_w[] = {0.8f, 1.2f, 0.5f, 1.0f, 0.9f, 1.1f, 0.7f, 1.3f};

static const float in_sm_x[] = {1.0f, 2.0f, 0.5f, -1.0f, 0.0f, 1.5f, -0.5f, 0.25f};

static const float in_gemv_x[] = {0.5f, -0.25f, 1.0f, 0.75f, -1.5f, 0.125f, 2.0f, -0.5f};

static const float in_w0[] = {0.11f, 0.12f, 0.13f, 0.14f, 0.15f, 0.16f, 0.17f, 0.18f};

static const float in_w1[] = {0.21f, 0.22f, 0.23f, 0.24f, 0.25f, 0.26f, 0.27f, 0.28f};

static const float in_w2[] = {0.31f, 0.32f, 0.33f, 0.34f, 0.35f, 0.36f, 0.37f, 0.38f};

static const float in_w3[] = {0.41f, 0.42f, 0.43f, 0.44f, 0.45f, 0.46f, 0.47f, 0.48f};

static const float in_a[] = {1.0f, -2.0f, 0.5f, 3.0f, -0.25f, 1.5f, 0.0f, -1.0f};

static const float in_b[] = {0.5f, 0.25f, -1.0f, 2.0f, 1.5f, -0.75f, 0.125f, -0.5f};

static const int8_t in_q8_qs[] = {-8.0, -7.0, -6.0, -5.0, -4.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0, 17.0, 18.0, 19.0, 20.0, 21.0, 22.0, 23.0};

static const int8_t in_q4_qs[] = {-8.0, -7.0, -6.0, -5.0, -4.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, -8.0, -7.0, -6.0, -5.0, -4.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0};

static const uint16_t in_f16[] = {0x3c00, 0x4000, 0x3800, 0xbc00, 0x0001, 0x7bff, 0x0000, 0x3555};

#define GGML_Q8_D 0.25f
#define GGML_Q4_D 0.5f
#define GGML_EPS 1e-5f
#define GGML_N 8
#endif
