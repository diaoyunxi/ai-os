/* P13：用未修改的上游 ggml 量化器/反量化器生成 Q4_0 权重 blob。
   输入  q13_w.f32  : 21 张量按 q13_layout 顺序拼接的 F32 权重
   输出  q13_q4.bin : 15 个 Q4_0 张量的量化块按清单顺序拼接
         q13_deq.f32: 21 张量「实际生效权重」(F32 原样 / Q4_0 反量化)
   Python 用 q13_deq.f32 做独立 double 参考，用 q13_q4.bin 组装 GGUF。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "ggml.h"
#include "ggml-quants.h"
#include "q13_layout.h"

static float *load_f32(const char *path, size_t *count)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "open %s failed\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz % 4) { fprintf(stderr, "bad f32 size\n"); exit(1); }
    float *p = (float *)malloc((size_t)sz);
    if (fread(p, 1, (size_t)sz, f) != (size_t)sz) { fprintf(stderr, "short read\n"); exit(1); }
    fclose(f);
    *count = (size_t)sz / 4;
    return p;
}

int main(int argc, char **argv)
{
    const char *wpath = argc > 1 ? argv[1] : "build/q13_w.f32";
    const char *qpath = argc > 2 ? argv[2] : "build/q13_q4.bin";
    const char *dpath = argc > 3 ? argv[3] : "build/q13_deq.f32";
    size_t total = 0;
    for (int i = 0; i < Q13_NTENSOR; ++i)
        total += (size_t)q13_layout[i].rows * (size_t)q13_layout[i].n;
    size_t nf = 0;
    float *w = load_f32(wpath, &nf);
    if (nf != total) { fprintf(stderr, "weight count %zu != %zu\n", nf, total); return 1; }

    FILE *qf = fopen(qpath, "wb");
    FILE *df = fopen(dpath, "wb");
    if (!qf || !df) { fprintf(stderr, "open output failed\n"); return 1; }
    const float *cur = w;
    for (int i = 0; i < Q13_NTENSOR; ++i) {
        const struct q13_item *it = &q13_layout[i];
        int n = it->n;
        size_t elems = (size_t)it->rows * (size_t)n;
        if (it->type == 0) {
            fwrite(cur, 4, elems, df);
        } else if (it->type == GGML_TYPE_Q4_0) {
            size_t row = ggml_row_size(GGML_TYPE_Q4_0, n);
            if (!row || n % QK4_0) { fprintf(stderr, "bad q4_0 row\n"); return 1; }
            uint8_t *blk = (uint8_t *)calloc((size_t)it->rows, row);
            float *deq = (float *)malloc(elems * 4);
            if (!blk || !deq) { fprintf(stderr, "alloc failed\n"); return 1; }
            for (int r = 0; r < it->rows; ++r) {
                const float *src = cur + (size_t)r * n;
                quantize_row_q4_0_ref(src, (block_q4_0 *)(blk + (size_t)r * row), n);
                dequantize_row_q4_0((block_q4_0 *)(blk + (size_t)r * row),
                                    deq + (size_t)r * n, n);
            }
            fwrite(blk, 1, (size_t)it->rows * row, qf);
            fwrite(deq, 4, elems, df);
            free(blk); free(deq);
        }
        cur += elems;
    }
    fclose(qf); fclose(df);
    printf("q13 blobs: %s + %s from %zu floats\n", qpath, dpath, total);
    return 0;
}
