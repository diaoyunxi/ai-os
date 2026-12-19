#ifndef AI_KERNEL_PMM_H
#define AI_KERNEL_PMM_H
#include <stdint.h>
#include <ai/boot_info.h>

/* 物理页分配器：恒等映射下物理地址 == 内核虚拟地址 */
void     pmm_init(const struct ai_boot_info *bi);
void    *pmm_alloc(uint64_t pages);
void     pmm_free(void *p, uint64_t pages);
uint64_t pmm_free_count(void);   /* 空闲页数 */
uint64_t pmm_first_hint(void);   /* 下一轮分配起始页号（回归用） */
int      pmm_is_free(uint64_t page);

#endif
