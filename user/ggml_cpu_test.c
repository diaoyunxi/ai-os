/* ==========================================================================
 * P15：未修改的上游 ggml-cpu 后端**真正执行一张计算图**
 *
 * 与 P14 的区别：P14 只调上游 ggml.c 的图构建 / 量化入口；本测试用上游
 * ggml-cpu.c 的 ggml_graph_plan + ggml_graph_compute，遍历 cgraph->nodes
 * 分派到上游 ops.cpp（13018 行）的 ggml_compute_forward_* 实现。
 *
 * 输入与 24 个期望输出全部由 tools/make_ggml_cpu_ref.py 的独立 Python
 * double 实现生成（不调用任何 C/ggml 代码）。宿主回归与 AI OS ring3 实机
 * 用同一份源码。未修改任何 vendored 上游源码。
 * ========================================================================== */
#include "ggml.h"
#include "ggml-cpu.h"
#include "ggml_cpu_ref.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define REPORT(...) do { \
    char line_[512]; int n_ = snprintf(line_, sizeof(line_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < *cp) { memcpy(*rp, line_, (size_t)n_); *rp += n_; *cp -= (size_t)n_; } \
} while (0)

int ai_ggml_cpu_graph_run(char *report, size_t cap)
{
    int checks = 0, fails = 0;
    char *p = report; size_t left = cap;
    char **rp = &p; size_t *cp = &left;
    if (report && cap) report[0] = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; REPORT("cpu graph FAIL: %s\n", msg); } } while (0)

    struct ggml_init_params ip = { /* mem_size */ 1024 * 1024,
                                   /* mem_buffer */ NULL,
                                   /* no_alloc   */ false };
    struct ggml_context *ctx = ggml_init(ip);
    if (!ctx) { REPORT("cpu graph: ggml_init failed\n"); return -1; }

    struct ggml_tensor *x = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, AI_CPU_N, AI_CPU_M);
    struct ggml_tensor *w = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, AI_CPU_N, AI_CPU_N);
    struct ggml_tensor *bias = ggml_new_tensor_1d(ctx, GGML_TYPE_F32, AI_CPU_N);
    CHECK(x && w && bias, "tensor allocation");
    for (int j = 0; j < AI_CPU_M; ++j)
        for (int i = 0; i < AI_CPU_N; ++i)
            ggml_set_f32_nd(x, i, j, 0, 0, (float)ai_cpu_ref_x[j * AI_CPU_N + i]);
    for (int r = 0; r < AI_CPU_N; ++r)
        for (int k = 0; k < AI_CPU_N; ++k)
            ggml_set_f32_nd(w, k, r, 0, 0, (float)ai_cpu_ref_w[r * AI_CPU_N + k]);
    for (int i = 0; i < AI_CPU_N; ++i)
        ggml_set_f32_1d(bias, i, (float)ai_cpu_ref_bias[i]);

    /* 7 个上游算子节点：mul_mat -> add -> silu -> soft_max -> scale
       -> rms_norm -> add */
    struct ggml_tensor *a = ggml_mul_mat(ctx, w, x);
    struct ggml_tensor *b = ggml_add(ctx, a, bias);
    struct ggml_tensor *c = ggml_silu(ctx, b);
    struct ggml_tensor *d = ggml_soft_max(ctx, c);
    struct ggml_tensor *e = ggml_scale(ctx, d, (float)AI_CPU_SCALE);
    struct ggml_tensor *f = ggml_rms_norm(ctx, e, (float)AI_CPU_EPS);
    struct ggml_tensor *out = ggml_add(ctx, f, c);

    struct ggml_cgraph *gf = ggml_new_graph(ctx);
    ggml_build_forward_expand(gf, out);
    CHECK(ggml_graph_n_nodes(gf) == AI_CPU_NODES, "cgraph node count");
    CHECK(ggml_graph_node(gf, -1) == out, "cgraph last node is out");
    CHECK(out->ne[0] == AI_CPU_N && out->ne[1] == AI_CPU_M, "output shape");
    REPORT("cpu graph: nodes=%d n_threads=1 ops=mul_mat/add/silu/soft_max/scale/rms_norm/add\n",
           ggml_graph_n_nodes(gf));

    /* 上游 ggml-cpu.c 的真正执行入口 */
    struct ggml_cplan plan = ggml_graph_plan(gf, 1, NULL);
    CHECK(plan.n_threads == 1, "cplan uses single thread");
    if (plan.work_size) {
        plan.work_data = (uint8_t *)malloc(plan.work_size);
        CHECK(plan.work_data != NULL, "cplan work buffer");
        if (plan.work_data) memset(plan.work_data, 0, plan.work_size);
    }
    enum ggml_status st = ggml_graph_compute(gf, &plan);
    CHECK(st == GGML_STATUS_SUCCESS, "ggml_graph_compute status");
    REPORT("cpu graph: compute status=%d work_size=%zu\n", (int)st, plan.work_size);

    int matched = 0;
    double maxerr = 0.0;
    for (int j = 0; j < AI_CPU_M; ++j) {
        for (int i = 0; i < AI_CPU_N; ++i) {
            float got = ggml_get_f32_nd(out, i, j, 0, 0);
            double want = ai_cpu_ref_out[j * AI_CPU_N + i];
            double err = (double)got - want;
            if (err < 0) err = -err;
            if (err > maxerr) maxerr = err;
            /* 7 个 f32 算子的级联，给 2e-5 绝对 + 1e-5 相对容差 */
            if (err <= 2e-5 + 1e-5 * (want < 0 ? -want : want)) ++matched;
        }
    }
    CHECK(matched == AI_CPU_N * AI_CPU_M, "all 24 outputs vs independent Python double ref");
    REPORT("cpu graph values vs independent Python ref: %s (%d/%d, max_err=%.7f)\n",
           matched == AI_CPU_N * AI_CPU_M ? "PASS" : "FAIL",
           matched, AI_CPU_N * AI_CPU_M, maxerr);
    REPORT("ggml upstream cpu graph: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    REPORT("AI OS ggml-cpu graph: upstream ggml.c + ggml-cpu.c + ops.cpp %s (%d nodes, %d values)\n",
           fails ? "FAIL" : "PASS", ggml_graph_n_nodes(gf), AI_CPU_N * AI_CPU_M);

    free(plan.work_data);
    ggml_free(ctx);
#undef CHECK
    return fails ? -2 : 0;
}

/* ==========================================================================
 * P24：上游 ggml-cpu 的**真 threadpool** 执行同一张计算图
 *
 * P22 起 sysroot 的 pthread_create / mutex / cond / join 都是真语义（内核
 * futex 等待队列），因此这里不再走 n_threads=1 的同步分支，而是显式
 * ggml_threadpool_new(3) -> ggml_graph_plan(gf, 3, tp) -> ggml_graph_compute
 * -> ggml_threadpool_free，完整跑上游的 kickoff / barrier / cond 唤醒 /
 * join 收尾。poll=0 关闭混合轮询，单核抢占调度下直接睡在 cond 上。
 * 24 个输出仍与同一份独立 Python double 参考逐值比对。
 * ========================================================================== */
#define AI_MT_THREADS 3
int ai_ggml_cpu_threadpool_run(char *report, size_t cap)
{
    int checks = 0, fails = 0;
    char *p = report; size_t left = cap;
    char **rp = &p; size_t *cp = &left;
    if (report && cap) report[0] = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; REPORT("cpu mt FAIL: %s\n", msg); } } while (0)

    struct ggml_init_params ip = { 1024 * 1024, NULL, false };
    struct ggml_context *ctx = ggml_init(ip);
    if (!ctx) { REPORT("cpu mt: ggml_init failed\n"); return -1; }

    struct ggml_tensor *x = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, AI_CPU_N, AI_CPU_M);
    struct ggml_tensor *w = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, AI_CPU_N, AI_CPU_N);
    struct ggml_tensor *bias = ggml_new_tensor_1d(ctx, GGML_TYPE_F32, AI_CPU_N);
    CHECK(x && w && bias, "tensor allocation");
    for (int j = 0; j < AI_CPU_M; ++j)
        for (int i = 0; i < AI_CPU_N; ++i)
            ggml_set_f32_nd(x, i, j, 0, 0, (float)ai_cpu_ref_x[j * AI_CPU_N + i]);
    for (int r = 0; r < AI_CPU_N; ++r)
        for (int k = 0; k < AI_CPU_N; ++k)
            ggml_set_f32_nd(w, k, r, 0, 0, (float)ai_cpu_ref_w[r * AI_CPU_N + k]);
    for (int i = 0; i < AI_CPU_N; ++i)
        ggml_set_f32_1d(bias, i, (float)ai_cpu_ref_bias[i]);

    struct ggml_tensor *a = ggml_mul_mat(ctx, w, x);
    struct ggml_tensor *b = ggml_add(ctx, a, bias);
    struct ggml_tensor *c = ggml_silu(ctx, b);
    struct ggml_tensor *d = ggml_soft_max(ctx, c);
    struct ggml_tensor *e = ggml_scale(ctx, d, (float)AI_CPU_SCALE);
    struct ggml_tensor *f = ggml_rms_norm(ctx, e, (float)AI_CPU_EPS);
    struct ggml_tensor *out = ggml_add(ctx, f, c);

    struct ggml_cgraph *gf = ggml_new_graph(ctx);
    ggml_build_forward_expand(gf, out);
    CHECK(ggml_graph_n_nodes(gf) == AI_CPU_NODES, "cgraph node count");

    struct ggml_threadpool_params tpp;
    ggml_threadpool_params_init(&tpp, AI_MT_THREADS);
    tpp.poll = 0;
    struct ggml_threadpool *tp = ggml_threadpool_new(&tpp);
    CHECK(tp != NULL, "ggml_threadpool_new created a real pool");
    if (!tp) { ggml_free(ctx); return -2; }

    struct ggml_cplan plan = ggml_graph_plan(gf, AI_MT_THREADS, tp);
    CHECK(plan.n_threads == AI_MT_THREADS, "cplan uses the 3-thread pool");
    CHECK(plan.threadpool == tp, "cplan carries the explicit threadpool");
    if (plan.work_size) {
        plan.work_data = (uint8_t *)malloc(plan.work_size);
        CHECK(plan.work_data != NULL, "cplan work buffer");
        if (plan.work_data) memset(plan.work_data, 0, plan.work_size);
    }
    enum ggml_status st = ggml_graph_compute(gf, &plan);
    CHECK(st == GGML_STATUS_SUCCESS, "ggml_graph_compute with threadpool status");
    REPORT("cpu mt: compute status=%d n_threads=%d work_size=%zu\n",
           (int)st, plan.n_threads, plan.work_size);

    int matched = 0;
    double maxerr = 0.0;
    for (int j = 0; j < AI_CPU_M; ++j) {
        for (int i = 0; i < AI_CPU_N; ++i) {
            float got = ggml_get_f32_nd(out, i, j, 0, 0);
            double want = ai_cpu_ref_out[j * AI_CPU_N + i];
            double err = (double)got - want;
            if (err < 0) err = -err;
            if (err > maxerr) maxerr = err;
            if (err <= 2e-5 + 1e-5 * (want < 0 ? -want : want)) ++matched;
        }
    }
    CHECK(matched == AI_CPU_N * AI_CPU_M, "all 24 outputs vs independent Python double ref");
    REPORT("cpu mt values vs independent Python ref: %s (%d/%d, max_err=%.7f)\n",
           matched == AI_CPU_N * AI_CPU_M ? "PASS" : "FAIL",
           matched, AI_CPU_N * AI_CPU_M, maxerr);

    ggml_threadpool_free(tp);
    free(plan.work_data);
    ggml_free(ctx);
    REPORT("ggml upstream threadpool: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    REPORT("AI OS ggml-cpu threadpool: %s (%d threads, %d nodes, %d values)\n",
           fails ? "FAIL" : "PASS", AI_MT_THREADS,
           ggml_graph_n_nodes(gf), AI_CPU_N * AI_CPU_M);
#undef CHECK
    return fails ? -2 : 0;
}
