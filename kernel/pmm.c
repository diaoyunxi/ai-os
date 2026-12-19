/* AI OS 物理页分配器：从 UEFI 内存映射的 EfiConventionalMemory 建位图。
   恒等映射下返回的物理地址可直接当指针用。内核镜像/栈/UEFI 保留区自动排除。 */
#include "pmm.h"
#include "console.h"

#define MAX_PAGES (1u << 20)        /* 覆盖 4 GiB / 4 KiB */
/* 低 1 MiB 物理内存不参与分配：既是 BIOS/UEFI 常驻数据区，也避免
   pmm_alloc 首命中物理页 0 —— 该地址在 C 里等于 NULL，vm_init 的
   `if (!g_kernel_pml4)` 会把它误判成页表分配失败而卡死内核启动。 */
#define LOW_RESERVED_PAGES (0x100000u / 0x1000u)
static uint8_t bitmap[MAX_PAGES / 8];
static uint64_t total_pages, free_pages, first_hint;
static int initialized;          /* proc_init 的 vm_init 之后 net_init 会再次调用 pmm_init */

static inline int bit_get(uint64_t p) { return (bitmap[p >> 3] >> (p & 7)) & 1; }
static inline void bit_set(uint64_t p) { bitmap[p >> 3] |= (uint8_t)(1u << (p & 7)); }
static inline void bit_clr(uint64_t p) { bitmap[p >> 3] &= (uint8_t)~(1u << (p & 7)); }

void pmm_init(const struct ai_boot_info *bi)
{
    if (initialized) return;     /* 页表已分配，重跑会清掉位图导致物理页被重复分配 */
    initialized = 1;
    const struct ai_mem_desc *d = (const struct ai_mem_desc *)(uintptr_t)bi->mmap;
    uint64_t count = bi->mmap_size / bi->mmap_desc_size;
    total_pages = free_pages = first_hint = 0;

    for (uint64_t i = 0; i < count; ++i) {
        if (d->type == 7 /* EfiConventionalMemory */) {
            uint64_t start = (d->phys_start + 0xfff) & ~0xfffULL;
            uint64_t end = (d->phys_start + d->pages * 0x1000) & ~0xfffULL;
            for (uint64_t p = start / 0x1000; p < end / 0x1000; ++p) {
                if (p >= LOW_RESERVED_PAGES && p < MAX_PAGES && !bit_get(p)) {
                    bit_set(p); ++free_pages;
                }
            }
        }
        d = (const struct ai_mem_desc *)((const uint8_t *)d + bi->mmap_desc_size);
    }
    total_pages = free_pages;
    first_hint = LOW_RESERVED_PAGES;
    /* 内核自身、UEFI 引导信息/内存映射、内核栈所在页都由 UEFI 标为 LoaderData，
       这里再显式扣掉内核镜像区间，双保险。 */
    /* 区间为 [start, end)，end 向上取整后不再属于内核镜像；
       用 <= 会多清一页相邻的 conventional RAM。 */
    uint64_t klo = bi->kernel_phys_start / 0x1000;
    uint64_t khi = (bi->kernel_phys_end + 0xfff) / 0x1000;
    for (uint64_t p = klo; p < khi; ++p) {
        if (p < MAX_PAGES && bit_get(p)) { bit_clr(p); --free_pages; }
    }
    console_puts("pmm: ");
    console_put_u64(free_pages >> 8);
    console_puts(" MiB usable\n");
}

void *pmm_alloc(uint64_t pages)
{
    if (!pages || pages > free_pages) return (void *)0;
    uint64_t p = first_hint;
    for (uint64_t scanned = 0; scanned < MAX_PAGES; ++scanned, ++p) {
        if (p >= MAX_PAGES) p = 0;
        uint64_t run = 0;
        while (p + run < MAX_PAGES && bit_get(p + run) && run < pages) ++run;
        if (run == pages) {
            for (uint64_t k = 0; k < pages; ++k) bit_clr(p + k);
            free_pages -= pages;
            first_hint = p + pages;
            uint8_t *mem = (uint8_t *)(uintptr_t)(p * 0x1000);
            for (uint64_t k = 0; k < pages * 0x1000; ++k) mem[k] = 0;
            return mem;
        }
        p += run;
        scanned += run;
    }
    return (void *)0;
}

void pmm_free(void *ptr, uint64_t pages)
{
    uint64_t p = (uint64_t)(uintptr_t)ptr / 0x1000;
    for (uint64_t k = 0; k < pages && p + k < MAX_PAGES; ++k) {
        if (!bit_get(p + k)) { bit_set(p + k); ++free_pages; }
    }
    if (p >= LOW_RESERVED_PAGES && p < first_hint) first_hint = p;
}

uint64_t pmm_free_count(void) { return free_pages; }
uint64_t pmm_first_hint(void) { return first_hint; }
int pmm_is_free(uint64_t page)
{
    return page < MAX_PAGES ? bit_get(page) : 0;
}
