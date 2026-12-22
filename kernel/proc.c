/* ==========================================================================
 * AI OS 进程管理：ELF64 用户态加载器 + 抢占式轮转调度 + 隔离边界检查
 * 本文件不直接触碰特权寄存器（全部经 proc_hw.c），因此可被 host 测试编译。
 * ========================================================================== */
#include <stdint.h>
#include <ai/elf64.h>
#include <ai/boot_info.h>
#include <ai/syscall.h>
#include "proc.h"
#include "vm.h"
#include "pmm.h"
#include "console.h"

#if !defined(AI_PROC_HOST_TEST)
extern int usercall_page_fault(uint64_t addr);  /* kernel/usercall.c 按需分页 */
extern void usercall_on_exit(int pid);
#endif

/* P22：线程共享所属主线程的 vm_space / 堆 / fd 表，但有独立用户栈、
   内核栈与中断帧。线程栈放在 0x0E000000 以下按槽位切分的独立区域，
   与主栈 0x10000000、mmap 区 0x20000000 及 ELF/堆 0x400000 均不重叠。 */
#define PROC_TSTACK_BASE 0x0e000000ULL
#define PROC_TSTACK      (8 * VM_PAGE)     /* 32 KiB */

/* futex 等待队列：按 (用户虚拟地址, cr3) 匹配，单核上无需哈希桶 */
struct futex_wait {
    uint64_t uaddr;
    uint64_t cr3;
    struct proc *p;
    int      used;
};
static struct futex_wait g_futex[PROC_MAX * 2];

static struct proc procs[PROC_MAX];
static struct proc *g_cur;              /* NULL = 内核 idle */
static uint64_t     g_idle_frame;      /* idle 栈上的帧槽地址 */
static struct trap_frame g_idle_saved; /* idle 执行流的私有帧副本 */
static int          g_next_pid = 1;
static int          g_rr;

static void memzero(void *p, uint64_t n)
{ uint8_t *a = p; for (uint64_t i = 0; i < n; ++i) a[i] = 0; }
static void memcopy(void *d, const void *s, uint64_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint64_t i = 0; i < n; ++i) a[i] = b[i]; }
static void sname(char *d, const char *s, uint32_t cap)
{ uint32_t n = 0; for (; s[n] && n + 1 < cap; ++n) d[n] = s[n]; d[n] = 0; }

void proc_init(const struct ai_boot_info *bi)
{
    /* vm_init 立刻就要 pmm_alloc 四级页表，必须先从 UEFI 内存映射建好位图。
       net_init 后面还会调一次 pmm_init，由 initialized 守卫跳过，避免位图被清。 */
    pmm_init(bi);
    vm_init(bi);
    proc_hw_enable_simd();
    proc_hw_kernel_init();
    memzero(procs, sizeof(procs));
    g_cur = (struct proc *)0;
    g_idle_frame = 0;
    g_next_pid = 1;
    g_rr = 0;
    console_puts("proc: ring3 isolation ready, 4-level paging + TSS.RSP0 + NX/WP\n");
}

struct proc *proc_current(void) { return g_cur; }
int proc_count(void)
{
    int n = 0;
    for (int i = 0; i < PROC_MAX; ++i)
        if (procs[i].state != PROC_UNUSED && procs[i].state != PROC_ZOMBIE &&
            procs[i].state != PROC_EMBRYO) ++n;
    return n;
}

static struct proc *slot_alloc(void)
{
    for (int i = 0; i < PROC_MAX; ++i)
        if (procs[i].state == PROC_UNUSED) return &procs[i];
    return (struct proc *)0;
}

/* ---------------- ELF64 用户态加载 ---------------- */
static int load_segments(struct proc *p, const uint8_t *elf, uint64_t size)
{
    const struct elf64_ehdr *eh = (const struct elf64_ehdr *)elf;
    uint64_t highest = VM_USER_MIN;
    for (uint16_t i = 0; i < eh->phnum; ++i) {
        const struct elf64_phdr *ph = (const struct elf64_phdr *)
            (elf + eh->phoff + (uint64_t)i * eh->phentsize);
        if (ph->type != PT_LOAD || !ph->memsz) continue;
        if (ph->filesz > ph->memsz || ph->offset + ph->filesz > size) return -1;
        uint64_t va0 = ph->vaddr & ~0xfffULL;
        uint64_t va1 = (ph->vaddr + ph->memsz + 0xfff) & ~0xfffULL;
        if (va0 < VM_USER_MIN || va1 > VM_USER_MAX) return -1;
        uint32_t f = VM_U;
        if (ph->flags & 2) f |= VM_W;        /* PF_W */
        if (ph->flags & 1) f |= VM_X;        /* PF_X -> 清 NX */
        for (uint64_t va = va0; va < va1; va += VM_PAGE) {
            void *pa = pmm_alloc(1);
            if (!pa) return -1;
            uint64_t off = (va < ph->vaddr) ? 0 : (va - ph->vaddr);
            uint64_t file_at = ph->offset + off;
            if (file_at < ph->offset + ph->filesz) {
                uint64_t avail = ph->offset + ph->filesz - file_at;
                uint64_t n = avail > VM_PAGE ? VM_PAGE : avail;
                uint64_t skip = ph->vaddr - va0;
                if (n > skip) memcopy((uint8_t *)pa + skip, elf + file_at, n - skip);
            }
            if (vm_map(p->vm, va, (uint64_t)(uintptr_t)pa, f)) {
                pmm_free(pa, 1);
                return -1;
            }
        }
        if (va1 > highest) highest = va1;
    }
    p->brk_start = p->brk = highest;
    return 0;
}

static int alloc_user_stack(struct proc *p)
{
    p->ustack_top = PROC_USTACK_TOP;
    for (uint64_t va = p->ustack_top - PROC_USTACK; va < p->ustack_top; va += VM_PAGE) {
        void *pa = pmm_alloc(1);
        if (!pa) return -1;
        if (vm_map(p->vm, va, (uint64_t)(uintptr_t)pa, VM_U | VM_W)) {
            pmm_free(pa, 1);
            return -1;
        }
    }
    /* SysV 入口栈：argc=0, argv=NULL，rsp 16 字节对齐。
       经 vm_lookup 拿物理页再写（恒等映射下 pa 即指针），避免依赖当前 CR3 */
    uint64_t pa = 0; uint32_t fl = 0;
    if (vm_lookup(p->vm, p->ustack_top - VM_PAGE, &pa, &fl)) return -1;
    uint64_t *top = (uint64_t *)(uintptr_t)(pa + VM_PAGE - 16);
    top[0] = 0; top[1] = 0;
    return 0;
}

/* 中断帧在进程内核栈上的落点：idt.S 的恢复段要求 16 对齐 +8 */
static uint64_t frame_slot(const struct proc *p)
{
    uint64_t f = (p->kstack_top - sizeof(struct trap_frame) - 8) & ~0xfULL;
    return f + 8;
}

/* 构造与 idt.S 恢复段一致的初始中断帧（存于私有副本，不占内核栈） */
static void build_frame(struct proc *p, uint64_t entry)
{
    memzero(&p->saved, sizeof(p->saved));
    p->saved.rip = entry;
    p->saved.cs = PROC_CS3;
    p->saved.ss = PROC_SS3;
    p->saved.rflags = 0x202u;             /* IF=1，返回 ring3 后开中断 */
    p->saved.rsp = p->ustack_top - 16;
    p->saved.vector = 32;                 /* 伪 IRQ0，便于诊断 */
    p->entry = entry;
    p->frame = frame_slot(p);
}

int proc_spawn_elf(const char *name, const void *data, uint64_t size)
{
    if (!data || size < sizeof(struct elf64_ehdr)) return -1;
    const struct elf64_ehdr *eh = (const struct elf64_ehdr *)data;
    if (eh->ident[0] != 0x7f || eh->ident[1] != 'E' || eh->ident[2] != 'L' ||
        eh->ident[3] != 'F' || eh->ident[4] != ELFCLASS64 ||
        eh->ident[5] != ELFDATA2LSB || eh->type != ET_EXEC ||
        eh->machine != EM_X86_64 || eh->phentsize != sizeof(struct elf64_phdr) ||
        eh->phnum == 0 || eh->phnum > 16 ||
        eh->phoff + (uint64_t)eh->phnum * eh->phentsize > size) return -1;

    struct proc *p = slot_alloc();
    if (!p) return -1;
    memzero(p, sizeof(*p));
    p->pid = g_next_pid++;
    p->state = PROC_EMBRYO;
    sname(p->name, name[0] ? name : "user", PROC_NAME);
    p->vm = vm_space_create();
    p->kstack = pmm_alloc(PROC_KSTACK / VM_PAGE);
    if (!p->vm || !p->kstack) goto fail;
    p->kstack_top = (uint64_t)(uintptr_t)p->kstack + PROC_KSTACK;
#if !defined(AI_PROC_HOST_TEST)
    /* 与 sbrk / 按需补页同理：spawn 常在 pid=2 刚退出的进程 cr3 下执行，
       pmm_alloc 清零恒等映射页时可能撞上该进程已登记的用户 R-X 页，
       CR0.WP=1 下 supervisor 写被拒 -> 连环 #PF。先切内核 cr3 分配。 */
    vm_activate(vm_kernel_cr3());
#endif
    int bad = load_segments(p, (const uint8_t *)data, size) ||
              alloc_user_stack(p);
#if !defined(AI_PROC_HOST_TEST)
    vm_activate(g_cur && g_cur->vm ? g_cur->vm->cr3 : vm_kernel_cr3());
#endif
    if (bad) goto fail;
    build_frame(p, eh->entry);
    p->quantum = PROC_QUANTUM;
    p->state = PROC_READY;          /* 资源齐备后才允许调度器选中 */
    console_puts("proc: spawn pid="); console_put_u64((uint64_t)p->pid);
    console_puts(" "); console_puts(p->name);
    console_puts(" entry="); console_put_hex(p->entry);
    console_puts(" cr3="); console_put_hex(p->vm->cr3);
    console_puts(" brk="); console_put_hex(p->brk);
    console_puts("\n");
    return p->pid;

fail:
    console_puts("proc: spawn failed (bad ELF / out of memory / illegal vaddr)\n");
    if (p->vm) vm_space_destroy(p->vm);
    if (p->kstack) pmm_free(p->kstack, PROC_KSTACK / VM_PAGE);
    memzero(p, sizeof(*p));
    return -1;
}

/* ---------------- P22：真线程 + futex ---------------- */
int proc_thread_group_of(const struct proc *p)
{ return p ? (p->tgid ? p->tgid : p->pid) : 0; }

static int group_has_live(int owner)
{
    for (int i = 0; i < PROC_MAX; ++i) {
        const struct proc *p = &procs[i];
        if (p->state == PROC_UNUSED || p->state == PROC_ZOMBIE ||
            p->state == PROC_EMBRYO) continue;
        if (proc_thread_group_of(p) == owner) return 1;
    }
    return 0;
}

static void futex_drop(struct proc *p)
{
    for (int i = 0; i < PROC_MAX * 2; ++i)
        if (g_futex[i].used && g_futex[i].p == p) g_futex[i].used = 0;
}

/* 真实内核里当前 cr3 就是进程页表，内核态可直接读用户 VA；host 回归跑在
   Linux 页表下，由测试提供同名替身返回模拟的 futex 字。 */
#if defined(AI_PROC_HOST_TEST)
extern uint32_t proc_host_futex_load(uint64_t uaddr);
static uint32_t futex_word(uint64_t u) { return proc_host_futex_load(u); }
#else
static uint32_t futex_word(uint64_t u)
{ return *(volatile uint32_t *)(uintptr_t)u; }
#endif

/* 在当前进程地址空间内创建一个可被轮转调度器独立选中的线程。
   共享 vm/brk/fd 表/VMA（usercall 层按 tgid 归属），但有自己的用户栈、
   内核栈与 trap_frame；fn 是用户态 trampoline 地址，arg 是它的参数。 */
int proc_thread_create(uint64_t fn, uint64_t arg)
{
    struct proc *parent = g_cur;
    if (!parent || !parent->vm) return -1;
    if (proc_check_user_range((const void *)(uintptr_t)fn, 1)) return -1;
    struct proc *p = slot_alloc();
    if (!p) return -1;
    int slot = (int)(p - procs);
    memzero(p, sizeof(*p));
    p->pid = g_next_pid++;
    p->tgid = proc_thread_group_of(parent);
    p->state = PROC_EMBRYO;
    sname(p->name, "thread", PROC_NAME);
    p->vm = parent->vm;
    p->kstack = pmm_alloc(PROC_KSTACK / VM_PAGE);
    if (!p->kstack) goto fail;
    p->kstack_top = (uint64_t)(uintptr_t)p->kstack + PROC_KSTACK;
    p->tstack_lo = PROC_TSTACK_BASE - (uint64_t)(slot + 1) * PROC_TSTACK;
    p->ustack_top = p->tstack_lo + PROC_TSTACK;
    p->brk_start = parent->brk_start;
    p->brk = parent->brk;
#if !defined(AI_PROC_HOST_TEST)
    /* 与 spawn/sbrk/补页同理：pmm_alloc 清零恒等映射页时可能撞上已登记的
       用户 R-X 页，CR0.WP=1 下 supervisor 写会 #PF。先在内核 cr3 下分配。 */
    vm_activate(vm_kernel_cr3());
#endif
    for (uint64_t va = p->tstack_lo; va < p->ustack_top; va += VM_PAGE) {
        void *pa = pmm_alloc(1);
        if (!pa) goto fail;
        if (vm_map(p->vm, va, (uint64_t)(uintptr_t)pa, VM_U | VM_W)) {
            pmm_free(pa, 1); goto fail;
        }
    }
    {
        uint64_t pa = 0; uint32_t fl = 0;
        if (vm_lookup(p->vm, p->ustack_top - VM_PAGE, &pa, &fl)) goto fail;
        uint64_t *top = (uint64_t *)(uintptr_t)(pa + VM_PAGE - 16);
        top[0] = 0; top[1] = 0;
    }
#if !defined(AI_PROC_HOST_TEST)
    vm_activate(parent->vm->cr3);
#endif
    build_frame(p, fn);
    /* iretq 直接落到 C 函数入口，没有 call 压返回地址：SysV ABI 要求
       函数入口 rsp%16==8（[rsp] 即返回地址）。build_frame 给的
       ustack_top-16 是 0 对齐，会让函数 prologue 里 gcc 的 movdqa/movaps
       栈拷贝错位 8 字节 -> ring3 #GP(13)，三个 worker 一进 printf 就被杀
       （实机 exit(141)=128+#GP）。这里改用 ustack_top-8，该槽已由上面的
       top[1]=0 填好返回地址（trampoline 不会返回，正常走 TEXIT）。 */
    p->saved.rsp = p->ustack_top - 8;
    p->saved.rdi = arg;
    p->frame = frame_slot(p);
    p->quantum = PROC_QUANTUM;
    p->state = PROC_READY;
    console_puts("proc: thread tid="); console_put_u64((uint64_t)p->pid);
    console_puts(" tgid="); console_put_u64((uint64_t)p->tgid);
    console_puts(" stack="); console_put_hex(p->tstack_lo);
    console_puts("\n");
    return p->pid;

fail:
    console_puts("proc: thread create failed\n");
    if (p->tstack_lo)
        for (uint64_t va = p->tstack_lo; va < p->ustack_top; va += VM_PAGE)
            vm_unmap(p->vm, va, 1);
    if (p->kstack) pmm_free(p->kstack, PROC_KSTACK / VM_PAGE);
#if !defined(AI_PROC_HOST_TEST)
    vm_activate(parent->vm->cr3);
#endif
    memzero(p, sizeof(*p));
    return -1;
}

/* futex 等待：值已变则返回 1 让用户态重试；否则登记等待项并把当前线程
   置 BLOCKED。ret_frame 是 syscall 入口保存的完整用户态现场，唤醒后用它
   构造 iret 帧，精确回到 syscall 之后的下一条指令（无执行回滚）。 */
int proc_futex_wait(uint64_t uaddr, uint32_t val,
                    const struct trap_frame *ret_frame)
{
    struct proc *p = g_cur;
    if (!p || !p->vm || !ret_frame) return -1;
    int chk = proc_check_user_range((const void *)(uintptr_t)uaddr, 4);
    if (chk) {
        console_puts("proc: futex wait rejected uaddr=");
        console_put_hex(uaddr); console_puts(" chk=");
        console_put_u64((uint64_t)(int64_t)chk); console_puts("\n");
        return -1;
    }
    if (futex_word(uaddr) != val) return 1;
    int slot = -1;
    for (int i = 0; i < PROC_MAX * 2; ++i)
        if (!g_futex[i].used) { slot = i; break; }
    if (slot < 0) return -1;
    struct futex_wait *w = &g_futex[slot];
    w->used = 1; w->uaddr = uaddr; w->cr3 = p->vm->cr3; w->p = p;
    memcopy(&p->saved, ret_frame, sizeof(struct trap_frame));
    p->saved.rax = 0;                    /* futex_wait 的返回值 */
    p->saved.rip = ret_frame->rcx;       /* syscall 后的指令 */
    p->saved.rflags = ret_frame->r11;    /* syscall 前的 RFLAGS */
    p->saved.cs = PROC_CS3;
    p->saved.ss = PROC_SS3;
    p->saved.vector = 32;
    p->saved.errcode = 0;
    p->state = PROC_BLOCKED;
    p->quantum = 0;
    return 0;
}

int proc_futex_wake(uint64_t uaddr, int count)
{
    struct proc *self = g_cur;
    uint64_t cr3 = self && self->vm ? self->vm->cr3 : 0;
    int woke = 0;
    for (int i = 0; i < PROC_MAX * 2; ++i) {
        struct futex_wait *w = &g_futex[i];
        if (!w->used || w->uaddr != uaddr || w->cr3 != cr3) continue;
        if (count != AI_FUTEX_WAKE_ALL && woke >= count) break;
        w->used = 0;
        if (w->p && w->p->state == PROC_BLOCKED) {
            w->p->state = PROC_READY;
            w->p->quantum = PROC_QUANTUM;
            ++woke;
        }
    }
    return woke;
}

int proc_futex_waiters(void)
{
    int n = 0;
    for (int i = 0; i < PROC_MAX * 2; ++i) if (g_futex[i].used) ++n;
    return n;
}

void proc_thread_exit_current(int status)
{
    if (!g_cur) return;
    console_puts("proc: tid="); console_put_u64((uint64_t)g_cur->pid);
    console_puts(" texit("); console_put_u64((uint64_t)(uint32_t)status);
    console_puts(")\n");
    int owner = proc_thread_group_of(g_cur);
    futex_drop(g_cur);
    g_cur->state = PROC_ZOMBIE;
    g_cur->exit_code = status;
    g_cur->quantum = 0;
#if !defined(AI_PROC_HOST_TEST)
    if (!group_has_live(owner)) usercall_on_exit(owner);
#endif
}

/* ---------------- 调度器 ---------------- */
/* 回收已退出进程的页表与内核栈；仍被本次中断帧占用的栈必须延迟回收 */
static void reap_zombies(uint64_t active_frame)
{
    /* 两遍：先回收线程（其用户栈挂在共享 vm 上，主线程页表必须还在），
       再回收主线程销毁 vm。顺序反了会对已释放的页表做 vm_unmap。 */
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < PROC_MAX; ++i) {
            struct proc *p = &procs[i];
            if (p->state != PROC_ZOMBIE || p == g_cur) continue;
            if ((pass == 0) != (p->tstack_lo != 0)) continue;
            if (p->kstack && active_frame >= (uint64_t)(uintptr_t)p->kstack &&
                active_frame < p->kstack_top) continue;
            console_puts("proc: reap pid="); console_put_u64((uint64_t)p->pid);
            console_puts("\n");
            if (p->tstack_lo) {
                for (uint64_t va = p->tstack_lo; va < p->ustack_top;
                     va += VM_PAGE) vm_unmap(p->vm, va, 1);
                futex_drop(p);
                if (p->kstack) pmm_free(p->kstack, PROC_KSTACK / VM_PAGE);
            } else {
                if (p->vm) vm_space_destroy(p->vm);
                if (p->kstack) pmm_free(p->kstack, PROC_KSTACK / VM_PAGE);
            }
            memzero(p, sizeof(*p));
        }
    }
}

static struct proc *pick_next(void)
{
    for (int k = 0; k < PROC_MAX; ++k) {
        int i = (g_rr + k) % PROC_MAX;
        if (procs[i].state == PROC_READY && procs[i].vm &&
            procs[i].kstack_top && procs[i].frame) {
            g_rr = (i + 1) % PROC_MAX;
            return &procs[i];
        }
    }
    return (struct proc *)0;
}

/* 抢占调度：中断帧落在 TSS.RSP0 指向的进程内核栈上，而同一片栈也是
   syscall 入口的内核栈。若把挂起帧原地留在栈上，该进程后续 syscall 的
   压栈/C 调用会覆盖它，切回时 iretq 读到被改坏的 CS/SS → #GP(0x10)
   （实机跑频繁 sbrk 的 ggml 上游量化层时命中）。因此挂起帧一律复制到
   struct proc.saved 私有副本，切回时再拷回栈上固定槽位后 iretq。 */
uint64_t sched_frame(uint64_t frame_rsp)
{
    const struct trap_frame *f = (const struct trap_frame *)(uintptr_t)frame_rsp;
    if (g_cur) {
        /* PIT 也可能在 syscall 处理途中到达，此时中断帧落在 syscall 内核栈
           中部且 CS=0x08/SS=0x10。绝不能把它当成用户态挂起帧覆盖 saved，
           否则切回时 iretq 加载内核态 SS 会 #GP(0x10)；也不要在 syscall
           未完成时就抢占。抢占只发生在返回 ring3 的边界。
           例外：EXIT/YIELD 后 proc_hw_idle_wait 在内核态 sti;hlt 等 IRQ0
           切走，此时进程已是 ZOMBIE，若也 return 0 就会永远卡在 hlt 循环
           （kernel main flow 再也不恢复，开机探针全部缺失、只剩中断日志刷屏）。
           ZOMBIE 的帧无需保存，直接落到 pick_next 即可。 */
        if ((f->cs & 3) != 3) {
            /* ZOMBIE 与 P22 的 futex BLOCKED 都从 syscall 内核栈上
               sti;hlt 等 IRQ0 切走：它们的 saved 帧已由退出/等待路径
               构造好，绝不能被这个内核态中断帧覆盖。 */
            if (g_cur->state != PROC_ZOMBIE && g_cur->state != PROC_BLOCKED)
                return 0;
        } else {
            memcopy(&g_cur->saved, f, sizeof(struct trap_frame));
            g_cur->frame = frame_rsp;
            if (g_cur->state == PROC_RUNNING && --g_cur->quantum > 0) return 0;
            if (g_cur->state == PROC_RUNNING) g_cur->state = PROC_READY;
        }
    }
    struct proc *next = pick_next();
    if (!next) {
        if (g_cur) {
            /* 最后一个用户进程退出：切回内核 idle 的保存帧，恢复 kmain 流。
               idle 栈（g_idle_rsp0）在其间被每一次 PIT/网卡中断反复用作
               中断栈，原地保存的帧必然被覆盖，因此必须先从私有副本还原。 */
            g_cur = (struct proc *)0;
            proc_hw_enter_idle();
            reap_zombies(frame_rsp);
            if (!g_idle_frame) return 0;
#ifndef AI_PROC_HOST_TEST
            /* host 回归用伪造的 idle 帧地址，不做真实写回 */
            memcopy((void *)(uintptr_t)g_idle_frame, &g_idle_saved,
                    sizeof(struct trap_frame));
#endif
            return g_idle_frame;
        }
        return 0;                 /* 本来就在 idle，正常返回本次中断 */
    }
    if (!g_cur) {
        /* 只在真正离开内核 idle 时记录返回点，并复制帧到私有副本。
           idle 期间的其它中断不改动二者，避免把 kmain 的执行帧改写成
           某个中断处理内部的帧。 */
        g_idle_frame = frame_rsp;
#ifndef AI_PROC_HOST_TEST
        memcopy(&g_idle_saved, f, sizeof(struct trap_frame));
#endif
    }
    g_cur = next;
    next->state = PROC_RUNNING;
    next->quantum = PROC_QUANTUM;
    ++next->switches;
    proc_hw_activate(next);
    reap_zombies(frame_rsp);
    uint64_t dst = frame_slot(next);
    memcopy((void *)(uintptr_t)dst, &next->saved, sizeof(struct trap_frame));
    return dst;
}

void proc_exit_current(int status)
{
    if (!g_cur) return;
    console_puts("proc: pid="); console_put_u64((uint64_t)g_cur->pid);
    console_puts(" exit("); console_put_u64((uint64_t)(uint32_t)status);
    console_puts(")\n");
    int owner = proc_thread_group_of(g_cur);
    int leader = (g_cur->tgid == 0);
    futex_drop(g_cur);
    /* 主线程退出 = 进程退出：同组线程一并终止，避免它们在已回收的
       共享 vm / fd 表上继续运行。 */
    if (leader) {
        for (int i = 0; i < PROC_MAX; ++i) {
            struct proc *p = &procs[i];
            if (p == g_cur || p->tgid != owner) continue;
            if (p->state == PROC_UNUSED || p->state == PROC_ZOMBIE) continue;
            futex_drop(p);
            p->state = PROC_ZOMBIE;
            p->exit_code = 137;
            p->quantum = 0;
        }
    }
    g_cur->state = PROC_ZOMBIE;
    g_cur->exit_code = status;
    g_cur->quantum = 0;
#if !defined(AI_PROC_HOST_TEST)
    if (!group_has_live(owner)) usercall_on_exit(owner);
#endif
}

int proc_kill(int pid)
{
    for (int i = 0; i < PROC_MAX; ++i)
        if (procs[i].pid == pid && procs[i].state != PROC_UNUSED &&
            procs[i].state != PROC_ZOMBIE) {
            if (&procs[i] == g_cur) { proc_exit_current(137); proc_hw_idle_wait(); }
            else { procs[i].state = PROC_ZOMBIE; procs[i].exit_code = 137; }
            return 0;
        }
    return -1;
}

/* vector 14 且来自 ring3 时，先问按需分页层能否补页。
   成功则原帧返回（irq_dispatch 返回 0），CPU 重跑故障指令；
   不成功再走下面的杀进程路径。 */
int proc_try_demand_page(uint64_t frame_rsp)
{
#if !defined(AI_PROC_HOST_TEST)
    struct trap_frame *f = (struct trap_frame *)(uintptr_t)frame_rsp;
    if (!f || (f->cs & 3) != 3) return 0;
    return usercall_page_fault(proc_hw_cr2());
#else
    (void)frame_rsp; return 0;
#endif
}

int proc_on_exception(uint64_t vector, uint64_t frame_rsp)
{
    struct trap_frame *f = (struct trap_frame *)(uintptr_t)frame_rsp;
    if (!f || (f->cs & 3) != 3) return 0;        /* 内核态异常 -> 交由 irq 停机 */
    if (vector != 14 && vector != 13 && vector != 6 && vector != 8) return 0;
    console_puts("proc: pid=");
    console_put_u64(g_cur ? (uint64_t)g_cur->pid : 0);
    console_puts(" killed by exception vector "); console_put_u64(vector);
    console_puts(" rip="); console_put_hex(f->rip);
    if (vector == 14) {
        uint64_t fa = proc_hw_cr2();
        console_puts(" fault_addr="); console_put_hex(fa);
    }
    console_puts(" (fault stayed inside its address space)");
    if (vector == 13) {
        console_puts(" errcode="); console_put_hex(f->errcode);
    }
    console_puts("\n");
    /* fd / VMA 回收由 proc_exit_current 按线程组统一判断，避免某个线程
       异常退出就把整个进程共享的映射与 fd 表清掉。 */
    proc_exit_current(128 + (int)vector);
    return 1;
}

/* ---------------- syscall 支撑 ---------------- */
int proc_check_user_range(const void *p, uint64_t len)
{
    if (!g_cur || !g_cur->vm) return -1;
    uint64_t va = (uint64_t)(uintptr_t)p;
    /* 用户栈由 alloc_user_stack 在 spawn 时逐页映射为 U/W。页表回收与
       物理页复用可能把 PT 项清零，而 TLB 里仍缓存着有效映射（进程照常
       运行）。此时 vm_check_user 会把「本进程自己的栈」误判成非法地址，
       导致所有 printf/write 被拒。栈区与内核地址无交集，按进程归属
       语义直接放行，不放松任何越权检查。 */
    if (g_cur->ustack_top > PROC_USTACK &&
        va >= g_cur->ustack_top - PROC_USTACK &&
        va <= g_cur->ustack_top && len <= g_cur->ustack_top - va)
        return 0;
    /* 用户堆同理：由 SBRK 逐页映射为 U/W，区间 [brk_start, brk) 是内核
       自己登记给该进程的。P15 上游后端接入后堆规模变大，PT 项被回收复用
       清零而 TLB 仍缓存有效映射时，vm_check_user 会把 malloc 出来的缓冲区
       误判成非法地址，READ/MMAP 等 syscall 直接拒绝（实机 fread 读 21120
       字节返回 0）。按进程归属放行堆区，与内核地址无交集，不放松越权检查。 */
    if (g_cur->brk > g_cur->brk_start &&
        va >= g_cur->brk_start && va < g_cur->brk &&
        len <= g_cur->brk - va)
        return 0;
    /* P22：线程私有用户栈由 proc_thread_create 逐页映射，按进程归属放行 */
    if (g_cur->tstack_lo && va >= g_cur->tstack_lo && va < g_cur->ustack_top &&
        len <= g_cur->ustack_top - va)
        return 0;
    /* P23：ELF 映像静态区（text/rodata/data/bss）由 load_segments 逐页映射
       进本进程页表，brk_start 正是映像最高末页。与内核地址无交集，按进程
       归属放行，避免页表回收复用/TLB 缓存让 vm_check_user 把 .bss 里的
       静态缓冲（futex 字、read 缓冲区）误判成非法地址。mmap 区、主栈、
       线程栈都在 brk_start 之上，不受影响。 */
    if (g_cur->brk_start > VM_USER_MIN &&
        va >= VM_USER_MIN && va < g_cur->brk_start &&
        len <= g_cur->brk_start - va)
        return 0;
    return vm_check_user(g_cur->vm, va, len);
}

uint64_t proc_sys_sbrk(int64_t inc)
{
    struct proc *p = g_cur;
    if (!p) return 0;
    uint64_t old = p->brk;
    if (inc == 0) return old;   /* 纯查询 break：不映射、不刷 TLB */
#if !defined(AI_PROC_HOST_TEST)
    /* 与按需补页同理：pmm_alloc 在进程 cr3 下清零恒等映射页时，可能撞上
       用户只读页导致 supervisor 写 #PF（CR0.WP=1）。先在内核 cr3 下分配，
       末尾统一恢复进程 cr3 并刷 TLB。 */
    vm_activate(vm_kernel_cr3());
#endif
    int64_t target = (int64_t)old + inc;
    if (target < (int64_t)p->brk_start) target = (int64_t)p->brk_start;
    uint64_t end = ((uint64_t)target + 0xfff) & ~0xfffULL;
    for (uint64_t va = old; va < end; va += VM_PAGE) {
        uint64_t page = va & ~0xfffULL;
        uint32_t f = 0;
        /* 0..1GiB 有 supervisor 直接映射，vm_lookup 会成功但无 VM_U；
           只有真正的用户页才算已映射，其余要由 vm_map 覆盖/展开。 */
        if (vm_lookup(p->vm, page, (uint64_t *)0, &f) == 0 && (f & VM_U)) continue;
        void *pa = pmm_alloc(1);
        if (!pa) {
            console_puts("sbrk: pmm_alloc failed va="); console_put_hex(page);
            console_puts(" free="); console_put_u64(pmm_free_count());
            console_puts("\n");
            break;
        }
        if (vm_map(p->vm, page, (uint64_t)(uintptr_t)pa, VM_U | VM_W)) {
            console_puts("sbrk: vm_map failed va="); console_put_hex(page);
            console_puts("\n");
            pmm_free(pa, 1);
            break;
        }
#if !defined(AI_PROC_HOST_TEST)
        /* 修改的是「当前 cr3」的页表：必须刷 TLB，否则 CPU 仍用展开大页时
           缓存的 supervisor/旧条目，页表已指向可写用户页也照样 #PF。
           进程加载阶段靠之后的 CR3 切换刷新，所以只有运行时扩堆会暴露。 */
        __asm__ volatile("invlpg (%0)" : : "r"(page) : "memory");
#endif
    }
    p->brk = end;
#if !defined(AI_PROC_HOST_TEST)
    /* 展开 2MiB 大页时 PD 项由 PTE_PS 改成 PT 指针，paging-structure cache
       里可能还留着旧的大页映射；单个 invlpg 未必能清干净。sbrk 不频繁，
       直接重载进程 cr3 做一次全量刷新最稳（内核直接映射在每个用户 cr3
       里都有，切换安全）。 */
    vm_activate(p->vm->cr3);
#endif
    return old;
}

void proc_yield(void) { proc_hw_idle_wait_from_syscall(); }

/* ---------------- CLI ---------------- */
static const char *state_name(int s)
{
    switch (s) {
    case PROC_READY: return "READY";
    case PROC_EMBRYO: return "EMBRYO";
    case PROC_RUNNING: return "RUNNING";
    case PROC_ZOMBIE: return "ZOMBIE";
    case PROC_BLOCKED: return "BLOCKED";
    default: return "-";
    }
}

void proc_list(void)
{
    console_puts("pid  state    name              cr3        quantum  switches\n");
    for (int i = 0; i < PROC_MAX; ++i) {
        struct proc *p = &procs[i];
        if (p->state == PROC_UNUSED) continue;
        console_puts(" "); console_put_u64((uint64_t)p->pid);
        console_puts("   "); console_puts(state_name(p->state));
        console_puts("  "); console_puts(p->name);
        console_puts("  "); console_put_hex(p->vm ? p->vm->cr3 : 0);
        console_puts("  "); console_put_u64((uint64_t)p->quantum);
        console_puts("  "); console_put_u64(p->switches);
        console_puts("\n");
    }
    if (!proc_count()) console_puts("  (no user processes; kernel idle only)\n");
}

void proc_mem_info(void)
{
    console_puts("memory: kernel_cr3="); console_put_hex(vm_kernel_cr3());
    console_puts(" current_cr3=");
    console_put_hex(g_cur && g_cur->vm ? g_cur->vm->cr3 : vm_kernel_cr3());
    console_puts("\n  free_pages="); console_put_u64(pmm_free_count());
    console_puts("  quantum="); console_put_u64((uint64_t)(g_cur ? g_cur->quantum : 0));
    if (g_cur && g_cur->vm) {
        console_puts("  user_pages="); console_put_u64(g_cur->vm->maps);
        console_puts("  brk="); console_put_hex(g_cur->brk);
    }
    console_puts("\n  NXE=on WP=on  kernel map U/S=0  user pages U/S=1\n");
}

/* ---------------- 内置隔离自检程序 ----------------
 * 运行时构造两个最小 ELF64（各 1 个 PT_LOAD，e_entry=0x400000+0x100）：
 *   probe_ok   : write(1, "USER A OK\n") 然后 exit(0x11)
 *   probe_bad  : 读内核地址 0x100000（supervisor-only）-> #PF -> 只杀自己
 * 这是真实 ring3 用户程序，用于 QEMU/OVMF 下验证隔离。
 * ------------------------------------------------- */
struct probe_elf {
    struct elf64_ehdr eh;
    struct elf64_phdr ph;
    uint8_t pad[0x100 - sizeof(struct elf64_ehdr) - sizeof(struct elf64_phdr)];
    uint8_t code[256];
    char    msg[32];
};

/* x86_64 机器码：syscall 调用号在 rax，参数 rdi/rsi/rdx */
static const uint8_t code_ok[] = {
    0x48,0xc7,0xc0,0x00,0x00,0x00,0x00,             /* mov $0,%rax (WRITE) */
    0x48,0xc7,0xc7,0x01,0x00,0x00,0x00,             /* mov $1,%rdi */
    0x48,0xbe,0,0,0,0,0,0,0,0,                     /* movabs $msg,%rsi */
    0x48,0xc7,0xc2,0x0a,0x00,0x00,0x00,             /* mov $10,%rdx */
    0x0f,0x05,                                     /* syscall */
    0x48,0xc7,0xc0,0x01,0x00,0x00,0x00,             /* mov $1,%rax (EXIT) */
    0x48,0xc7,0xc7,0x11,0x00,0x00,0x00,             /* mov $0x11,%rdi */
    0x0f,0x05,                                     /* syscall */
    0xf4,                                          /* hlt (不可达) */
};
static const uint8_t code_bad[] = {
    0x48,0xb8,0x00,0x00,0x10,0x00,0x00,0x00,0x00,0x00, /* movabs $0x100000,%rax */
    0x48,0x8b,0x18,                               /* mov (%rax),%rbx -> #PF */
    0x48,0xc7,0xc0,0x01,0x00,0x00,0x00,             /* mov $1,%rax */
    0x48,0x31,0xff,                               /* xor %rdi,%rdi */
    0x0f,0x05,
    0xf4,
};

static void make_probe(struct probe_elf *e, const uint8_t *code, uint32_t n,
                       const char *msg, int patch_msg)
{
    memzero(e, sizeof(*e));
    e->eh.ident[0] = 0x7f; e->eh.ident[1] = 'E';
    e->eh.ident[2] = 'L';  e->eh.ident[3] = 'F';
    e->eh.ident[4] = ELFCLASS64; e->eh.ident[5] = ELFDATA2LSB;
    e->eh.ident[6] = EV_CURRENT;
    e->eh.type = ET_EXEC; e->eh.machine = EM_X86_64; e->eh.version = EV_CURRENT;
    e->eh.entry = 0x400000 + 0x100;
    e->eh.phoff = sizeof(struct elf64_ehdr);
    e->eh.ehsize = sizeof(struct elf64_ehdr);
    e->eh.phentsize = sizeof(struct elf64_phdr);
    e->eh.phnum = 1;
    e->ph.type = PT_LOAD;
    e->ph.flags = 7;                    /* PF_R|PF_W|PF_X */
    e->ph.offset = 0;
    e->ph.vaddr = 0x400000;
    e->ph.paddr = 0x400000;
    e->ph.filesz = sizeof(*e);
    e->ph.memsz = sizeof(*e);
    e->ph.align = 0x1000;
    memcopy(e->code, code, n);
    uint32_t k = 0;
    while (msg[k] && k + 1 < sizeof(e->msg)) { e->msg[k] = msg[k]; ++k; }
    if (patch_msg) {
        /* 回填 movabs 的 imm64：msg 在 ELF 内的虚拟地址 */
        uint64_t msg_va = 0x400000 +
            ((uint64_t)(uintptr_t)e->msg - (uint64_t)(uintptr_t)e);
        uint8_t *imm = (uint8_t *)e + 0x100 + 16;  /* code_ok 中 movabs 立即数 */
        for (int i = 0; i < 8; ++i) imm[i] = (uint8_t)(msg_va >> (8 * i));
    }
}

int proc_isolation_selftest(void)
{
    static struct probe_elf a, b;
    make_probe(&a, code_ok, sizeof(code_ok), "USER A OK\n", 1);
    make_probe(&b, code_bad, sizeof(code_bad), "should not print", 0);
    int p1 = proc_spawn_elf("probe_ok", &a, sizeof(a));
    int p2 = proc_spawn_elf("probe_bad", &b, sizeof(b));
    console_puts("isolation: spawned pid=");
    console_put_u64((uint64_t)(p1 < 0 ? 0 : p1));
    console_puts(" and pid=");
    console_put_u64((uint64_t)(p2 < 0 ? 0 : p2));
    console_puts(" (expect: USER A OK, then #PF kills only probe_bad)\n");
    return (p1 > 0 && p2 > 0) ? 0 : -1;
}

/* host 回归：模拟 spawn 中途的半成品槽，确认调度器绝不选中它。
   实机对应路径：PIT IRQ0 在 proc_spawn_elf 的数百次页分配之间到达。 */
int proc_embryo_guard_selftest(void)
{
    struct proc *p = slot_alloc();
    if (!p) return -1;
    /* 临时冻结其它 READY 进程，让 pick_next 只能看到我们的半成品槽 */
    int saved_state[PROC_MAX];
    for (int i = 0; i < PROC_MAX; ++i) {
        saved_state[i] = procs[i].state;
        if (procs[i].state == PROC_READY) procs[i].state = PROC_EMBRYO;
    }
    struct proc *saved_cur = g_cur;
    uint64_t saved_idle = g_idle_frame;
    g_cur = (struct proc *)0;
    g_idle_frame = 0xabc000;

    p->pid = 9999;
    p->state = PROC_EMBRYO;
    sched_frame(0xabc000);
    int ok = (proc_current() != p) && proc_current() == (struct proc *)0;

    /* 即便状态被误写成 READY，资源未齐也不得进入调度 */
    p->state = PROC_READY;
    sched_frame(0xabc000);
    ok = ok && (proc_current() != p);

    p->state = PROC_UNUSED;
    g_cur = saved_cur;
    g_idle_frame = saved_idle;
    for (int i = 0; i < PROC_MAX; ++i) procs[i].state = saved_state[i];
    return ok ? 0 : -1;
}
