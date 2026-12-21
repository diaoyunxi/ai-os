/* ==========================================================================
 * P16：未修改的上游 gguf.cpp 加载器在 AI OS 解析真实 GGUF
 *
 * gguf_init_from_buffer() 与 gguf_init_from_file() 两条路径都跑；后者会
 * 经 fseeko/ftello/ggml_fopen 走 sysroot 的 FILE 实现。所有期望值由
 * tools/make_gguf_upstream_ref.py 的独立 Python GGUF 规范解析生成，
 * 不调用任何 C / ggml 代码。宿主回归与 ring3 实机共用本文件。
 * ========================================================================== */
#include "gguf.h"
#include "ggml.h"
#include "gguf_upstream_ref.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int g_checks, g_fails;
#define REPORT(...) do { \
    char l_[512]; int n_ = snprintf(l_, sizeof(l_), __VA_ARGS__); \
    if (g_report && g_cap > 1) { size_t u_ = strlen(g_report); \
        if (u_ + (size_t)(n_ > 0 ? n_ : 0) + 1 < g_cap) strcat(g_report, l_); } \
} while (0)
static char *g_report; static size_t g_cap;
#define CHECK(c, msg) do { ++g_checks; if (!(c)) { ++g_fails; REPORT("gguf upstream FAIL: %s\n", msg); } } while (0)

static int near(double a, double b)
{ double e = a - b; if (e < 0) e = -e; return e <= 1e-9 * (1.0 + (b < 0 ? -b : b)); }

#define GU_KV_CASE(i) do { \
    const char *k_ = ai_gu_ref_keys[i]; \
    int64_t id_ = gguf_find_key(g, k_); \
    CHECK(id_ >= 0, "find_key " #i); \
    if (id_ < 0) break; \
    CHECK(gguf_get_kv_type(g, id_) == ai_gu_ref_key_gtypes[i], "kv type " #i); \
    CHECK(!strcmp(gguf_get_key(g, id_), k_), "key name " #i); \
    switch (ai_gu_ref_key_gtypes[i]) { \
      case 0:  CHECK(gguf_get_val_u8(g,id_)  == (uint8_t)ai_gu_ref_kv_num_##i, "val u8 " #i); break; \
      case 1:  CHECK(gguf_get_val_i8(g,id_)  == (int8_t)ai_gu_ref_kv_num_##i, "val i8 " #i); break; \
      case 2:  CHECK(gguf_get_val_u16(g,id_) == (uint16_t)ai_gu_ref_kv_num_##i, "val u16 " #i); break; \
      case 3:  CHECK(gguf_get_val_i16(g,id_) == (int16_t)ai_gu_ref_kv_num_##i, "val i16 " #i); break; \
      case 4:  CHECK(gguf_get_val_u32(g,id_) == (uint32_t)ai_gu_ref_kv_num_##i, "val u32 " #i); break; \
      case 5:  CHECK(gguf_get_val_i32(g,id_) == (int32_t)ai_gu_ref_kv_num_##i, "val i32 " #i); break; \
      case 6:  CHECK(near(gguf_get_val_f32(g,id_), ai_gu_ref_kv_num_##i), "val f32 " #i); break; \
      case 7:  CHECK(gguf_get_val_bool(g,id_) == (ai_gu_ref_kv_num_##i != 0), "val bool " #i); break; \
      case 8:  CHECK(!strcmp(gguf_get_val_str(g,id_), ai_gu_ref_kv_str_##i), "val str " #i); break; \
      case 9:  CHECK(gguf_get_arr_n(g,id_) == (size_t)ai_gu_ref_kv_arrn_##i, "arr n " #i); \
               CHECK(gguf_get_arr_type(g,id_) == ai_gu_ref_kv_arrt_##i, "arr type " #i); break; \
      case 10: CHECK(gguf_get_val_u64(g,id_) == (uint64_t)ai_gu_ref_kv_num_##i, "val u64 " #i); break; \
      case 11: CHECK(gguf_get_val_i64(g,id_) == (int64_t)ai_gu_ref_kv_num_##i, "val i64 " #i); break; \
      case 12: CHECK(near(gguf_get_val_f64(g,id_), ai_gu_ref_kv_num_##i), "val f64 " #i); break; \
    } \
} while (0)

#define GU_TENSOR_CASE(i) do { \
    const char *n_ = ai_gu_ref_tensors[i]; \
    int64_t t_ = gguf_find_tensor(g, n_); \
    CHECK(t_ >= 0, "find_tensor " #i); \
    if (t_ < 0) break; \
    CHECK(!strcmp(gguf_get_tensor_name(g,t_), n_), "tensor name " #i); \
    CHECK(gguf_get_tensor_type(g,t_) == ai_gu_ref_ttype_##i, "tensor type " #i); \
    CHECK(gguf_get_tensor_size(g,t_) == ai_gu_ref_tsize_##i, "tensor size " #i); \
    CHECK(gguf_get_tensor_offset(g,t_) == ai_gu_ref_toff_##i, "tensor offset " #i); \
    const int64_t *ne_ = gguf_get_tensor_ne(g,t_); \
    for (int d_ = 0; d_ < 4; ++d_) \
        CHECK((unsigned long long)ne_[d_] == ai_gu_ref_tne_##i[d_], "tensor ne " #i); \
} while (0)

#define GU_KV_LIST(X) X(0); X(1); X(2); X(3); X(4); X(5); X(6); X(7); X(8); X(9); X(10); X(11);
#define GU_TENSOR_LIST(X) X(0); X(1); X(2); X(3); X(4); X(5); X(6); X(7);

static void verify_meta(struct gguf_context *g, const char *tag)
{
    CHECK(gguf_get_version(g) == AI_GU_REF_VERSION, "version");
    CHECK(gguf_get_n_kv(g) == AI_GU_REF_N_KV, "n_kv");
    CHECK(gguf_get_n_tensors(g) == AI_GU_REF_N_TENSORS, "n_tensors");
    CHECK(gguf_get_data_offset(g) == AI_GU_REF_DATA_OFF, "data_offset");
    CHECK(gguf_get_alignment(g) == 32, "alignment");
    GU_KV_LIST(GU_KV_CASE)
    GU_TENSOR_LIST(GU_TENSOR_CASE)
    REPORT("gguf upstream %s: ver=%u kv=%lld tensors=%lld data_off=%zu checks=%d\n",
           tag, gguf_get_version(g), (long long)gguf_get_n_kv(g),
           (long long)gguf_get_n_tensors(g), gguf_get_data_offset(g), g_checks);
}

int ai_gguf_upstream_run(const char *path, char *report, size_t cap)
{
    g_report = report; g_cap = cap; g_checks = g_fails = 0;
    if (report && cap) report[0] = 0;

    printf("gguf upstream: opening %s\n", path);
    FILE *f = fopen(path, "rb");
    if (!f) { REPORT("gguf upstream: open failed %s\n", path); return -1; }
    if (fseek(f, 0, SEEK_END)) { REPORT("gguf upstream: fseek failed\n"); fclose(f); return -2; }
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { REPORT("gguf upstream: bad size %ld\n", sz); fclose(f); return -3; }
    void *buf = malloc((size_t)sz);
    if (!buf) { REPORT("gguf upstream: malloc failed\n"); fclose(f); return -4; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { REPORT("gguf upstream: short read %zu/%ld\n", got, sz); free(buf); return -5; }
    printf("gguf upstream: read %ld bytes, init_from_buffer\n", sz);

    struct gguf_init_params p = { /* no_alloc */ true, /* ctx */ 0 };
    struct gguf_context *g = gguf_init_from_buffer(buf, (size_t)sz, p);
    CHECK(g != 0, "gguf_init_from_buffer");
    if (g) { verify_meta(g, "buffer"); gguf_free(g); }
    printf("gguf upstream: buffer done, init_from_file\n");

    /* 第二条路径：上游自己的 FILE 读取（fseeko/ftello/ggml_fopen） */
    g = gguf_init_from_file(path, p);
    CHECK(g != 0, "gguf_init_from_file");
    if (g) { verify_meta(g, "file"); gguf_free(g); }
    printf("gguf upstream: file done\n");
    free(buf);

    REPORT("gguf upstream loader: %s (%d checks, %d failures)\n",
           g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    REPORT("AI OS gguf.cpp: upstream gguf_init_from_buffer + gguf_init_from_file %s (12 KV, 8 tensors)\n",
           g_fails ? "FAIL" : "PASS");
    return g_fails ? -6 : 0;
}
