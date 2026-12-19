/* 由 tools/make_ggml_ref.py 生成，勿手改 */
#ifndef AI_GGML_REF_H
#define AI_GGML_REF_H

static const float ref_q8_0[] = {
    -2.0f, -1.75f, -1.5f, -1.25f,
    -1.0f, -0.75f, -0.5f, -0.25f,
    0.0f, 0.25f, 0.5f, 0.75f,
    1.0f, 1.25f, 1.5f, 1.75f,
    2.0f, 2.25f, 2.5f, 2.75f,
    3.0f, 3.25f, 3.5f, 3.75f,
    4.0f, 4.25f, 4.5f, 4.75f,
    5.0f, 5.25f, 5.5f, 5.75f,
};
#define REF_Q8_0_N 32

static const float ref_q4_0[] = {
    -4.0f, -3.5f, -3.0f, -2.5f,
    -2.0f, -1.5f, -1.0f, -0.5f,
    0.0f, 0.5f, 1.0f, 1.5f,
    2.0f, 2.5f, 3.0f, 3.5f,
    -4.0f, -3.5f, -3.0f, -2.5f,
    -2.0f, -1.5f, -1.0f, -0.5f,
    0.0f, 0.5f, 1.0f, 1.5f,
    2.0f, 2.5f, 3.0f, 3.5f,
};
#define REF_Q4_0_N 32

static const float ref_f16[] = {
    1.0f, 2.0f, 0.5f, -1.0f,
    5.96046448e-08f, 65504.0f, 0.0f, 0.333251953f,
};
#define REF_F16_N 8

static const float ref_rms_norm[] = {
    0.324700555f, -0.974101666f, 0.811751389f, 0.202937847f,
    -0.547932187f, 1.33938979f, -1.13645194f, 0.131909601f,
};
#define REF_RMS_NORM_N 8

static const float ref_softmax[] = {
    0.139426354f, 0.379000125f, 0.0845663587f, 0.0188693052f,
    0.0512920893f, 0.229875196f, 0.0311102248f, 0.0658603464f,
};
#define REF_SOFTMAX_N 8

static const float ref_silu[] = {
    0.731058579f, 1.76159416f, 0.311229666f, -0.268941421f,
    0.0f, 1.22636171f, -0.188770334f, 0.140544125f,
};
#define REF_SILU_N 8

static const float ref_gemv[] = {
    0.305f, 0.5175f, 0.73f, 0.9425f,
};
#define REF_GEMV_N 4

static const float ref_add[] = {
    1.5f, -1.75f, -0.5f, 5.0f,
    1.25f, 0.75f, 0.125f, -1.5f,
};
#define REF_ADD_N 8

static const float ref_mul[] = {
    0.5f, -0.5f, -0.5f, 6.0f,
    -0.375f, -1.125f, 0.0f, 0.5f,
};
#define REF_MUL_N 8

#endif
