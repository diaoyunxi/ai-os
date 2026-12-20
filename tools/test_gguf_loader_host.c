/* P11：通用 GGUF 加载器 vs 独立 Python 解析器交叉验证。
   期望值由 tools/gguf_expect.py 从二进制字节流重新解析生成（不复用 C 代码）。
   逐文件比对 version/alignment/tensor_count/kv_count/data_off/size，
   逐张量比对 name/type/nelem/off，逐 KV 比对 key/type，并抽查 F32 张量数据可读。 */
#include <stdio.h>
#include <string.h>
#include "gguf_loader.h"
#include "gguf_expect.h"

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++failures; \
        printf("FAIL: %s\n", msg); } } while (0)

int main(void)
{
    CHECK(gguf_type_count() == 13, "loader declares all 13 GGUF value types");
    for (unsigned fi = 0; gguf_expect_paths[fi]; ++fi) {
        struct gguf *g = gguf_open(gguf_expect_paths[fi]);
        CHECK(g != 0, gguf_expect_paths[fi]);
        if (!g) continue;
        const typeof(gguf_expect_meta[0]) *e = &gguf_expect_meta[fi];
        CHECK(g->version == e->ver, "version");
        CHECK(g->alignment == e->align, "alignment");
        CHECK(g->n_tensors == e->nt, "tensor count");
        CHECK(g->n_kv == e->nkv, "kv count");
        CHECK(g->data_off == e->data_off, "data offset");
        CHECK(g->size == e->size, "file size");
        int seen = 0;
        for (unsigned i = 0; i < sizeof(gguf_expect_tensors)/sizeof(gguf_expect_tensors[0]); ++i)
            if (gguf_expect_tensors[i].fi == (int)fi) {
                const struct gguf_tensor *t = gguf_tensor(g, gguf_expect_tensors[i].name);
                CHECK(t != 0, "tensor exists");
                if (!t) continue;
                CHECK(t->type == gguf_expect_tensors[i].type, "tensor type");
                CHECK(t->nelem == gguf_expect_tensors[i].nelem, "tensor nelem");
                CHECK(t->off == gguf_expect_tensors[i].off, "tensor offset");
                ++seen;
            }
        CHECK(seen == (int)e->nt, "all tensors matched by name");
        int kseen = 0;
        for (unsigned i = 0; i < sizeof(gguf_expect_kvs)/sizeof(gguf_expect_kvs[0]); ++i)
            if (gguf_expect_kvs[i].fi == (int)fi) {
                CHECK(gguf_kv_type(g, gguf_expect_kvs[i].key) ==
                      (int)gguf_expect_kvs[i].type, "kv type");
                ++kseen;
            }
        CHECK(kseen == (int)e->nkv, "all kv matched by key");
        /* 抽查：所有 F32 张量都能拿到数据指针 */
        int f32 = 0, ok32 = 0;
        for (unsigned i = 0; i < sizeof(gguf_expect_tensors)/sizeof(gguf_expect_tensors[0]); ++i)
            if (gguf_expect_tensors[i].fi == (int)fi &&
                gguf_expect_tensors[i].type == 0) {
                ++f32;
                uint64_t n = 0;
                if (gguf_tensor_data(g, gguf_expect_tensors[i].name, &n) &&
                    n == gguf_expect_tensors[i].nelem * 4) ++ok32;
            }
        CHECK(f32 == ok32, "every F32 tensor data pointer + nbytes");
        gguf_close(g);
    }
    printf("gguf loader vs independent Python parser: %s (%d checks, %d failures)\n",
           failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
