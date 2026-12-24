/* ==========================================================================
 * P25：上游 ggml-cpu 可选 CPU_REPACK 后端实机探针
 *
 * 未修改的上游 third_party/ggml/src/ggml-cpu/repack.cpp（5277 行）此前
 * vendored 但未编进目标 ABI。本探针在 ring3 里调用它真正的公开入口
 * ggml_backend_cpu_repack_buffer_type()，验证 buffer type 注册、名字、
 * 对齐、alloc_buffer 与 init_tensor；并通过 tensor->extra 如实报告基线
 * x86-64（qemu64，无 AVX2/AVX512/NEON/SVE）上是否有可用的 repack 变体。
 * ========================================================================== */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "ggml.h"
#include "ggml-backend.h"

/* repack.cpp 是 C++ 编译单元，入口按 C++ 名字解析 */
extern ggml_backend_buffer_type_t ggml_backend_cpu_repack_buffer_type(void);

extern "C" int ai_cpu_repack_probe_run(void)
{
    int checks = 0, fails = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; printf("repack FAIL: %s\n", msg); } } while (0)

    ggml_backend_buffer_type_t buft = ggml_backend_cpu_repack_buffer_type();
    CHECK(buft != NULL, "ggml_backend_cpu_repack_buffer_type returns a buft");
    if (!buft) return -1;

    const char *name = ggml_backend_buft_name(buft);
    CHECK(name && strcmp(name, "CPU_REPACK") == 0,
          "upstream repack buffer type is named CPU_REPACK");
    size_t align = ggml_backend_buft_get_alignment(buft);
    CHECK(align > 0 && (align & (align - 1)) == 0,
          "repack buft alignment is a power of two");
    printf("repack: name=%s align=%lu\n", name ? name : "(null)",
           (unsigned long)align);

    ggml_backend_buffer_t buf = ggml_backend_buft_alloc_buffer(buft, 4096);
    CHECK(buf != NULL, "repack buft allocates a real backend buffer");
    if (buf) {
        CHECK(ggml_backend_buffer_get_size(buf) == 4096,
              "allocated buffer reports its size");
        struct ggml_init_params ip = { 1024 * 1024, NULL, false };
        struct ggml_context *ctx = ggml_init(ip);
        if (ctx) {
            struct ggml_tensor *t = ggml_new_tensor_2d(ctx, GGML_TYPE_Q4_0, 32, 8);
            CHECK(t != NULL, "Q4_0 tensor for repack init");
            if (t) {
                enum ggml_status st = ggml_backend_buffer_init_tensor(buf, t);
                CHECK(st == GGML_STATUS_SUCCESS,
                      "upstream init_tensor callback succeeded");
                /* 上游 ggml_repack_get_optimal_repack_type 在基线 CPU 上
                   找不到任何 SIMD repack traits，extra 应为 null：如实报告，
                   不伪造「repack 已执行」。 */
                printf("repack: init_tensor status=%d traits=%s\n",
                       (int)st, t->extra ? "available" : "none (baseline CPU)");
                CHECK(t->extra == NULL,
                      "baseline x86-64 has no SIMD repack traits (honest fallback)");
            }
            ggml_free(ctx);
        }
        ggml_backend_buffer_free(buf);
    }
    printf("ggml upstream cpu repack: %s (%d checks, %d failures)\n",
           fails ? "FAIL" : "PASS", checks, fails);
    printf("AI OS CPU_REPACK backend: %s (upstream repack.cpp, baseline no-variant fallback)\n",
           fails ? "FAIL" : "PASS");
#undef CHECK
    return fails ? -2 : 0;
}
