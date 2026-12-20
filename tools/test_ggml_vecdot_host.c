/* ggml-cpu 上游 vec_dot 算子的宿主数值回归入口。
   期望值不是本实现生成：由 ggml-quants.c 的 dequantize_row_* 反量化后
   double 独立累加，详见 user/ggml_vecdot_test.c。 */
#include <stdio.h>
#include <stdlib.h>
extern void ai_ggml_vecdot_tables_init(void);
extern float ggml_table_f32_f16[];
int ggml_vecdot_selftest(int verbose);
int main(void)
{
    ai_ggml_vecdot_tables_init();
    /* 先验证查找表本身（fp16 0x3c00 = 1.0f） */
    if (ggml_table_f32_f16[0x3c00] != 1.0f) {
        printf("FAIL: fp16 LUT entry 0x3c00 = %f\n", ggml_table_f32_f16[0x3c00]);
        return 2;
    }
    printf("fp16 LUT: 0x3c00 -> 1.0f (65536 entries)\n");
    return ggml_vecdot_selftest(1);
}
