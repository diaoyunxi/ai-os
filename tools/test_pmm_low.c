/* 回归：编译真实 kernel/pmm.c，验证低位物理页被保留，
   避免 pmm_alloc 返回 (void*)0 被 vm_init 误判为页表分配失败。 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "pmm.h"

void console_puts(const char *s) { (void)s; }
void console_putc(char c) { (void)c; }
void console_put_hex(uint64_t v) { (void)v; }
void console_put_u64(uint64_t v) { (void)v; }
void console_serial_write(const char *s, uint64_t n) { (void)s; (void)n; }

#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); return 1; } \
                         ++passed; } while (0)

int main(void)
{
    int passed = 0;
    /* 模拟 OVMF：低 1MiB 有一段 conventional，之后是内核镜像，再之后是大片 RAM */
    struct ai_mem_desc desc[5];
    memset(desc, 0, sizeof(desc));
    desc[0].type = 7; desc[0].phys_start = 0;          desc[0].pages = 135;
    desc[1].type = 4; desc[1].phys_start = 0x87000;    desc[1].pages = 1;
    desc[2].type = 7; desc[2].phys_start = 0x88000;    desc[2].pages = 24;
    desc[3].type = 2; desc[3].phys_start = 0x100000;   desc[3].pages = 383;  /* 内核 */
    desc[4].type = 7; desc[4].phys_start = 0x27f000;   desc[4].pages = 1409;

    struct ai_boot_info bi;
    memset(&bi, 0, sizeof(bi));
    bi.mmap = (uint64_t)(uintptr_t)desc;
    bi.mmap_size = sizeof(desc);
    bi.mmap_desc_size = sizeof(struct ai_mem_desc);
    bi.kernel_phys_start = 0x100000;
    bi.kernel_phys_end = 0x27f000;

    pmm_init(&bi);

    CHECK(pmm_first_hint() >= 256, "first_hint 必须跳过低 1MiB");
    CHECK(pmm_free_count() > 1000, "应有充足空闲页");
    for (uint64_t p = 0; p < 256; ++p)
        CHECK(!pmm_is_free(p), "低 1MiB 内物理页不可被分配");
    CHECK(pmm_is_free(256 + 383), "内核镜像之后的 RAM 应可用");
    CHECK(!pmm_is_free(256), "内核镜像所在页不可被分配");

    /* pmm_init 重复调用不得清掉已建位图 */
    uint64_t before = pmm_free_count();
    pmm_init(&bi);
    CHECK(pmm_free_count() == before, "重复 pmm_init 不得改变空闲页数");

    printf("PMM low-reserved regression: %d checks PASS\n", passed);
    return 0;
}
