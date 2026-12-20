/* ==========================================================================
 * AI OS 进程隔离的硬件落点：GDT/TSS、CR3 切换、NXE/WP、CR2、syscall 内核栈同步
 * 与可 host 测试的 vm.c / proc.c 分离，特权操作全部集中在这里。
 * ========================================================================== */
#include <stdint.h>
#include "proc.h"
#include "vm.h"
#include "console.h"

/* kmain.c 提供：把 16 字节 TSS 描述符装进 GDT 索引 5/6 并重装 GDTR */
extern void gdt_set_tss(uint64_t lo, uint64_t hi);
extern void syscall_set_kernel_rsp(uint64_t top);

#define MSR_EFER   0xc0000080u
#define EFER_NXE   (1u << 11)
#define CR0_WP     (1u << 16)
#define TSS_SEL    0x30u          /* GDT 索引 6：0x28 已给内核数据段 */

struct ai_tss {
    uint32_t reserved0;
    uint64_t rsp0, rsp1, rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3, iomap_base;
} __attribute__((packed));

static struct ai_tss g_tss;
static uint64_t g_idle_rsp0;

static inline void wrmsr(uint32_t msr, uint64_t v)
{ __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory"); }
static inline uint64_t rdmsr(uint32_t msr)
{ uint32_t lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
  return ((uint64_t)hi << 32) | lo; }

static inline uint64_t read_cr4(void)
{ uint64_t v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
static inline void write_cr4(uint64_t v)
{ __asm__ volatile("mov %0, %%cr4" : : "r"(v) : "memory"); }
static inline void xsetbv(uint32_t idx, uint64_t v)
{ __asm__ volatile("xsetbv" : : "c"(idx), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory"); }
static inline uint64_t xgetbv(uint32_t idx)
{ uint32_t lo, hi; __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(idx));
  return ((uint64_t)hi << 32) | lo; }

static inline uint64_t read_cr0(void)
{ uint64_t v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline void write_cr0(uint64_t v)
{ __asm__ volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }

void vm_hw_write_cr3(uint64_t cr3)
{ __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory"); }

void vm_hw_enable_nxe_wp(void)
{
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_NXE);   /* 使 NX 位生效 */
    write_cr0(read_cr0() | CR0_WP);                 /* 内核也遵守只读页 */
}

int vm_hw_has_1gb_pages(void)
{
    uint32_t a = 0, b = 0, c = 0, d = 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                     : "a"(0x80000001u), "c"(0));
    return (d & (1u << 26)) ? 1 : 0;               /* PDPE1GB */
}

uint64_t proc_hw_cr2(void)
{ uint64_t v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }

/* OSXSAVE + XCR0：让 ring3 使用 AVX/AVX2 不会 #UD（P5 的前置条件）。
   xsetbv/xgetbv 用内联汇编，不要求内核自身编出 SIMD 指令。 */
#define CR4_OSXSAVE (1ULL << 18)
#define XCR0_X87    (1ULL << 0)
#define XCR0_SSE    (1ULL << 1)
#define XCR0_AVX    (1ULL << 2)

void proc_hw_enable_simd(void)
{
    /* QEMU 默认 qemu64 与部分老 CPU 没有 XSAVE/AVX。无 XSAVE 时写
       CR4.OSXSAVE 会 #GP、xsetbv 会 #UD，直接把内核启动卡死。
       SSE2 是 x86-64 基线，无需 XSAVE 即可在 ring3 使用。 */
    uint32_t a = 0, b = 0, c = 0, d = 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                     : "a"(1u), "c"(0u));
    const uint32_t CPUID_XSAVE = 1u << 26;
    const uint32_t CPUID_AVX   = 1u << 28;
    /* 无 XSAVE 的 CPU 上 SSE2 仍由 CR4.OSFXSR/OSXMMEXCPT 使能：
       x86-64 基线含 SSE2，gcc 常用 movaps/pxor 做结构体清零，
       不置这两位会让 ring3 执行到 SSE 指令直接 #UD。 */
    const uint64_t CR4_OSFXSR     = 1ULL << 9;
    const uint64_t CR4_OSXMMEXCPT = 1ULL << 10;
    if (!(c & CPUID_XSAVE)) {
        uint64_t cr4 = read_cr4();
        if ((cr4 & (CR4_OSFXSR | CR4_OSXMMEXCPT)) !=
            (CR4_OSFXSR | CR4_OSXMMEXCPT))
            write_cr4(cr4 | CR4_OSFXSR | CR4_OSXMMEXCPT);
        return;
    }

    uint64_t cr4 = read_cr4();
    if (!(cr4 & CR4_OSXSAVE)) write_cr4(cr4 | CR4_OSXSAVE);
    if (read_cr4() & CR4_OSXSAVE)
        xsetbv(0, XCR0_X87 | XCR0_SSE | ((c & CPUID_AVX) ? XCR0_AVX : 0));
}

uint64_t proc_hw_xcr0(void)
{
    if (!(read_cr4() & CR4_OSXSAVE)) return 0;
    return xgetbv(0);
}

void proc_hw_kernel_init(void)
{
    uint64_t base = (uint64_t)(uintptr_t)&g_tss;
    uint64_t limit = sizeof(g_tss) - 1;
    uint64_t lo = ((base & 0xffffULL) << 16) | (limit & 0xffffULL)
                | (((base >> 16) & 0xffULL) << 32)
                | (0x89ULL << 40)                       /* P=1, 64-bit available TSS */
                | (((limit >> 16) & 0xfULL) << 48)
                | (((base >> 24) & 0xffULL) << 56);
    uint64_t hi = base >> 32;
    gdt_set_tss(lo, hi);
    __asm__ volatile("ltr %w0" : : "r"((uint16_t)TSS_SEL));

    /* idle 运行在 UEFI 提供的 64KiB 内核栈上；ring3->ring0 中断用 TSS.RSP0 */
    uint64_t rsp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(rsp));
    g_idle_rsp0 = (rsp + 0xffffULL) & ~0xffffULL;
    g_tss.rsp0 = g_idle_rsp0;
    g_tss.iomap_base = sizeof(g_tss);
    syscall_set_kernel_rsp(g_idle_rsp0);
    console_puts("proc: TSS.RSP0="); console_put_hex(g_tss.rsp0);
    console_puts(" ltr="); console_put_hex(TSS_SEL);
    console_puts("\n");
}

void proc_hw_activate(const struct proc *p)
{
    vm_hw_write_cr3(p->vm->cr3);
    g_tss.rsp0 = p->kstack_top;
    syscall_set_kernel_rsp(p->kstack_top);
}

void proc_hw_enter_idle(void)
{
    vm_hw_write_cr3(vm_kernel_cr3());
    g_tss.rsp0 = g_idle_rsp0;
    syscall_set_kernel_rsp(g_idle_rsp0);
}

void proc_hw_idle_wait(void)
{
    /* EXIT/YIELD 后开中断并停机，等下一个 IRQ0 由调度器切走（不返回） */
    __asm__ volatile("sti");
    for (;;) __asm__ volatile("hlt");
}

void proc_hw_idle_wait_from_syscall(void)
{
    /* ai_syscall_entry 进入时 swapgs，正常路径由 sysretq 前的 swapgs 复原。
       但 EXIT/YIELD 会在这里停机，由 IRQ0 的 sched_frame 直接 iretq 到另一个
       用户进程，ai_syscall_entry 的收尾永远不执行 —— GS 会一直停在内核态。
       下一个进程再执行 syscall 时 swapgs 反而把 GS.base 换成用户值，
       `%gs:8` 读到 0 导致内核栈指针为 0、push 触发 #PF->#DF->Triple fault。
       所以不返回的路径必须自己把 GS 换回去。 */
    __asm__ volatile("swapgs");
    __asm__ volatile("sti");
    for (;;) __asm__ volatile("hlt");
}
