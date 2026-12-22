/* AI OS 进程隔离集成测试（make test-proc）
 * 直接编译真实内核 vm.c / proc.c，用 host 桩替换特权操作与物理页分配，
 * 验证页表权限位、地址空间独立性、ELF 段加载、W^X、调度轮转、异常隔离。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <ai/boot_info.h>
#include <ai/elf64.h>
#include "vm.h"
#include "proc.h"
#include "pmm.h"
#include "console.h"

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

/* ---------------- host 桩 ---------------- */
static uint64_t last_cr3, n_activate, n_idle;
static uint64_t last_activate_cr3;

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
void pmm_free(void *p, uint64_t pages)
{ if (p) munmap(p, pages * 4096); }
uint64_t pmm_free_count(void) { return 100000; }
/* proc_init 会在 vm_init 前调 pmm_init 建位图；host 测试的页分配器是
   mmap 桩，无需从 UEFI 映射建位图，这里给空实现即可。 */
void pmm_init(const struct ai_boot_info *bi) { (void)bi; }

void vm_hw_write_cr3(uint64_t cr3) { last_cr3 = cr3; }
void vm_hw_enable_nxe_wp(void) { }
int vm_hw_has_1gb_pages(void) { return 1; }
uint64_t proc_hw_cr2(void) { return 0x100000; }
void proc_hw_kernel_init(void) { }
void proc_hw_enable_simd(void) { }
uint64_t proc_hw_xcr0(void) { return 0; }
void proc_hw_activate(const struct proc *p)
{ ++n_activate; last_activate_cr3 = p->vm->cr3; last_cr3 = p->vm->cr3; }
void proc_hw_enter_idle(void) { ++n_idle; last_cr3 = vm_kernel_cr3(); }
void proc_hw_idle_wait(void) { }
void proc_hw_idle_wait_from_syscall(void) { }
/* P22：host 回归下 futex 字的替身（test_thread.c 提供可变的模拟值） */
uint32_t proc_host_futex_load(uint64_t uaddr) { (void)uaddr; return 0; }

/* ---------------- 最小 ELF64 ---------------- */
struct mini_elf {
    struct elf64_ehdr eh;
    struct elf64_phdr ph;
    uint8_t body[0x1000 - sizeof(struct elf64_ehdr) - sizeof(struct elf64_phdr)];
    uint8_t page2[0x1000];
};

static void make_elf(struct mini_elf *e, uint32_t flags)
{
    memset(e, 0, sizeof(*e));
    e->eh.ident[0] = 0x7f; e->eh.ident[1] = 'E';
    e->eh.ident[2] = 'L';  e->eh.ident[3] = 'F';
    e->eh.ident[4] = ELFCLASS64; e->eh.ident[5] = ELFDATA2LSB;
    e->eh.ident[6] = EV_CURRENT;
    e->eh.type = ET_EXEC; e->eh.machine = EM_X86_64; e->eh.version = EV_CURRENT;
    e->eh.entry = 0x400000 + 0x1000;
    e->eh.phoff = sizeof(struct elf64_ehdr);
    e->eh.ehsize = sizeof(struct elf64_ehdr);
    e->eh.phentsize = sizeof(struct elf64_phdr);
    e->eh.phnum = 1;
    e->ph.type = PT_LOAD;
    e->ph.flags = flags;            /* PF_R|PF_W|PF_X 位 */
    e->ph.offset = 0;
    e->ph.vaddr = 0x400000;
    e->ph.paddr = 0x400000;
    e->ph.filesz = sizeof(*e);
    e->ph.memsz = sizeof(*e);
    e->ph.align = 0x1000;
    memcpy(e->page2, "AIUSERELF_PAYLOAD", 18);
}

int main(void)
{
    struct ai_boot_info bi;
    memset(&bi, 0, sizeof(bi));
    bi.kernel_phys_start = 0x100000;
    bi.kernel_phys_end   = 0x140000;
    proc_init(&bi);

    CHECK(vm_kernel_cr3() != 0, "kernel PML4 built and CR3 switched");
    uint64_t *kpml4 = (uint64_t *)(uintptr_t)vm_kernel_cr3();
    CHECK((kpml4[0] & PTE_P) && (kpml4[0] & PTE_U) && !(kpml4[0] & PTE_NX),
          "PML4[0] intermediate entry leaves U/W/NX open for leaves");

    /* ---- 两份独立地址空间 ---- */
    struct vm_space *s1 = vm_space_create();
    struct vm_space *s2 = vm_space_create();
    CHECK(s1 && s2 && s1->cr3 != s2->cr3, "two processes get distinct CR3/PML4");

    uint64_t pa1 = 0, pa2 = 0;
    uint32_t f1 = 0, f2 = 0;
    CHECK(vm_lookup(s1, 0x100000, &pa1, &f1) == 0 &&
          vm_lookup(s2, 0x100000, &pa2, &f2) == 0 &&
          pa1 == 0x100000 && pa2 == 0x100000 && !(f1 & VM_U) && !(f2 & VM_U),
          "kernel image identical in both spaces but supervisor-only");
    CHECK(vm_lookup(s1, 0x40000000, &pa1, &f1) == 0 && !(f1 & VM_U) &&
          !(f1 & VM_X), "kernel 1GiB direct map is U/S=0 and NX=1");
    CHECK(vm_lookup(s1, 0x100000, &pa1, &f1) == 0 && (f1 & VM_X),
          "kernel code huge page is executable");
    uint64_t *kpd = (uint64_t *)(uintptr_t)
        (((uint64_t *)(uintptr_t)(kpml4[0] & PTE_ADDR))[0] & PTE_ADDR);
    CHECK((kpd[128] & PTE_PS) && (kpd[128] & PTE_NX),
          "non-code kernel huge page is NX=1 (W^X)");
    /* 用户 VA 区间现在预置了 supervisor-only 的 2MiB 直接映射（供中断栈用），
       vm_lookup 会成功，但必须不带 VM_U，即用户态不可访问。 */
    CHECK(vm_lookup(s1, 0x400000, &pa1, &f1) == 0 && !(f1 & VM_U) &&
          vm_lookup(s2, 0x400000, &pa2, &f2) == 0 && !(f2 & VM_U) &&
          vm_check_user(s1, 0x400000, 4096) != 0,
          "user VA 0x400000 mapped supervisor-only until loaded");

    /* ---- 用户页映射与权限 ---- */
    void *physA = pmm_alloc(1), *physB = pmm_alloc(1);
    CHECK(vm_map(s1, 0x400000, (uint64_t)(uintptr_t)physA, VM_U | VM_W) == 0 &&
          vm_map(s2, 0x400000, (uint64_t)(uintptr_t)physB, VM_U) == 0,
          "map 4KiB user pages at the same VA in two spaces");
    CHECK(vm_lookup(s1, 0x400000, &pa1, &f1) == 0 &&
          vm_lookup(s2, 0x400000, &pa2, &f2) == 0 &&
          pa1 == (uint64_t)(uintptr_t)physA &&
          pa2 == (uint64_t)(uintptr_t)physB && pa1 != pa2,
          "same VA maps to different physical pages (real isolation)");
    CHECK((f1 & VM_U) && (f1 & VM_W) && !(f1 & VM_X) &&
          (f2 & VM_U) && !(f2 & VM_W) && !(f2 & VM_X),
          "leaf flags honour RW/NX (user data pages not executable)");
    uint64_t *s1pd = (uint64_t *)(uintptr_t)(((uint64_t *)(uintptr_t)
        (((uint64_t *)(uintptr_t)s1->cr3)[0] & PTE_ADDR))[0] & PTE_ADDR);
    CHECK((s1pd[2] & PTE_U) && !(s1pd[2] & PTE_NX) && !(s1pd[2] & PTE_PS),
          "intermediate PD entry does not block leaf permissions");

    CHECK(vm_check_user(s1, 0x400000, 4096) == 0, "check_user accepts mapped user page");
    CHECK(vm_check_user(s1, 0x400000, 8192) != 0, "check_user rejects crossing into unmapped page");
    CHECK(vm_check_user(s1, 0x100000, 16) != 0, "check_user rejects kernel address");
    CHECK(vm_check_user(s2, 0x400000, 4096) == 0 &&
          vm_check_user(s2, 0x401000, 1) != 0, "check_user is per-address-space");
    CHECK(vm_map(s1, 0x100000, 0x900000, VM_U) != 0 &&
          vm_map(s1, 0x50000000, 0x900000, VM_U) != 0,
          "vm_map refuses kernel area and out-of-range VA");
    CHECK(vm_unmap(s1, 0x400000, 0) == 0 &&
          vm_lookup(s1, 0x400000, &pa1, &f1) != 0 &&
          vm_lookup(s2, 0x400000, &pa2, &f2) == 0,
          "unmap in one space does not affect the other");
    vm_space_destroy(s1);
    vm_space_destroy(s2);
    pmm_free(physA, 1);      /* s1 中已 unmap；s2 的 physB 由 vm_space_destroy 释放 */

    /* ---- ELF 加载 ---- */
    static struct mini_elf elf;
    make_elf(&elf, 5 /* PF_R|PF_X，无 W */);
    int pid1 = proc_spawn_elf("test_rx", &elf, sizeof(elf));
    CHECK(pid1 > 0 && proc_count() == 1, "ELF64 user program spawned as a process");
    uint64_t idle_frame = 0xabc000;
    uint64_t r = sched_frame(idle_frame);
    struct proc *p = proc_current();
    CHECK(p && p->pid == pid1 && r == p->frame, "scheduler enters user process from idle");
    CHECK(last_activate_cr3 == p->vm->cr3 && last_cr3 == p->vm->cr3,
          "context switch activates the process CR3");
    CHECK((p->frame & 0xf) == 8, "trap frame has correct SysV stack alignment");
    struct trap_frame *tf = (struct trap_frame *)(uintptr_t)p->frame;
    CHECK(tf->cs == PROC_CS3 && tf->ss == PROC_SS3 && (tf->rflags & 0x200) &&
          tf->rip == 0x401000 && tf->rsp == PROC_USTACK_TOP - 16,
          "ring3 iret frame: CS/SS/RFLAGS.IF/entry/user stack");
    uint64_t pa = 0; uint32_t fl = 0;
    CHECK(vm_lookup(p->vm, 0x401000, &pa, &fl) == 0 &&
          (fl & VM_U) && (fl & VM_X) && !(fl & VM_W) &&
          !memcmp((void *)(uintptr_t)pa, "AIUSERELF_PAYLOAD", 18),
          "ELF segment copied to private physical page, RX (not writable)");
    CHECK(vm_lookup(p->vm, 0x400000, &pa, &fl) == 0 && (fl & VM_X),
          "ELF entry/header page executable");
    CHECK(vm_lookup(p->vm, PROC_USTACK_TOP - 4096, &pa, &fl) == 0 &&
          (fl & VM_U) && (fl & VM_W) && !(fl & VM_X),
          "user stack is U/S=1, RW, NX=1");
    uint64_t stack_pa = 0; uint32_t stack_fl = 0;
    CHECK(vm_lookup(p->vm, PROC_USTACK_TOP - 4096, &stack_pa, &stack_fl) == 0 &&
          *(uint64_t *)(uintptr_t)(stack_pa + 4096 - 16) == 0,
          "user stack argc=0");
    CHECK(proc_check_user_range((const void *)0x401000, 18) == 0 &&
          proc_check_user_range((const void *)0x100000, 4) != 0,
          "syscall pointer validation accepts own pages, rejects kernel pages");
    CHECK(vm_lookup(p->vm, 0x100000, &pa, &fl) == 0 && !(fl & VM_U),
          "kernel remains mapped but supervisor-only in process space");

    /* ---- sbrk 堆扩展 ---- */
    uint64_t oldbrk = proc_sys_sbrk(8192);
    CHECK(oldbrk == p->brk_start && p->brk == oldbrk + 8192,
          "sbrk extends the process break by two pages");
    CHECK(vm_lookup(p->vm, oldbrk, &pa, &fl) == 0 &&
          vm_lookup(p->vm, oldbrk + 4096, &pa, &fl) == 0 &&
          (fl & VM_U) && (fl & VM_W) && !(fl & VM_X),
          "heap pages are user RW and non-executable");
    CHECK(proc_check_user_range((const void *)oldbrk, 8192) == 0,
          "new heap passes user pointer check");

    /* ---- 抢占式轮转 ---- */
    static struct mini_elf elf2, elf3;
    make_elf(&elf2, 7); make_elf(&elf3, 5);
    int pid2 = proc_spawn_elf("p2", &elf2, sizeof(elf2));
    int pid3 = proc_spawn_elf("p3", &elf3, sizeof(elf3));
    CHECK(proc_count() == 3, "three runnable processes");
    int expected[3] = {pid2, pid3, pid1};
    int order_ok = 1;
    uint64_t fr = p->frame;
    for (int i = 0; i < 3; ++i) {
        CHECK(sched_frame(fr) == 0, "same process keeps CPU within quantum");
        CHECK(sched_frame(fr) == 0, "quantum not exhausted yet");
        CHECK(sched_frame(fr) == 0, "quantum not exhausted yet");
        CHECK(sched_frame(fr) == 0, "quantum not exhausted yet");
        r = sched_frame(fr);
        struct proc *q = proc_current();
        CHECK(q && r == q->frame && q->pid != pid1 + i * 1000,
              "preemption switches after 5 ticks to a saved trap frame");
        if (!q || q->pid != expected[i]) order_ok = 0;
        fr = q->frame;
        CHECK((q->switches >= 1), "switch counter incremented");
    }
    CHECK(order_ok, "round-robin visits three processes in order");

    /* ---- 异常隔离：ring3 异常只杀自己 ---- */
    struct trap_frame bad;
    memset(&bad, 0, sizeof(bad));
    bad.cs = PROC_CS3; bad.rip = 0x401000;
    struct proc *victim = proc_current();
    CHECK(proc_on_exception(14, (uint64_t)(uintptr_t)&bad) == 1 &&
          victim->state == PROC_ZOMBIE,
          "user #PF kills only the faulting process");
    CHECK(sched_frame(fr) != 0 && proc_current() &&
          proc_current()->state == PROC_RUNNING,
          "scheduler continues with a healthy process after the fault");
    bad.cs = 0x08;
    CHECK(proc_on_exception(14, (uint64_t)(uintptr_t)&bad) == 0,
          "kernel-mode exception is not swallowed as a user fault");

    /* ---- kill / exit / 回到 idle ---- */
    struct proc *alive = proc_current();
    CHECK(proc_kill(alive->pid) == 0 && alive->state == PROC_ZOMBIE,
          "kill on running process marks it for termination");
    proc_exit_current(0x11);
    CHECK(sched_frame(fr) == idle_frame || proc_current() != alive,
          "scheduler leaves dead processes");
    /* 清掉剩余进程，验证最终回到内核 idle 帧 */
    int guard = 0;
    while (proc_current() && guard++ < 20) {
        proc_exit_current(0);
        uint64_t x = sched_frame(fr);
        if (x == idle_frame) break;
        fr = x;
    }
    CHECK(proc_current() == NULL && n_idle > 0 && last_cr3 == vm_kernel_cr3(),
          "all processes gone -> kernel idle CR3 restored");
    CHECK(proc_count() == 0, "no runnable user processes left");

    /* ---- 内置隔离自检程序 ---- */
    CHECK(proc_isolation_selftest() == 0, "built-in ring3 isolation probes constructed");
    CHECK(proc_count() == 2, "isolation selftest spawns probe_ok and probe_bad");
    CHECK(proc_embryo_guard_selftest() == 0,
          "half-built EMBRYO / incomplete READY slots never enter scheduler");

    /* ---- 挂起帧与 syscall 内核栈冲突回归 ----
       进程内核栈同时是 TSS.RSP0/syscall 栈；挂起帧若原地留在栈上，
       后续 syscall 压栈会覆盖 CS/SS，切回时 iretq -> #GP(0x10)。
       这里模拟覆盖，验证私有副本能完好恢复。 */
    uint64_t fa = sched_frame(idle_frame);
    struct proc *probe_a = proc_current();
    struct trap_frame *tfa = (struct trap_frame *)(uintptr_t)fa;
    CHECK(probe_a && tfa->cs == PROC_CS3 && tfa->ss == PROC_SS3,
          "saved frame restored into kernel-stack slot with ring3 CS/SS");
    uint64_t fb = fa, rfb = 0;
    for (int i = 0; i < 6; ++i) { rfb = sched_frame(fb); if (rfb) fb = rfb; }
    struct proc *probe_b = proc_current();
    CHECK(probe_b && probe_b != probe_a, "first probe preempted to the second");
    memset((void *)(uintptr_t)fa, 0xa5, sizeof(struct trap_frame));
    uint64_t fc = fb, rfc = 0;
    int guard2 = 0;
    while (guard2++ < 20) {
        rfc = sched_frame(fc);
        if (rfc) fc = rfc;
        if (proc_current() == probe_a) break;
    }
    struct trap_frame *tfc = (struct trap_frame *)(uintptr_t)fc;
    CHECK(proc_current() == probe_a && tfc->cs == PROC_CS3 &&
          tfc->ss == PROC_SS3 && (tfc->rflags & 0x200),
          "suspended frame survives syscall stack reuse (no #GP on iretq)");
    /* EXIT 后 proc_hw_idle_wait 在内核态 sti;hlt 等 IRQ0：内核态中断帧
       必须允许把 ZOMBIE 切走，否则永久卡在 hlt 循环 */
    struct proc *z = proc_current();
    struct trap_frame zf;
    memset(&zf, 0, sizeof(zf));
    zf.cs = 0x08; zf.ss = 0x10;
    proc_exit_current(0);
    uint64_t rz = sched_frame((uint64_t)(uintptr_t)&zf);
    CHECK(rz != 0 && proc_current() != z,
          "kernel-mode IRQ after EXIT still schedules the next process");
    /* syscall 处理途中的内核态 PIT 中断：帧 CS=0x08/SS=0x10，不得覆盖
       用户态 saved、也不得抢占，否则切回 iretq 触发 #GP(0x10) */
    struct trap_frame kframe;
    memset(&kframe, 0, sizeof(kframe));
    kframe.cs = 0x08; kframe.ss = 0x10; kframe.rip = 0x100000;
    struct proc *before = proc_current();
    int qbefore = before->quantum;
    CHECK(sched_frame((uint64_t)(uintptr_t)&kframe) == 0 &&
          proc_current() == before && before->quantum == qbefore &&
          before->saved.cs == PROC_CS3 && before->saved.ss == PROC_SS3 &&
          (before->saved.rflags & 0x200),
          "kernel-mode interrupt during syscall neither preempts nor pollutes saved");

    printf("\n%s (%d checks, %d failure(s))\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
