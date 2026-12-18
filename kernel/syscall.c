/* ==========================================================================
 * AI OS 系统调用入口：为交叉编译到本系统的 C/C++/CPython 程序提供落点。
 * 当前内核还没有用户态调度器，因此只实现 WRITE(串口)/EXIT/SBRK/YIELD 的
 * 最小分派；MSR 与 GDT 已配置好，后续接入用户态加载器即可直接 sysret。
 * ========================================================================== */
#include <ai/syscall.h>
#include "console.h"

#define MSR_EFER          0xc0000080u
#define MSR_STAR          0xc0000081u
#define MSR_LSTAR         0xc0000082u
#define MSR_SFMASK        0xc0000084u
#define MSR_KERNEL_GS_BASE 0xc0000102u
#define EFER_SCE          (1u << 0)

struct ai_percpu {
    uint64_t user_rsp;
    uint64_t kernel_rsp;
};

static struct ai_percpu g_cpu;
static uint8_t g_sys_stack[16384] __attribute__((aligned(16)));

extern void ai_syscall_entry(void);
uint64_t ai_syscall_handler(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3)
    __attribute__((used));

static inline void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value),
                     "d"((uint32_t)(value >> 32)) : "memory");
}

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

uint64_t ai_syscall_handler(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3)
{
    switch (num) {
    case AI_SYS_WRITE:
        console_serial_write((const char *)(uintptr_t)a2, a3);
        return a3;
    case AI_SYS_EXIT:
        console_puts("[AI OS] user program exited, status=");
        console_put_u64(a1);
        console_puts("\n");
        for (;;) __asm__ volatile("hlt");
    case AI_SYS_SBRK:
        return 0;               /* 内存管理尚未实现 */
    case AI_SYS_YIELD:
        return 0;
    default:
        return (uint64_t)-1;
    }
}

void syscall_init(void)
{
    g_cpu.user_rsp = 0;
    g_cpu.kernel_rsp = (uint64_t)(uintptr_t)(g_sys_stack + sizeof(g_sys_stack));
    wrmsr(MSR_KERNEL_GS_BASE, (uint64_t)(uintptr_t)&g_cpu);
    /* SYSCALL CS=0x08(kernel code)，SYSRET CS/SS 由 0x0b+16/+24 得到 0x1b/0x23 */
    wrmsr(MSR_STAR, (0x0bULL << 48) | (0x08ULL << 32));
    wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)ai_syscall_entry);
    wrmsr(MSR_SFMASK, 0x200u);         /* 进入时清 IF */
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);
}

/* 汇编入口：swapgs 取内核栈，重排寄存器到 SysV 参数位后调用 C 分派器 */
__asm__(
    ".code64\n"
    ".text\n"
    ".globl ai_syscall_entry\n"
    ".type ai_syscall_entry, @function\n"
    "ai_syscall_entry:\n"
    "    swapgs\n"
    "    movq %rsp, %gs:0\n"
    "    movq %gs:8, %rsp\n"
    "    pushq %r11\n"              /* sysret 用的 rflags */
    "    pushq %rcx\n"              /* sysret 用的 rip */
    "    pushq %rax\n"              /* 调用号暂存 */
    "    movq %rdx, %rcx\n"         /* a3 -> 第 4 参数 */
    "    movq %rsi, %rdx\n"         /* a2 -> 第 3 参数 */
    "    movq %rdi, %rsi\n"         /* a1 -> 第 2 参数 */
    "    popq %rdi\n"               /* num -> 第 1 参数 */
    "    cld\n"
    "    call ai_syscall_handler\n"
    "    popq %rcx\n"
    "    popq %r11\n"
    "    movq %gs:0, %rsp\n"
    "    swapgs\n"
    "    sysretq\n"
    ".size ai_syscall_entry, .-ai_syscall_entry\n");
