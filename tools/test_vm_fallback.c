/* 回归：编译真实 kernel/vm.c，令 CPU 不支持 1GiB 大页，
   验证 1..4GiB 直接映射被正确展开为 supervisor-only 的 2MiB 页，
   且每个用户进程共享同一组内核页表。 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "vm.h"
#include "pmm.h"

void console_puts(const char *s) { (void)s; }
void console_putc(char c) { (void)c; }
void console_put_hex(uint64_t v) { (void)v; }
void console_put_u64(uint64_t v) { (void)v; }
void console_serial_write(const char *s, uint64_t n) { (void)s; (void)n; }

void pmm_init(const struct ai_boot_info *bi) { (void)bi; }
void *pmm_alloc(uint64_t pages)
{
    if (!pages) return NULL;
    void *p = mmap(NULL, pages * 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    memset(p, 0, pages * 4096);
    return p;
}
void pmm_free(void *p, uint64_t pages) { if (p) munmap(p, pages * 4096); }

static uint64_t last_cr3;
void vm_hw_write_cr3(uint64_t cr3) { last_cr3 = cr3; }
void vm_hw_enable_nxe_wp(void) { }
int  vm_hw_has_1gb_pages(void) { return 0; }   /* 关键：走 2MiB 展开分支 */

#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); return 1; } \
                         ++passed; } while (0)

int main(void)
{
    int passed = 0;
    struct ai_boot_info bi;
    memset(&bi, 0, sizeof(bi));
    bi.kernel_phys_start = 0x100000;
    bi.kernel_phys_end   = 0x27f000;

    vm_init(&bi);
    CHECK(vm_kernel_cr3() != 0, "内核 PML4 已建立");
    CHECK(last_cr3 == vm_kernel_cr3(), "已切换 CR3");

    uint64_t *pml4 = (uint64_t *)(uintptr_t)vm_kernel_cr3();
    uint64_t *pdpt = (uint64_t *)(uintptr_t)(pml4[0] & PTE_ADDR);
    CHECK(pdpt != NULL, "PDPT 可读");

    for (uint32_t i = 1; i < 4; ++i) {
        CHECK((pdpt[i] & PTE_P) && !(pdpt[i] & PTE_PS),
              "1..4GiB 的 PDPT 项指向页表而非 1GiB 大页");
        CHECK(!(pdpt[i] & PTE_NX), "中间级不得提前置 NX");
        uint64_t *pd = (uint64_t *)(uintptr_t)(pdpt[i] & PTE_ADDR);
        CHECK(pd != NULL, "高位直接映射 PD 可读");
        for (uint32_t j = 0; j < 512; ++j) {
            uint64_t e = pd[j];
            CHECK((e & PTE_P) && (e & PTE_PS), "叶子是 2MiB 大页");
            CHECK(!(e & PTE_U), "内核直接映射必须 supervisor-only");
            CHECK(e & PTE_NX, "内核直接映射必须 NX");
            CHECK((e & PTE_ADDR) == (uint64_t)i * VM_BIG1G +
                                    (uint64_t)j * VM_BIG2M,
                  "直接映射物理地址连续");
        }
    }

    struct vm_space *s = vm_space_create();
    CHECK(s != NULL, "用户地址空间可创建");
    for (uint32_t i = 1; i < 4; ++i)
        CHECK(s->pdpt[i] == pdpt[i], "用户空间共享内核 1..4GiB 映射");
    uint64_t *kpd = (uint64_t *)(uintptr_t)(pdpt[0] & PTE_ADDR);
    for (uint32_t i = 0; i < 512; ++i)
        CHECK(s->pd[i] == kpd[i] && !(s->pd[i] & PTE_U),
              "0..1GiB 全部复制为 supervisor-only，中断栈可用");
    CHECK(s->cr3 != vm_kernel_cr3(), "用户空间有独立 CR3");

    /* 在 supervisor 大页上建立用户页：应展开 PT，且不影响同区间其他内核页 */
    uint64_t *phys = (uint64_t *)pmm_alloc(1);
    CHECK(vm_map(s, 0x400000, (uint64_t)(uintptr_t)phys, VM_U | VM_W) == 0,
          "vm_map 可展开 supervisor 大页建立用户页");
    uint32_t fl = 0;
    CHECK(vm_lookup(s, 0x400000, NULL, &fl) == 0 && (fl & VM_U),
          "新建用户页具备 U/S=1");
    CHECK(vm_lookup(s, 0x401000, NULL, &fl) == 0 && !(fl & VM_U),
          "展开后同区间其余页仍是 supervisor 直接映射");
    CHECK(vm_check_user(s, 0x401000, 4096) != 0,
          "用户指针校验拒绝 supervisor 页");
    CHECK(vm_check_user(s, 0x400000, 4096) == 0,
          "用户指针校验接受自己的页");
    vm_space_destroy(s);

    /* 销毁用户空间后内核共享表必须仍然有效 */
    for (uint32_t i = 1; i < 4; ++i)
        CHECK((pdpt[i] & PTE_P) != 0, "共享内核页表未被误释放");

    printf("VM 2MiB fallback: %d checks PASS\n", passed);
    return 0;
}
