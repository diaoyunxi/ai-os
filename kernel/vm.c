/* ==========================================================================
 * AI OS 虚拟内存实现：4KiB 页 + 2MiB/1GiB 大页混合
 * 内核与所有进程共享「supervisor-only 恒等映射」，用户页只存在于进程私有
 * PML4[0]->PDPT[0]->PD 之下，由 U/S + NX 位提供硬件级隔离。
 * ========================================================================== */
#include <stdint.h>
#include <ai/boot_info.h>
#include "vm.h"
#include "pmm.h"
#include "console.h"

static uint64_t *g_kernel_pml4, *g_kernel_pdpt, *g_kernel_pd;
/* CPU 不支持 1GiB 大页时，用 3 张 2MiB 页表展开 1..4GiB 直接映射。
   这些表被所有进程 pdpt[1..3] 共享，绝不随 vm_space_destroy 释放。 */
static uint64_t *g_kernel_pd_hi[3];
static uint64_t  g_kernel_cr3;
static uint64_t  g_kernel_lo, g_kernel_hi;   /* 内核镜像物理区间 */

static uint64_t *page_alloc(void)
{
    void *p = pmm_alloc(1);
    return (uint64_t *)p;                    /* pmm_alloc 已清零；恒等映射可直接访问 */
}

static uint64_t entry(uint64_t phys, uint32_t flags)
{
    uint64_t e = (phys & PTE_ADDR) | PTE_P;
    if (flags & VM_W) e |= PTE_W;
    if (flags & VM_U) e |= PTE_U;
    if (!(flags & VM_X)) e |= PTE_NX;
    return e;
}

static uint32_t entry_flags(uint64_t e)
{
    uint32_t f = 0;
    if (e & PTE_U) f |= VM_U;
    if (e & PTE_W) f |= VM_W;
    if (!(e & PTE_NX)) f |= VM_X;
    return f;
}

uint64_t vm_kernel_cr3(void) { return g_kernel_cr3; }
void vm_activate(uint64_t cr3) { vm_hw_write_cr3(cr3); }

int vm_is_user_va(uint64_t va)
{ return va >= VM_USER_MIN && va < VM_USER_MAX && (va & 0xfff) == 0; }

void vm_init(const struct ai_boot_info *bi)
{
    g_kernel_lo = bi->kernel_phys_start & ~(VM_BIG2M - 1);
    g_kernel_hi = (bi->kernel_phys_end + VM_BIG2M - 1) & ~(VM_BIG2M - 1);

    g_kernel_pml4 = page_alloc();
    g_kernel_pdpt = page_alloc();
    g_kernel_pd   = page_alloc();
    if (!g_kernel_pml4 || !g_kernel_pdpt || !g_kernel_pd) {
        console_puts("vm: FATAL cannot allocate kernel page tables\n");
        for (;;) __asm__ volatile("hlt");
    }

    /* 0..1GiB：2MiB 大页直接映射；只有内核镜像所在大页允许执行 */
    for (uint32_t i = 0; i < 512; ++i) {
        uint64_t phys = (uint64_t)i * VM_BIG2M;
        uint32_t f = VM_W;
        if (phys >= g_kernel_lo && phys < g_kernel_hi) f |= VM_X;
        g_kernel_pd[i] = entry(phys, f) | PTE_PS;
    }
    /* 1..4GiB：supervisor-only + NX=1 的直接映射。
       优先 1GiB 大页；QEMU 默认 qemu64 与部分老 CPU 没有 PDPE1GB，
       此时展开成 2MiB 页表，语义完全一致（叶子项权限相同）。
       中间级页表项必须放开 U/W/NX（各级权限位累积语义），真正的限制放叶子。 */
    g_kernel_pdpt[0] = entry((uint64_t)(uintptr_t)g_kernel_pd, VM_U | VM_W | VM_X);
    if (vm_hw_has_1gb_pages()) {
        for (uint32_t i = 1; i < 4; ++i)
            g_kernel_pdpt[i] = entry((uint64_t)i * VM_BIG1G, VM_W) | PTE_PS;
    } else {
        console_puts("vm: no 1GiB pages, expanding 1-4GiB with 2MiB pages\n");
        for (uint32_t i = 1; i < 4; ++i) {
            uint64_t *pd = page_alloc();
            if (!pd) {
                console_puts("vm: FATAL cannot allocate high direct-map PD\n");
                for (;;) __asm__ volatile("hlt");
            }
            for (uint32_t j = 0; j < 512; ++j)
                pd[j] = entry((uint64_t)i * VM_BIG1G + (uint64_t)j * VM_BIG2M,
                              VM_W) | PTE_PS;
            g_kernel_pd_hi[i - 1] = pd;
            g_kernel_pdpt[i] = entry((uint64_t)(uintptr_t)pd, VM_U | VM_W | VM_X);
        }
    }
    g_kernel_pml4[0] = entry((uint64_t)(uintptr_t)g_kernel_pdpt, VM_U | VM_W | VM_X);
    g_kernel_cr3 = (uint64_t)(uintptr_t)g_kernel_pml4;

    vm_hw_enable_nxe_wp();                 /* EFER.NXE + CR0.WP */
    vm_hw_write_cr3(g_kernel_cr3);
    console_puts("vm: kernel cr3="); console_put_hex(g_kernel_cr3);
    console_puts(" NXE/WP on, supervisor-only direct map 0-4GiB\n");
}

struct vm_space *vm_space_create(void)
{
    struct vm_space *s = (struct vm_space *)page_alloc();
    if (!s) return (struct vm_space *)0;
    s->pml4 = page_alloc();
    s->pdpt = page_alloc();
    s->pd   = page_alloc();
    if (!s->pml4 || !s->pdpt || !s->pd) { vm_space_destroy(s); return (struct vm_space *)0; }

    /* 共享内核 1..4GiB 直接映射 */
    for (uint32_t i = 1; i < 4; ++i) s->pdpt[i] = g_kernel_pdpt[i];
    s->pdpt[0] = entry((uint64_t)(uintptr_t)s->pd, VM_U | VM_W | VM_X);
    s->pml4[0] = entry((uint64_t)(uintptr_t)s->pdpt, VM_U | VM_W | VM_X);

    /* 0..1GiB 的 512 个 2MiB 大页全部复制。它们在内核 pd 里都是
       U/S=0（supervisor-only，NX=1，仅镜像大页可执行），用户态访问会 #PF，
       隔离性由叶子权限保证，无需留空。
       必须完整复制：UEFI 提供的内核栈、IDT/GDT、内核 BSS 都在这一段，
       ring3->ring0 中断时 CPU 用的是「当前 cr3」去压 TSS.RSP0 的栈帧，
       若这些页在用户 cr3 下未映射会立刻 #PF -> #DF -> Triple fault。
       用户私有页由 vm_map 把对应 PD 大页项展开成 PT 后单独映射。 */
    for (uint32_t i = 0; i < 512; ++i)
        s->pd[i] = g_kernel_pd[i];
    s->cr3 = (uint64_t)(uintptr_t)s->pml4;
    s->maps = 0;
    return s;
}

void vm_space_destroy(struct vm_space *s)
{
    if (!s) return;
    if (s->pd) {
        for (uint32_t i = 0; i < 512; ++i) {
            uint64_t e = s->pd[i];
            if ((e & PTE_P) && !(e & PTE_PS)) {          /* 4KiB 细页表 */
                uint64_t *pt = (uint64_t *)(uintptr_t)(e & PTE_ADDR);
                for (uint32_t j = 0; j < 512; ++j)
                    /* 只释放用户私有页；展开出来的 supervisor 直接映射页
                       属于内核物理内存，绝不能回收。 */
                    if ((pt[j] & PTE_P) && (pt[j] & PTE_U))
                        pmm_free((void *)(uintptr_t)(pt[j] & PTE_ADDR), 1);
                pmm_free(pt, 1);
            }
        }
        pmm_free(s->pd, 1);
    }
    if (s->pdpt) pmm_free(s->pdpt, 1);
    if (s->pml4) pmm_free(s->pml4, 1);
    pmm_free(s, 1);
}

/* 把 4KiB 用户页映射进进程私有 PD（必要时把 2MiB 大页项换成 PT） */
int vm_map(struct vm_space *s, uint64_t va, uint64_t pa, uint32_t flags)
{
    if (!s || !vm_is_user_va(va)) return -1;
    uint32_t pdi = (uint32_t)(va >> 21);
    uint32_t pti = (uint32_t)((va >> 12) & 0x1ff);
    uint64_t e = s->pd[pdi];
    uint64_t *pt;
    if (e & PTE_PS) {
        /* 内核直接映射大页：展开成 512 个同权限的 4KiB supervisor 页，
           这样内核态仍能访问这段物理内存，同时腾出 PT 项给用户页。 */
        pt = (uint64_t *)pmm_alloc(1);
        if (!pt) return -1;
        uint64_t base = e & PTE_ADDR;
        uint32_t f = entry_flags(e);
        for (uint32_t j = 0; j < 512; ++j)
            pt[j] = entry(base + (uint64_t)j * VM_PAGE, f);
        s->pd[pdi] = entry((uint64_t)(uintptr_t)pt, VM_U | VM_W | VM_X);
    } else if (e & PTE_P) {
        pt = (uint64_t *)(uintptr_t)(e & PTE_ADDR);
    } else {
        pt = (uint64_t *)pmm_alloc(1);
        if (!pt) return -1;
        s->pd[pdi] = entry((uint64_t)(uintptr_t)pt, VM_U | VM_W | VM_X);
        /* PD 项放开 U/W/NX，由 PT 项（叶子）决定最终权限 */
    }
    /* 展开出来的 supervisor 直接映射项（无 PTE_U）不是用户映射，可覆盖；
       只有真正的用户页才算「已映射」。 */
    if ((pt[pti] & PTE_P) && (pt[pti] & PTE_U)) return -1;
    pt[pti] = entry(pa, (flags & (VM_U | VM_W | VM_X)) | VM_U);
    ++s->maps;
    return 0;
}

int vm_unmap(struct vm_space *s, uint64_t va, int free_phys)
{
    if (!s || !vm_is_user_va(va)) return -1;
    uint32_t pdi = (uint32_t)(va >> 21);
    uint32_t pti = (uint32_t)((va >> 12) & 0x1ff);
    uint64_t e = s->pd[pdi];
    if (!(e & PTE_P) || (e & PTE_PS)) return -1;
    uint64_t *pt = (uint64_t *)(uintptr_t)(e & PTE_ADDR);
    if (!(pt[pti] & PTE_P)) return -1;
    if (free_phys) pmm_free((void *)(uintptr_t)(pt[pti] & PTE_ADDR), 1);
    pt[pti] = 0;
    if (s->maps) --s->maps;
    return 0;
}

int vm_lookup(struct vm_space *s, uint64_t va, uint64_t *pa, uint32_t *flags)
{
    if (!s) return -1;
    uint64_t i4 = (va >> 39) & 0x1ff;
    uint64_t i3 = (va >> 30) & 0x1ff;
    uint64_t i2 = (va >> 21) & 0x1ff;
    uint64_t i1 = (va >> 12) & 0x1ff;
    uint64_t e = s->pml4[i4];
    if (!(e & PTE_P)) return -1;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)(e & PTE_ADDR);
    e = pdpt[i3];
    if (!(e & PTE_P)) return -1;
    if (e & PTE_PS) {
        if (pa) *pa = (e & PTE_ADDR) | (va & (VM_BIG1G - 1));
        if (flags) *flags = entry_flags(e);
        return 0;
    }
    uint64_t *pd = (uint64_t *)(uintptr_t)(e & PTE_ADDR);
    e = pd[i2];
    if (!(e & PTE_P)) return -1;
    if (e & PTE_PS) {
        if (pa) *pa = (e & PTE_ADDR) | (va & (VM_BIG2M - 1));
        if (flags) *flags = entry_flags(e);
        return 0;
    }
    uint64_t *pt = (uint64_t *)(uintptr_t)(e & PTE_ADDR);
    e = pt[i1];
    if (!(e & PTE_P)) return -1;
    if (pa) *pa = (e & PTE_ADDR) | (va & 0xfff);
    if (flags) *flags = entry_flags(e);
    return 0;
}

int vm_check_user(struct vm_space *s, uint64_t va, uint64_t len)
{
    if (!s || len == 0) return 0;
    if (va > ~0ULL - len) return -1;
    uint64_t end = va + len;
    for (uint64_t p = va & ~0xfffULL; p < end; p += VM_PAGE) {
        uint32_t f = 0;
        int lr = vm_lookup(s, p, (uint64_t *)0, &f);
        if (lr || !(f & VM_U)) {
            extern void console_puts(const char *);
            extern void console_put_hex(uint64_t);
            static int diag;
            if (diag++ < 4) {
                console_puts("vm_check_user FAIL va="); console_put_hex(p);
                console_puts(" lr="); console_put_hex((uint64_t)(int64_t)lr);
                console_puts(" f="); console_put_hex(f);
                console_puts(" cr3="); console_put_hex(s->cr3);
                { uint32_t pdi = (uint32_t)(p >> 21); uint32_t pti = (uint32_t)((p >> 12) & 0x1ff);
                  uint64_t pde = s->pd[pdi];
                  console_puts(" pde="); console_put_hex(pde);
                  if ((pde & PTE_P) && !(pde & PTE_PS)) {
                      uint64_t *pt = (uint64_t *)(uintptr_t)(pde & PTE_ADDR);
                      console_puts(" pte="); console_put_hex(pt[pti]);
                  }
                  console_puts("\n"); }
            }
            return -1;
        }
    }
    return 0;
}
