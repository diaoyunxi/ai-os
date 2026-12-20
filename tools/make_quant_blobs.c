/* ==========================================================================
 * 用上游（未修改的）ggml-quants.c 的参考量化器生成 Q6_K 权重块。
 * 只产出原始二进制块，GGUF 容器由 tools/make_tiny_gguf_q6k.py 组装。
 *
 * 用法：make_quant_blobs <out.bin> <nrows> <dim> <seed>
 *   out.bin: nrows * ggml_row_size(GGML_TYPE_Q6_K, dim) 字节
 * 链接：third_party/ggml/src/ggml-quants.c + user/ggml_upstream_glue.c + libm
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "ggml.h"
#include "ggml-quants.h"

/* 上游参考量化器（ggml-quants.c，非 vec_dot 路径） */
extern void quantize_row_q6_K_ref(const float * GGML_RESTRICT x,
                                  block_q6_K * GGML_RESTRICT y, int64_t k);

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "usage: %s out.bin nrows dim seed\n", argv[0]); return 2; }
    const char *out = argv[1];
    int nrows = atoi(argv[2]), dim = atoi(argv[3]);
    uint32_t seed = (uint32_t)strtoul(argv[4], 0, 10);
    if (nrows <= 0 || dim <= 0 || dim % QK_K != 0) return 2;

    size_t row = ggml_row_size(GGML_TYPE_Q6_K, dim);
    float *x = (float *)malloc((size_t)dim * sizeof(float));
    uint8_t *blk = (uint8_t *)calloc(row, 1);
    if (!x || !blk) return 3;
    FILE *f = fopen(out, "wb");
    if (!f) return 4;

    for (int r = 0; r < nrows; ++r) {
        /* 确定性、幅度有区分度的权重；第 7 行显著领先，argmax 稳定 */
        for (int j = 0; j < dim; ++j) {
            seed = seed * 1664525u + 1013904223u;
            int v = (int)((seed >> 24) % 401) - 200;
            float val = (float)v / 100.0f;
            if (r == 7) val = val * 0.35f + 1.8f;
            x[j] = val;
        }
        memset(blk, 0, row);
        quantize_row_q6_K_ref(x, (block_q6_K *)blk, dim);
        if (fwrite(blk, 1, row, f) != row) return 5;
    }
    fclose(f);
    free(x); free(blk);
    printf("Q6_K blobs: %d rows x %d dim, row_size=%zu, total=%zu\n",
           nrows, dim, row, row * (size_t)nrows);
    return 0;
}
