#ifndef AI_KERNEL_PROC_H
#define AI_KERNEL_PROC_H

/* ==========================================================================
 * AI OS 进程隔离：每进程独立页表 + ring3 + 抢占式轮转调度
 *   - vm_space：独立 PML4/PDPT/PD/PT，内核区 supervisor-only 共享
 *   - ring3 通过构造 iretq 帧进入（CS=0x1b / SS=0x13 / RFLAGS.IF=1）
 *   - PIT IRQ0 里由 sched_frame() 保存/恢复完整中断帧并切换 CR3
 *   - 用户态 #PF/#GP/#UD 只杀当前进程，系统继续运行
 * ========================================================================== */
#include <stdint.h>
#include <ai/boot_info.h>
#include "vm.h"

#define PROC_MAX        8
#define PROC_NAME       32
#define PROC_QUANTUM    5          /* 100Hz PIT -> 50ms 时间片 */
#define PROC_KSTACK     (4 * VM_PAGE)
/* 64 KiB：P8 的 attention/GGUF 调用链带 5.6 KiB tinfo[] + 多个 4 KiB
   printf/vsnprintf 缓冲，16 KiB 会向下溢出到 0x0FFFC000 之下触发 #PF
   （实机 fault_addr=0x0FFFBAF8，rip 落在 vsnprintf 的栈探测指令）。 */
#define PROC_USTACK     (16 * VM_PAGE)
#define PROC_USTACK_TOP 0x10000000ULL   /* 256MiB，落在私有 PD 内 */
#define PROC_CS3        0x1bULL
#define PROC_SS3        0x13ULL   /* 与 sysretq 的 SS 一致；GDT[2] 为 DPL3，见 kmain.c */

/* PROC_EMBRYO：正在分配页表/内核栈/ELF 段的半成品，绝不可被调度器选中。
   spawn 一个 186 KiB ELF 的窗口里有数百次页分配，PIT 中断会在其中到达；
   若此时该槽已是 PROC_READY，调度器会拿未初始化的 vm->cr3 / kstack_top /
   frame 去切换，iretq 读到栈上垃圾，随机表现为 #GP(0x10)、内核态 #PF 或
   探针无输出。资源齐备后由 spawn 末尾原子地改成 PROC_READY。 */
enum proc_state { PROC_UNUSED = 0, PROC_READY, PROC_RUNNING, PROC_ZOMBIE,
                  PROC_EMBRYO = 4, PROC_BLOCKED = 5 };

/* 与 idt.S 的 irq_common 栈布局严格一致（低地址 -> 高地址，21 项） */
struct trap_frame {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t vector;
    uint64_t errcode;            /* CPU 压入或 idt.S 的占位 0；iretq 前须弹出 */
    uint64_t rip, cs, rflags, rsp, ss;
} __attribute__((packed));

struct proc {
    int      pid;
    int      state;
    char     name[PROC_NAME];
    struct vm_space *vm;
    void    *kstack;                 /* 内核栈底（pmm_alloc） */
    uint64_t kstack_top;
    uint64_t ustack_top;
    uint64_t brk, brk_start, entry;
    uint64_t frame;                  /* 最近一次中断帧 rsp（仅诊断） */
    struct trap_frame saved;         /* 挂起帧的私有副本，见 sched_frame 说明 */
    int      quantum;
    int      exit_code;
    uint64_t switches;
    int      tgid;                   /* 0 = 进程主线程；否则为所属主线程的 pid */
    uint64_t tstack_lo;              /* 线程私有用户栈底（0 = 主线程） */
};

void     proc_init(const struct ai_boot_info *bi);
int      proc_spawn_elf(const char *name, const void *elf, uint64_t size);
int      proc_kill(int pid);
void     proc_exit_current(int status);
void     proc_yield(void);
uint64_t proc_sys_sbrk(int64_t inc);
int      proc_check_user_range(const void *p, uint64_t len);
struct proc *proc_current(void);
int      proc_count(void);
void     proc_list(void);             /* CLI: ps */
void     proc_mem_info(void);         /* CLI: mem */
int      proc_isolation_selftest(void);
int      proc_embryo_guard_selftest(void);
int      proc_thread_group_of(const struct proc *p);
int      proc_thread_create(uint64_t fn, uint64_t arg);
void     proc_thread_exit_current(int status);
int      proc_futex_wait(uint64_t uaddr, uint32_t val,
                         const struct trap_frame *ret_frame);
int      proc_futex_wake(uint64_t uaddr, int count);
int      proc_futex_waiters(void);

/* 调度器：由 irq_dispatch 在 IRQ0 传入当前中断帧 rsp；返回 0 表示不切换，
   否则返回下一个进程保存好的中断帧 rsp（汇编据此换栈后 iretq） */
uint64_t sched_frame(uint64_t frame_rsp);
/* CPU 异常：返回 1 表示已按「杀掉用户进程」处理并触发调度 */
int      proc_on_exception(uint64_t vector, uint64_t frame_rsp);
int      proc_try_demand_page(uint64_t frame_rsp);

/* 硬件相关，proc_hw.c 实现（host 测试可替换） */
void     proc_hw_kernel_init(void);
void     proc_hw_activate(const struct proc *p);
void     proc_hw_enter_idle(void);
uint64_t proc_hw_cr2(void);
uint64_t proc_hw_xcr0(void);
void     proc_hw_enable_simd(void);       /* 返回 XCR0；0 表示 OS 未启用 AVX 状态 */
void     proc_hw_idle_wait(void);
void     proc_hw_idle_wait_from_syscall(void);

#endif
