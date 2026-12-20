/* ==========================================================================
 * P14：上游 ggml-base 本体（未修改 ggml.c / ggml-alloc.c / ggml-backend.cpp）
 *      在 AI OS 用户态的真实调用测试
 *
 * 1) 元数据函数直接来自上游 ggml.c：type_size/blck_size/row_size/type_name
 * 2) 用上游 API 构建**真实 ggml_cgraph**：ggml_init -> new_tensor_2d ->
 *    mul_mat -> new_graph -> build_forward_expand，检查拓扑与张量形状
 * 3) 调上游 ggml_quantize_chunk() 做 Q4_0 量化（真实量化入口）
 * 4) 用上游 ggml_vec_dot_q4_0_q8_0 执行点积
 * 期望值由 tools/make_ggml_base_ref.py 按上游算法规范独立 Python 实现
 * （不调用任何 C/ggml 代码），写入 ggml_base_ref.h。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "ggml.h"
#include "ggml-quants.h"
#include "ggml_base_ref.h"

extern void quantize_row_q8_0(const float *x, void *y, int64_t k);
extern void ggml_vec_dot_q4_0_q8_0(int n, float *s, size_t bs,
                                   const void *vx, size_t bx,
                                   const void *vy, size_t by, int nrc);
extern void ai_ggml_vecdot_tables_init(void);

static int checks, fails;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; \
        printf("base FAIL: %s\n", msg); } } while (0)

int ai_ggml_base_run(char *report, size_t cap)
{
    char line[256];
#define REPORT(...) do { int k = snprintf(line, sizeof(line), __VA_ARGS__); \
        if (report && cap > 1) { size_t used = strlen(report); \
            if (used + (size_t)k + 1 < cap) strcat(report, line); } } while (0)
    if (report && cap) report[0] = 0;
    checks = fails = 0;
    printf("ggml base diag: tables init start\n");
    ai_ggml_vecdot_tables_init();
    printf("ggml base diag: tables init done\n");

    /* ---- 1) 上游本体元数据 ---- */
    CHECK(ggml_type_size(GGML_TYPE_F32) == 4, "ggml_type_size(F32)");
    CHECK(ggml_type_size(GGML_TYPE_Q4_0) == sizeof(block_q4_0),
          "ggml_type_size(Q4_0)");
    CHECK(ggml_blck_size(GGML_TYPE_Q4_0) == QK4_0, "ggml_blck_size(Q4_0)");
    CHECK(ggml_blck_size(GGML_TYPE_Q8_K) == QK_K, "ggml_blck_size(Q8_K)");
    CHECK(ggml_row_size(GGML_TYPE_Q4_0, 64) == 36, "ggml_row_size(Q4_0,64)");
    CHECK(!strcmp(ggml_type_name(GGML_TYPE_Q4_0), "q4_0"), "ggml_type_name");

    /* ---- 2) 真实 ggml_cgraph ---- */
    struct ggml_init_params ip;
    memset(&ip, 0, sizeof(ip));
    ip.mem_size = 512 * 1024;
    ip.mem_buffer = (void *)0;
    ip.no_alloc = false;
    printf("ggml base diag: ggml_init start\n");
    struct ggml_context *ctx = ggml_init(ip);
    printf("ggml base diag: ggml_init done\n");
    CHECK(ctx != (struct ggml_context *)0, "ggml_init");
    if (!ctx) { REPORT("base: ggml_init failed\n"); return -1; }
    struct ggml_tensor *a = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, 64, 16);
    struct ggml_tensor *b = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, 64, 16);
    CHECK(a && b, "ggml_new_tensor_2d");
    CHECK(a && a->ne[0] == 64 && a->ne[1] == 16 && a->type == GGML_TYPE_F32,
          "tensor a shape/type");
    CHECK(a && ggml_nbytes(a) == 64 * 16 * 4, "ggml_nbytes(a)");
    struct ggml_tensor *c = ggml_mul_mat(ctx, a, b);
    CHECK(c != (struct ggml_tensor *)0, "ggml_mul_mat");
    CHECK(c && c->op == GGML_OP_MUL_MAT, "mul_mat op");
    CHECK(c && c->ne[0] == 16 && c->ne[1] == 16, "mul_mat result shape");
    CHECK(c && c->src[0] == a && c->src[1] == b, "mul_mat src topology");
    struct ggml_cgraph *g = ggml_new_graph(ctx);
    CHECK(g != (struct ggml_cgraph *)0, "ggml_new_graph");
    ggml_build_forward_expand(g, c);
    int nn = ggml_graph_n_nodes(g);
    CHECK(nn == AI_BASE_REF_NNODES, "ggml_graph_n_nodes");
    CHECK(nn == 1 && ggml_graph_node(g, 0) == c, "graph node is mul_mat");
    CHECK(ggml_graph_node(g, -1) == c, "graph node negative index");
    REPORT("base cgraph: nodes=%d op=%d ne=[%lld,%lld] nbytes_a=%zu\n",
           nn, (int)c->op, (long long)c->ne[0], (long long)c->ne[1],
           (size_t)ggml_nbytes(a));

    printf("ggml base diag: cgraph done\n");
    /* ---- 3) 上游 ggml_quantize_chunk 真实量化入口 ---- */
    float x[AI_BASE_REF_N];
    for (int j = 0; j < AI_BASE_REF_N; ++j) x[j] = ai_base_ref_x[j];
    uint8_t q4[128];
    memset(q4, 0xcc, sizeof(q4));
    size_t qn = ggml_quantize_chunk(GGML_TYPE_Q4_0, x, q4, 0, 1,
                                    AI_BASE_REF_N, (const float *)0);
    CHECK(qn == AI_BASE_REF_Q4_BYTES, "ggml_quantize_chunk byte count");
    int qdiff = 0;
    for (int j = 0; j < (int)qn && j < AI_BASE_REF_Q4_BYTES; ++j)
        if (q4[j] != ai_base_ref_q4[j]) ++qdiff;
    CHECK(qdiff == 0, "Q4_0 bytes vs independent Python implementation");
    if (qdiff) {
        for (int j = 0; j < 8; ++j)
            printf("base q4[%d]=%02x want=%02x\n", j, q4[j], ai_base_ref_q4[j]);
    }
    REPORT("base quantize_chunk: %zu bytes, byte-diff=%d\n", (size_t)qn, qdiff);

    printf("ggml base diag: quantize done\n");
    /* ---- 4) 上游点积算子 ---- */
    void *q8 = malloc(ggml_row_size(GGML_TYPE_Q8_0, AI_BASE_REF_N));
    if (!q8) { REPORT("base: q8 alloc failed\n"); ggml_free(ctx); return -2; }
    quantize_row_q8_0(x, q8, AI_BASE_REF_N);
    float s = 0.0f;
    ggml_vec_dot_q4_0_q8_0(AI_BASE_REF_N, &s, 0, q4, 0, q8, 0, 1);
    double err = (double)s - ai_base_ref_dot;
    if (err < 0) err = -err;
    CHECK(err <= 0.05 * (1.0 + fabs(ai_base_ref_dot)), "vec_dot vs Python ref");
    printf("base vec_dot: %.5f (ref %.5f, err %.5f)\n",
           s, (float)ai_base_ref_dot, (float)err);
    free(q8);
    ggml_free(ctx);

    printf("ggml base diag: vec_dot done\n");
    printf("ggml upstream base: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    printf("AI OS ggml-base: upstream ggml.c + alloc + backend %s\n",
           fails ? "FAIL" : "PASS");
    if (fails) { REPORT("base: selftest mismatch\n"); return -3; }
    return 0;
#undef REPORT
}
