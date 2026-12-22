/* ==========================================================================
 * AI OS 系统调用入口：ring3 用户进程 -> ring0 内核的唯一合法通道。
 * WRITE 前做用户指针边界检查（vm_check_user），EXIT/SBRK/YIELD/GETPID 由
 * 进程层实现；内核栈指针在每次进程切换时由 proc_hw_activate 更新。
 * ========================================================================== */
#include <ai/syscall.h>
#include "console.h"
#include "proc.h"
#include "usercall.h"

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
/* P22：futex_wait 阻塞后由调度器切走，唤醒时必须用完整用户现场构造 iret
   帧；入口汇编在切栈前把全部寄存器按 trap_frame 布局存到这里。 */
struct trap_frame g_syscall_frame __attribute__((used));

extern void ai_syscall_entry(void);
uint64_t ai_syscall_handler(uint64_t num, uint64_t a1, uint64_t a2,
                            uint64_t a3, uint64_t a4)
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

uint64_t ai_syscall_handler(uint64_t num, uint64_t a1, uint64_t a2,
                            uint64_t a3, uint64_t a4)
{
    switch (num) {
    case AI_SYS_WRITE:
        /* 拒绝用户传入内核地址 / 未映射页 / 其它进程的页 */
        if (proc_check_user_range((const void *)(uintptr_t)a2, a3)) return (uint64_t)-1;
        console_serial_write((const char *)(uintptr_t)a2, a3);
        return a3;
    case AI_SYS_EXIT: {
        /* fd/VMA 由 proc_exit_current 按线程组统一回收 */
        proc_exit_current((int)a1);
        proc_hw_idle_wait_from_syscall();     /* 开中断等 IRQ0 调度切走，不再返回 */
        return 0;
    }
    case AI_SYS_SBRK:
        return proc_sys_sbrk((int64_t)a1);
    case AI_SYS_YIELD:
        proc_yield();
        return 0;
    case AI_SYS_GETPID: {
        struct proc *p = proc_current();
        return p ? (uint64_t)p->pid : 0;
    }
    case AI_SYS_OPEN:
        return (uint64_t)(int64_t)usercall_open((const char *)(uintptr_t)a1,
                                                (int)a2, (int)a3);
    case AI_SYS_CLOSE:
        return (uint64_t)(int64_t)usercall_close((int)a1);
    case AI_SYS_READ:
        return (uint64_t)usercall_read((int)a1, (void *)(uintptr_t)a2, a3);
    case AI_SYS_LSEEK:
        return (uint64_t)usercall_lseek((int)a1, (int64_t)a2, (int)a3);
    case AI_SYS_FSTAT:
        return (uint64_t)(int64_t)usercall_fstat((int)a1,
                            (struct ai_user_stat *)(uintptr_t)a2);
    case AI_SYS_CLOCK:
        return (uint64_t)(int64_t)usercall_clock((int)a1,
                            (struct ai_timespec *)(uintptr_t)a2);
    case AI_SYS_MMAP:
        return usercall_mmap((int)a1, a2, a3, (int)a4);
    case AI_SYS_MUNMAP:
        return (uint64_t)(int64_t)usercall_munmap(a1, a2);
    case AI_SYS_THREAD:
        return (uint64_t)(int64_t)usercall_thread(a1, a2);
    case AI_SYS_FUTEX:
        if (a2 == AI_FUTEX_WAIT) {
            int rc = proc_futex_wait(a1, (uint32_t)a3, &g_syscall_frame);
            if (rc < 0) return (uint64_t)-1;
            if (rc > 0) return 1;           /* 值已变：用户态重试，不必睡 */
            /* 已 BLOCKED：在内核态等 IRQ0 由调度器切到别的线程，不返回 */
            proc_hw_idle_wait_from_syscall();
            return 0;
        }
        if (a2 == AI_FUTEX_WAKE)
            return (uint64_t)(int64_t)proc_futex_wake(a1, (int)a4);
        return (uint64_t)-1;
    case AI_SYS_MSYNC:
        return (uint64_t)(int64_t)usercall_msync(a1, a2);
    case AI_SYS_FLUSH:
        return (uint64_t)(int64_t)usercall_flush();
    case AI_SYS_TEXIT:
        proc_thread_exit_current((int)a1);
        proc_hw_idle_wait_from_syscall();
        return 0;
    case AI_SYS_XCR0:
        return proc_hw_xcr0();
    default:
        return (uint64_t)-1;
    }
}

/* 进程切换时由 proc_hw.c 调用，保持 gs:8 指向当前进程内核栈 */
void syscall_set_kernel_rsp(uint64_t top) { g_cpu.kernel_rsp = top; }

void syscall_init(void)
{
    g_cpu.user_rsp = 0;
    g_cpu.kernel_rsp = (uint64_t)(uintptr_t)(g_sys_stack + sizeof(g_sys_stack));
    wrmsr(MSR_KERNEL_GS_BASE, (uint64_t)(uintptr_t)&g_cpu);
    /* [63:48]=0x0b -> SYSCALL CS=0x08；[47:32]=0x08 -> SYSRET 到 64-bit
       用户态 CS=0x08+16=0x18(+3=0x1b)、SS=0x08+8=0x10(+3=0x13)。
       GDT 0x10 项因此必须是 DPL3 数据段，否则中断后 iretq 重载 0x13 会 #GP。 */
    wrmsr(MSR_STAR, (0x0bULL << 48) | (0x08ULL << 32));
    wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)ai_syscall_entry);
    wrmsr(MSR_SFMASK, 0x200u);         /* 进入时清 IF */
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);
}

/* 汇编入口：swapgs 取内核栈，重排寄存器到 SysV 参数位后调用 C 分派器。
   注意：Linux/SysV 的 syscall ABI 只破坏 rax(返回值)、rcx、r11，其余
   寄存器必须由内核保持。这里为凑 C 函数第 5 参数把 r10 搬到 r8，
   若不先保存并在返回前恢复 r8/r9/r10，编译器跨 syscall 保存在这些
   寄存器里的值（如 FILE*）会被改坏：实机引导中 fseek 因此把内核地址
   0x292978 当 FILE* 写 eof 字段而 #PF。 */
__asm__(
    ".code64\n"
    ".text\n"
    ".globl ai_syscall_entry\n"
    ".type ai_syscall_entry, @function\n"
    "ai_syscall_entry:\n"
    "    swapgs\n"
    /* P22：切内核栈前保存完整用户现场（rsp 此刻仍是用户栈）。
       futex 阻塞唤醒后用这份现场构造 iret 帧，精确回到 syscall 之后。 */
    "    movq %rax, g_syscall_frame+0(%rip)\n"
    "    movq %rbx, g_syscall_frame+8(%rip)\n"
    "    movq %rcx, g_syscall_frame+16(%rip)\n"     /* 用户 rip */
    "    movq %rdx, g_syscall_frame+24(%rip)\n"
    "    movq %rsi, g_syscall_frame+32(%rip)\n"
    "    movq %rdi, g_syscall_frame+40(%rip)\n"
    "    movq %rbp, g_syscall_frame+48(%rip)\n"
    "    movq %r8,  g_syscall_frame+56(%rip)\n"
    "    movq %r9,  g_syscall_frame+64(%rip)\n"
    "    movq %r10, g_syscall_frame+72(%rip)\n"
    "    movq %r11, g_syscall_frame+80(%rip)\n"     /* 用户 rflags */
    "    movq %r12, g_syscall_frame+88(%rip)\n"
    "    movq %r13, g_syscall_frame+96(%rip)\n"
    "    movq %r14, g_syscall_frame+104(%rip)\n"
    "    movq %r15, g_syscall_frame+112(%rip)\n"
    "    movq %rsp, g_syscall_frame+160(%rip)\n"    /* 用户 rsp */
    "    movq %rsp, %gs:0\n"
    "    movq %gs:8, %rsp\n"
    "    pushq %r11\n"              /* sysret 用的 rflags */
    "    pushq %rcx\n"              /* sysret 用的 rip */
    "    pushq %r10\n"              /* 以下三个为用户态需保持的寄存器 */
    "    pushq %r9\n"
    "    pushq %r8\n"
    "    pushq %rax\n"              /* 调用号暂存（第 6 次 push，保持 16B 对齐） */
    "    movq %rdx, %rcx\n"         /* a3 -> 第 4 参数 */
    "    movq %r10, %r8\n"         /* a4 -> 第 5 参数（r10 已入栈但值未变） */
    "    movq %rsi, %rdx\n"         /* a2 -> 第 3 参数 */
    "    movq %rdi, %rsi\n"         /* a1 -> 第 2 参数 */
    "    movq (%rsp), %rdi\n"       /* num -> 第 1 参数（不弹栈） */
    "    cld\n"
    "    call ai_syscall_handler\n"
    "    addq $8, %rsp\n"           /* 弹掉调用号槽 */
    "    popq %r8\n"                /* 复原用户态 r8/r9/r10 */
    "    popq %r9\n"
    "    popq %r10\n"
    "    popq %rcx\n"
    "    popq %r11\n"
    "    movq %gs:0, %rsp\n"
    "    swapgs\n"
    "    sysretq\n"
    ".size ai_syscall_entry, .-ai_syscall_entry\n");
