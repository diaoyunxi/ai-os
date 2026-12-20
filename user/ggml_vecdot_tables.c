/* ==========================================================================
 * ggml-cpu 上游后端所需的两张预计算查找表
 *
 * simd-mappings.h 把它们声明为 extern，注释说明"defined in ggml-cpu.c,
 * initialized in ggml_cpu_init()"。ggml-cpu.c 依赖线程/后端/完整 hosted
 * 运行时，当前 AI OS 不能链接；这里按上游 ggml_cpu_init() 的等价逻辑，
 * 用上游自己的 ggml-impl.h 内联转换函数填表，未改动任何 vendored 源码。
 *   - ggml_table_f32_f16[1<<16]      : fp16 位模式 -> float（256 KiB .bss）
 *   - ggml_table_f32_f8_e4m3[1<<8]  : fp8 e4m3 位模式 -> float
 * ========================================================================== */
#include <stdint.h>
#include "ggml-impl.h"

#ifdef AI_GGML_BASE_PRESENT
/* P15：链接上游 ggml-cpu.c 本体时，两张表由它自己定义并在
   ggml_cpu_init() 里填充（simd-mappings.h 的注释即如此规定）。
   这里不能再定义一份，改为转发到上游初始化入口。 */
extern void ggml_cpu_init(void);
void ai_ggml_vecdot_tables_init(void) { ggml_cpu_init(); }
#else
float ggml_table_f32_f16[1 << 16];
float ggml_table_f32_f8_e4m3[1 << 8];

void ai_ggml_vecdot_tables_init(void)
{
    for (uint32_t i = 0; i < (1u << 16); ++i)
        ggml_table_f32_f16[i] = ggml_compute_fp16_to_fp32((ggml_fp16_t)(uint16_t)i);
    for (uint32_t i = 0; i < (1u << 8); ++i)
        ggml_table_f32_f8_e4m3[i] = ggml_f8_e4m3_to_fp32((uint8_t)i);
}
#endif
