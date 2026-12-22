/* AI OS 真线程 + futex 内核回归（make test-thread）
 * 直接编译真实内核 vm.c / proc.c（AI_PROC_HOST_TEST），用 host 桩替换特权
 * 操作与物理页分配，验证：线程创建/共享页表/私有栈、futex 等待队列与
 * 唤醒恢复帧、BLOCKED 调度切走、线程退出与主线程组回收。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <ai/boot_info.h>
#include <ai/elf64.h>
#include <ai/syscall.h>
#include "vm.h"
#include "proc.h"
#include "pmm.h"
#include "console.h"

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

/* ---------------- host 桩 ---------------- */
static uint32_t g_futex_word;
static uint64_t last_cr3;
uint32_t proc_host_futex_load(uint64_t uaddr) { (void)uaddr; return g_futex_word; }

void console_puts(const char *s) { (void)s; }
void console_putc(char c) { (void)c; }
void console_put_hex(uint64_t v) { (void)v; }
void console_put_u64(uint64_t v) { (void)v; }
void console_serial_write(const char *s, uint64_t n) { (void)s; (void)n; }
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
uint64_t pmm_free_count(void) { return 100000; }
void pmm_init(const struct ai_boot_info *bi) { (void)bi; }
void vm_hw_write_cr3(uint64_t cr3) { last_cr3 = cr3; }
void vm_hw_enable_nxe_wp(void) { }
int vm_hw_has_1gb_pages(void) { return 1; }
uint64_t proc_hw_cr2(void) { return 0; }
void proc_hw_kernel_init(void) { }
void proc_hw_enable_simd(void) { }
uint64_t proc_hw_xcr0(void) { return 0; }
void proc_hw_activate(const struct proc *p) { last_cr3 = p->vm->cr3; }
void proc_hw_enter_idle(void) { }
void proc_hw_idle_wait(void) { }
void proc_hw_idle_wait_from_syscall(void) { }

/* ---------------- 最小 ELF64 ---------------- */
struct mini_elf {
    struct elf64_ehdr eh;
    struct elf64_phdr ph;
    uint8_t body[0x1000 - sizeof(struct elf64_ehdr) - sizeof(struct elf64_phdr)];
    uint8_t page2[0x1000];
};
static void make_elf(struct mini_elf *e)
{
    memset(e, 0, sizeof(*e));
    e->eh.ident[0] = 0x7f; e->eh.ident[1] = 'E'; e->eh.ident[2] = 'L';
    e->eh.ident[3] = 'F';  e->eh.ident[4] = ELFCLASS64; e->eh.ident[5] = ELFDATA2LSB;
    e->eh.ident[6] = EV_CURRENT;
    e->eh.type = ET_EXEC; e->eh.machine = EM_X86_64; e->eh.version = EV_CURRENT;
    e->eh.entry = 0x400000;
    e->eh.phoff = sizeof(struct elf64_ehdr);
    e->eh.ehsize = sizeof(struct elf64_ehdr);
    e->eh.phentsize = sizeof(struct elf64_phdr);
    e->eh.phnum = 1;
    e->ph.type = PT_LOAD;
    e->ph.flags = 5;                 /* PF_R | PF_X */
    e->ph.offset = 0; e->ph.vaddr = 0x400000; e->ph.paddr = 0x400000;
    e->ph.filesz = sizeof(*e); e->ph.memsz = sizeof(*e);
    e->ph.align = 0x1000;
}

static struct trap_frame user_frame(void)
{
    struct trap_frame f;
    memset(&f, 0, sizeof(f));
    f.cs = PROC_CS3; f.ss = PROC_SS3; f.rflags = 0x202;
    f.rip = 0x400000; f.rsp = 0x0fffe000; f.vector = 32;
    return f;
}

int main(void)
{
    struct ai_boot_info bi;
    memset(&bi, 0, sizeof(bi));
    bi.kernel_phys_start = 0x100000;
    bi.kernel_phys_end   = 0x140000;
    proc_init(&bi);

    struct mini_elf e; make_elf(&e);
    int pid = proc_spawn_elf("main", &e, sizeof(e));
    CHECK(pid > 0, "spawn main process");

    struct trap_frame f = user_frame();
    CHECK(sched_frame((uint64_t)(uintptr_t)&f) != 0, "scheduler enters main process");
    struct proc *leader = proc_current();
    CHECK(leader && leader->pid == pid && leader->state == PROC_RUNNING,
          "main process is current and RUNNING");
    CHECK(proc_thread_group_of(leader) == pid && leader->tgid == 0,
          "main process is its own thread group");
    struct vm_space *shared_vm = leader->vm;

    /* ---- 真线程创建 ---- */
    int t1 = proc_thread_create(0x400000, 0x1111);
    int t2 = proc_thread_create(0x400000, 0x2222);
    CHECK(t1 > pid && t2 > t1, "two threads get distinct tids");
    CHECK(proc_futex_waiters() == 0, "no futex waiters initially");

    /* 轮转切到第一个线程，检查共享/私有资源 */
    for (int i = 0; i < 16 && proc_current()->pid != t1; ++i) {
        struct trap_frame uf = user_frame();
        sched_frame((uint64_t)(uintptr_t)&uf);
    }
    struct proc *thr = proc_current();
    CHECK(thr->pid == t1, "scheduler picks the new thread");
    CHECK(thr->tgid == pid && proc_thread_group_of(thr) == pid,
          "thread belongs to the main thread group");
    CHECK(thr->vm == shared_vm, "thread shares the vm_space / page table");
    CHECK(thr->kstack != leader->kstack && thr->ustack_top != leader->ustack_top,
          "thread has private kernel stack and user stack");
    CHECK(thr->brk_start == leader->brk_start,
          "thread shares the heap brk range");
    {
        uint64_t pa = 0; uint32_t fl = 0;
        CHECK(vm_lookup(thr->vm, thr->tstack_lo, &pa, &fl) == 0 &&
              (fl & VM_U) && (fl & VM_W),
              "thread stack pages are mapped U/W in the shared vm");
        CHECK(proc_check_user_range((const void *)(uintptr_t)thr->tstack_lo, 16) == 0,
              "thread stack passes user-pointer validation");
    }
    CHECK(thr->saved.rip == 0x400000 && thr->saved.rdi == 0x1111,
          "initial thread frame carries entry and argument");
    CHECK(thr->saved.rsp == thr->ustack_top - 8 &&
          (thr->saved.rsp & 15u) == 8,
          "thread entry rsp keeps SysV 16-byte alignment (no ring3 #GP)");

    /* ---- P23：ELF 映像静态区按进程归属放行 ---- */
    CHECK(leader->brk_start > VM_USER_MIN &&
          proc_check_user_range((const void *)(uintptr_t)VM_USER_MIN, 64) == 0,
          "ELF image (.text/.bss) passes user-pointer validation by ownership");
    CHECK(proc_check_user_range((const void *)(uintptr_t)(leader->brk_start - 1), 8) == -1,
          "range crossing past the image end is still rejected");

    /* ---- futex 值已变：不睡 ---- */
    struct trap_frame rf;
    memset(&rf, 0, sizeof(rf));
    rf.rax = AI_SYS_FUTEX; rf.rcx = 0x400123; rf.r11 = 0x202;
    rf.rsp = 0x0e000000 - 16; rf.rbx = 0xbeef;
    g_futex_word = 9;
    int rc = proc_futex_wait(0x400000, 5, &rf);
    CHECK(rc == 1 && proc_futex_waiters() == 0 && thr->state == PROC_RUNNING,
          "futex value changed -> EAGAIN, no sleep");

    /* ---- futex 真等待：构造唤醒恢复帧 ---- */
    g_futex_word = 5;
    rc = proc_futex_wait(0x400000, 5, &rf);
    CHECK(rc == 0 && proc_futex_waiters() == 1, "futex wait registers a waiter");
    CHECK(thr->state == PROC_BLOCKED, "waiting thread is BLOCKED");
    CHECK(thr->saved.rip == rf.rcx && thr->saved.rsp == rf.rsp &&
          thr->saved.rax == 0 && thr->saved.rbx == rf.rbx &&
          thr->saved.cs == PROC_CS3 && thr->saved.ss == PROC_SS3 &&
          thr->saved.rflags == rf.r11,
          "futex resume frame returns after syscall with full user context");

    /* BLOCKED 线程从 syscall 内核栈上的 IRQ0 帧切走 */
    struct trap_frame kf;
    memset(&kf, 0, sizeof(kf));
    kf.cs = 0x08; kf.ss = 0x10; kf.rip = 0x100000;
    CHECK(sched_frame((uint64_t)(uintptr_t)&kf) != 0 &&
          proc_current() != thr && proc_current()->state == PROC_RUNNING,
          "BLOCKED thread is switched out on inner-kernel IRQ0 frame");

    /* ---- 唤醒 ---- */
    int woke = proc_futex_wake(0x400000, AI_FUTEX_WAKE_ALL);
    CHECK(woke == 1 && proc_futex_waiters() == 0,
          "futex wake drains the wait queue");
    CHECK(thr->state == PROC_READY && thr->quantum == PROC_QUANTUM,
          "woken thread is READY again");

    /* 不同 uaddr 不会误唤醒 */
    struct trap_frame uf = user_frame();
    sched_frame((uint64_t)(uintptr_t)&uf);
    struct proc *cur = proc_current();
    g_futex_word = 5;
    CHECK(proc_futex_wait(0x401000, 5, &rf) == 0, "second futex word waits");
    CHECK(proc_futex_wake(0x400000, AI_FUTEX_WAKE_ALL) == 0 &&
          proc_futex_waiters() == 1,
          "wake on another futex word does not touch this waiter");
    CHECK(proc_futex_wake(0x401000, 1) == 1 &&
          proc_futex_waiters() == 0,
          "wake with count=1 wakes exactly one waiter");

    /* ---- 线程退出与进程组回收 ---- */
    proc_thread_exit_current(0);
    CHECK(cur->state == PROC_ZOMBIE, "thread exit only kills that thread");
    CHECK(proc_futex_waiters() == 0, "thread exit drops stale futex entries");

    /* 切回主线程，主线程退出时同组线程一并终止 */
    for (int i = 0; i < 16 && proc_current() != leader; ++i) {
        struct trap_frame u = user_frame();
        uint64_t r = sched_frame((uint64_t)(uintptr_t)&u);
        if (!r) break;
    }
    CHECK(proc_current() == leader, "scheduler returns to the main thread");
    proc_exit_current(0);
    CHECK(leader->state == PROC_ZOMBIE && thr->state == PROC_ZOMBIE,
          "main thread exit terminates the whole thread group");

    printf("thread/futex kernel: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
