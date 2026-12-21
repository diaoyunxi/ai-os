/* ==========================================================================
 * P17：上游 gguf.cpp 加载器 -> 上游 ggml-cpu 计算图 端到端
 *
 * 这是 llama.cpp 上层「模型加载 -> 计算图 -> 执行」的最小等价链路，全部
 * 由同 commit 的未修改上游源码完成，不自研任何算子/加载器：
 *
 *   gguf_init_from_file(..., {.ctx=&model_ctx})  上游 gguf.cpp 创建
 *       ggml_context + 读入整个张量 blob + 为每个 GGUF tensor info
 *       建 ggml_tensor 并指向 blob 偏移（含 ABI 的 no_alloc 处理）
 *   -> ggml_get_tensor() 取回上游张量指针
 *   -> 另开 graph ctx，用上游 ggml.c 建 7 节点 cgraph
 *   -> ggml_graph_plan / ggml_graph_compute（上游 ggml-cpu.c + ops.cpp）
 *
 * 24 个期望输出由 tools/make_upstream_graph.py 独立按 GGUF 规范重新解析
 * 文件并用纯 double 重实现算子生成，不调用任何 C / ggml 代码。
 * 宿主回归与 AI OS ring3 实机共用本文件。
 * ========================================================================== */
#include "gguf.h"
#include "ggml.h"
#include "ggml-cpu.h"
#include "upstream_graph_ref.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static char *g_rp; static size_t g_cp;
#define REPORT(...) do { \
    char l_[512]; int n_ = snprintf(l_, sizeof(l_), __VA_ARGS__); \
    if (n_ > 0 && (size_t)n_ < g_cp) { memcpy(g_rp, l_, (size_t)n_); g_rp += n_; g_cp -= (size_t)n_; } \
} while (0)
static int g_checks, g_fails;
#define CHECK(c, msg) do { ++g_checks; if (!(c)) { ++g_fails; \
    REPORT("upstream graph FAIL: %s\n", msg); } } while (0)

#define UG_META_CASE(i) do { \
    int64_t t_ = gguf_find_tensor(g, AI_UG_T##i##_NAME); \
    CHECK(t_ >= 0, "find_tensor " #i); \
    if (t_ < 0) break; \
    CHECK(!strcmp(gguf_get_tensor_name(g,t_), AI_UG_T##i##_NAME), "tensor name " #i); \
    CHECK(gguf_get_tensor_type(g,t_) == AI_UG_T##i##_TYPE, "tensor type " #i); \
    CHECK((unsigned long long)gguf_get_tensor_size(g,t_) == AI_UG_T##i##_NBYTES, "tensor size " #i); \
    CHECK((unsigned long long)gguf_get_tensor_offset(g,t_) == AI_UG_T##i##_OFFSET, "tensor offset " #i); \
    const int64_t *ne_ = gguf_get_tensor_ne(g,t_); \
    CHECK((unsigned long long)ne_[0] == AI_UG_T##i##_NE0, "tensor ne0 " #i); \
    CHECK((unsigned long long)ne_[1] == AI_UG_T##i##_NE1, "tensor ne1 " #i); \
} while (0)

int ai_upstream_graph_run(const char *path, char *report, size_t cap)
{
    g_rp = report; g_cp = cap; g_checks = g_fails = 0;
    if (report && cap) report[0] = 0;

    /* ---- 1. 上游加载器：no_alloc=false + ctx 让 gguf.cpp 自己建张量并读 blob ---- */
    struct ggml_context *model = (struct ggml_context *)0;
    struct gguf_init_params p = { /* no_alloc */ false, /* ctx */ &model };
    struct gguf_context *g = gguf_init_from_file(path, p);
    CHECK(g != 0, "gguf_init_from_file with ctx");
    CHECK(model != 0, "loader created ggml_context");
    if (!g || !model) { REPORT("upstream graph: loader failed\n"); return -1; }

    CHECK(gguf_get_version(g) == AI_UG_VERSION, "version");
    CHECK(gguf_get_n_kv(g) == AI_UG_N_KV, "n_kv");
    CHECK(gguf_get_n_tensors(g) == AI_UG_N_TENSORS, "n_tensors");
    CHECK((unsigned long long)gguf_get_data_offset(g) == AI_UG_DATA_OFF, "data_offset");
    CHECK(gguf_get_alignment(g) == AI_UG_ALIGNMENT, "alignment");
    int64_t arch = gguf_find_key(g, "general.architecture");
    CHECK(arch >= 0 && !strcmp(gguf_get_val_str(g, arch), AI_UG_ARCH), "architecture KV");
    int64_t dim = gguf_find_key(g, "ai.dim");
    CHECK(dim >= 0 && gguf_get_val_u32(g, dim) == AI_UG_N, "ai.dim KV");
    int64_t nb = gguf_find_key(g, "ai.n_batch");
    CHECK(nb >= 0 && gguf_get_val_u32(g, nb) == AI_UG_M, "ai.n_batch KV");
    int64_t sc = gguf_find_key(g, "ai.scale");
    CHECK(sc >= 0 && fabs(gguf_get_val_f32(g, sc) - AI_UG_SCALE) < 1e-6, "ai.scale KV");
    int64_t ep = gguf_find_key(g, "ai.eps");
    CHECK(ep >= 0 && fabs(gguf_get_val_f32(g, ep) - AI_UG_EPS) < 1e-9, "ai.eps KV");
    UG_META_CASE(0); UG_META_CASE(1); UG_META_CASE(2);

    /* ---- 2. 取回上游加载器建好的 ggml_tensor（数据已指向 blob） ---- */
    struct ggml_tensor *x = ggml_get_tensor(model, AI_UG_T0_NAME);
    struct ggml_tensor *w = ggml_get_tensor(model, AI_UG_T1_NAME);
    struct ggml_tensor *bias = ggml_get_tensor(model, AI_UG_T2_NAME);
    CHECK(x && w && bias, "ggml_get_tensor on loader ctx");
    if (!x || !w || !bias) return -2;
    CHECK(x->type == GGML_TYPE_F32 && w->type == GGML_TYPE_F32 &&
          bias->type == GGML_TYPE_F32, "loader tensor types");
    CHECK(x->ne[0] == AI_UG_N && x->ne[1] == AI_UG_M, "x shape");
    CHECK(w->ne[0] == AI_UG_N && w->ne[1] == AI_UG_N, "w shape");
    CHECK(bias->ne[0] == AI_UG_N, "bias shape");
    CHECK(x->data && w->data && bias->data, "loader tensor data pointer");
    /* blob 内容：直接核对上游加载器读出的实际权重字节 */
    float x0 = ((float *)x->data)[0];
    float w0 = ((float *)w->data)[0];
    CHECK(isfinite(x0) && isfinite(w0), "blob bytes are finite f32");
    REPORT("upstream graph: loader built %d tensors, blob x[0]=%.5f w[0]=%.5f\n",
           (int)gguf_get_n_tensors(g), x0, w0);

    /* ---- 3. 另开 ctx 建图（模型 ctx 已被上游设为 no_alloc） ---- */
    struct ggml_init_params ip = { 256 * 1024, NULL, false };
    struct ggml_context *gc = ggml_init(ip);
    CHECK(gc != 0, "graph ggml_init");
    if (!gc) return -3;
    struct ggml_tensor *a = ggml_mul_mat(gc, w, x);
    struct ggml_tensor *b = ggml_add(gc, a, bias);
    struct ggml_tensor *c = ggml_silu(gc, b);
    struct ggml_tensor *dd = ggml_soft_max(gc, c);
    struct ggml_tensor *e = ggml_scale(gc, dd, (float)AI_UG_SCALE);
    struct ggml_tensor *ff = ggml_rms_norm(gc, e, (float)AI_UG_EPS);
    struct ggml_tensor *out = ggml_add(gc, ff, c);
    struct ggml_cgraph *gf = ggml_new_graph(gc);
    ggml_build_forward_expand(gf, out);
    CHECK(ggml_graph_n_nodes(gf) == AI_UG_NODES, "cgraph node count");

    /* ---- 4. 上游 ggml-cpu 后端执行 ---- */
    struct ggml_cplan plan = ggml_graph_plan(gf, 1, NULL);
    if (plan.work_size) {
        plan.work_data = (uint8_t *)malloc(plan.work_size);
        CHECK(plan.work_data != 0, "cplan work buffer");
        if (plan.work_data) memset(plan.work_data, 0, plan.work_size);
    }
    enum ggml_status st = ggml_graph_compute(gf, &plan);
    CHECK(st == GGML_STATUS_SUCCESS, "ggml_graph_compute status");

    int matched = 0; double maxerr = 0.0;
    if (st == GGML_STATUS_SUCCESS) {
        for (int j = 0; j < AI_UG_M; ++j)
            for (int i = 0; i < AI_UG_N; ++i) {
                float got = ggml_get_f32_nd(out, i, j, 0, 0);
                double want = ai_ug_ref_out[j * AI_UG_N + i];
                double err = (double)got - want;
                if (err < 0) err = -err;
                if (err > maxerr) maxerr = err;
                if (err <= 2e-5 + 1e-5 * (want < 0 ? -want : want)) ++matched;
            }
    }
    CHECK(matched == AI_UG_N * AI_UG_M, "all 24 outputs vs independent Python double ref");
    REPORT("upstream graph values vs independent Python ref: %s (%d/%d, max_err=%.7f)\n",
           matched == AI_UG_N * AI_UG_M ? "PASS" : "FAIL",
           matched, AI_UG_N * AI_UG_M, maxerr);
    REPORT("upstream model graph: %s (%d checks, %d failures)\n",
           g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    REPORT("AI OS upstream model: gguf.cpp loader + ggml.c graph + ggml-cpu backend %s (7 nodes, 24 values)\n",
           g_fails ? "FAIL" : "PASS");

    free(plan.work_data);
    ggml_free(gc);
    gguf_free(g);
    ggml_free(model);
    return g_fails ? -4 : 0;
}
