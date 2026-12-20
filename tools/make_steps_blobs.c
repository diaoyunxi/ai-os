/* ==========================================================================
 * P7：把 tools/make_steps_gguf.py 构造的理想权重，用上游（未修改的）
 * ggml-quants.c 的参考量化器 quantize_row_q6_K_ref 量化成 Q6_K 块。
 *
 * 用法：make_steps_blobs <in.f32> <out.bin> <nrows> <dim>
 * GGUF 容器与独立参考序列由 make_steps_gguf.py --emit-gguf 生成。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "ggml.h"
#include "ggml-quants.h"

extern void quantize_row_q6_K_ref(const float * GGML_RESTRICT x,
                                  block_q6_K * GGML_RESTRICT y, int64_t k);

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s in.f32 out.bin nrows dim\n", argv[0]);
        return 2;
    }
    const char *inp = argv[1], *out = argv[2];
    int nrows = atoi(argv[3]), dim = atoi(argv[4]);
    if (nrows <= 0 || dim <= 0 || dim % QK_K != 0) return 2;

    size_t row = ggml_row_size(GGML_TYPE_Q6_K, dim);
    size_t total = (size_t)nrows * (size_t)dim;
    float *x = (float *)malloc(total * sizeof(float));
    uint8_t *blk = (uint8_t *)calloc(row, 1);
    FILE *fi = fopen(inp, "rb"), *fo = fopen(out, "wb");
    if (!x || !blk || !fi || !fo) return 3;
    if (fread(x, sizeof(float), total, fi) != total) return 4;

    for (int r = 0; r < nrows; ++r) {
        memset(blk, 0, row);
        quantize_row_q6_K_ref(x + (size_t)r * dim, (block_q6_K *)blk, dim);
        if (fwrite(blk, 1, row, fo) != row) return 5;
    }
    fclose(fi); fclose(fo);
    free(x); free(blk);
    printf("steps Q6_K blobs: %d rows x %d dim, row_size=%zu\n", nrows, dim, row);
    return 0;
}
