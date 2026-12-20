/* ==========================================================================
 * AI OS 用户态系统调用扩展层：把内核已有的 VFS / 页表 / PIT 能力暴露给 ring3
 *
 *  OPEN/CLOSE/READ/LSEEK/FSTAT : fd 表 + fs_pread（FAT/ext 按偏移读，NTFS 回退）
 *  MMAP/MUNMAP                 : 真映射——分配物理页、读入文件、vm_map 到进程空间
 *  CLOCK                       : PIT 100Hz 派生的单调纳秒
 *  THREAD                      : 单核协作式降级（同步执行，见下方说明）
 *  XCR0                        : 报告 OS 已启用的 SIMD 状态位
 *
 * 设计取舍：fd 表按 pid 归属，跨进程 fd 直接拒绝；所有用户缓冲区先经
 * vm_check_user 校验，内核绝不信任 ring3 传来的指针。
 * ========================================================================== */
#include <stdint.h>
#include <ai/syscall.h>
#include <ai/fs.h>
#include "proc.h"
#include "vm.h"
#include "pmm.h"
#include "console.h"

#define UFD_MAX       16
#define UMAP_MAX      8
#define UMAP_BASE     0x20000000ULL    /* 用户栈 0x10000000 之上的独立映射区 */
#define UMAP_LIMIT    0x38000000ULL    /* 保留到 0x40000000 用户空间上限 */
#define MMAP_MAX_LEN  (256ULL << 20)

struct ufd {
    int      used, pid;
    char     path[AI_FS_PATH];
    uint64_t off, size;
};

struct umap {
    int      used, pid;
    uint64_t addr, len;          /* 页对齐后的 VMA 区间 */
    uint64_t file_off, file_size;/* 映射起点在文件内的偏移 / 文件总大小 */
    uint32_t flags;              /* vm_map 用的 VM_U/W/X 权限 */
    char     path[AI_FS_PATH];   /* fd 可被 close，VMA 自带路径副本 */
};

static struct ufd  g_fds[UFD_MAX];
static struct umap g_maps[UMAP_MAX];
static uint64_t    g_map_next = UMAP_BASE;
static uint64_t    g_faults;     /* 成功处理的缺页次数（诊断/回归用） */

static uint32_t slen(const char *s)
{ uint32_t n = 0; while (s[n]) ++n; return n; }
static void scopy(char *d, const char *s, uint32_t cap)
{ uint32_t n = 0; for (; s[n] && n + 1 < cap; ++n) d[n] = s[n]; d[n] = 0; }

static int cur_pid(void)
{ struct proc *p = proc_current(); return p ? p->pid : 0; }

static struct ufd *fd_get(int fd, int pid)
{
    if (fd < 0 || fd >= UFD_MAX) return (struct ufd *)0;
    struct ufd *f = &g_fds[fd];
    return (f->used && f->pid == pid) ? f : (struct ufd *)0;
}

/* 只释放真正驻留过的用户页：VMA 内未触发缺页的项可能指向内核直接映射的
   supervisor 页（展开 2MiB 大页时填的），绝不能 pmm_free 掉内核内存。 */
static void unmap_resident(struct proc *p, struct umap *m)
{
    if (!p || !p->vm) return;
    for (uint64_t va = m->addr; va < m->addr + m->len; va += VM_PAGE) {
        uint32_t fl = 0;
        if (vm_lookup(p->vm, va, (uint64_t *)0, &fl) == 0 && (fl & VM_U))
            vm_unmap(p->vm, va, 1);
    }
}

/* 进程退出时回收其 fd 与映射，避免占满表 */
void usercall_on_exit(int pid)
{
    for (int i = 0; i < UFD_MAX; ++i)
        if (g_fds[i].used && g_fds[i].pid == pid) g_fds[i].used = 0;
    struct proc *p = proc_current();
    for (int i = 0; i < UMAP_MAX; ++i) {
        if (!g_maps[i].used || g_maps[i].pid != pid) continue;
        unmap_resident(p, &g_maps[i]);
        g_maps[i].used = 0;
    }
}

int usercall_open(const char *path, int flags, int mode)
{
    (void)mode;
    if (!path || proc_check_user_range(path, 1)) return -1;
    uint32_t n = slen(path);
    if (n >= AI_FS_PATH || proc_check_user_range(path, n + 1)) return -1;
    if (flags & AI_O_CREAT) return -1;       /* 当前只读，写路径由 VFS CLI 负责 */
    uint32_t size = 0; int isdir = 0;
    if (fs_stat(path, &size, &isdir) || isdir) return -1;
    int slot = -1;
    for (int i = 0; i < UFD_MAX; ++i) if (!g_fds[i].used) { slot = i; break; }
    if (slot < 0) return -1;
    struct ufd *f = &g_fds[slot];
    f->used = 1; f->pid = cur_pid(); f->off = 0; f->size = size;
    scopy(f->path, path, AI_FS_PATH);
    return slot;
}

int usercall_close(int fd)
{
    struct ufd *f = fd_get(fd, cur_pid());
    if (!f) return -1;
    f->used = 0;
    return 0;
}

int64_t usercall_read(int fd, void *buf, uint64_t len)
{
    struct ufd *f = fd_get(fd, cur_pid());
    if (!f || !buf || proc_check_user_range(buf, len)) return -1;
    if (f->off >= f->size || len == 0) return 0;
    uint64_t want = f->size - f->off < len ? f->size - f->off : len;
    if (want > 0xffffffffULL) want = 0xffffffffULL;
    uint32_t got = 0;
    if (fs_pread(f->path, f->off, buf, (uint32_t)want, &got)) return -1;
    f->off += got;
    return got;
}

int64_t usercall_lseek(int fd, int64_t off, int whence)
{
    struct ufd *f = fd_get(fd, cur_pid());
    if (!f) return -1;
    int64_t base = whence == 0 ? 0 : (whence == 1 ? (int64_t)f->off : (int64_t)f->size);
    int64_t pos = base + off;
    if (pos < 0 || (uint64_t)pos > f->size) return -1;
    f->off = (uint64_t)pos;
    return pos;
}

int usercall_fstat(int fd, struct ai_user_stat *out)
{
    struct ufd *f = fd_get(fd, cur_pid());
    if (!f || !out || proc_check_user_range(out, sizeof(*out))) return -1;
    out->size = f->size;
    out->mode = 0;
    out->reserved = 0;
    return 0;
}

int usercall_clock(int clk, struct ai_timespec *out)
{
    (void)clk;
    extern uint64_t irq_ticks(void);
    uint64_t ns = irq_ticks() * 10000000ULL;     /* PIT 100Hz = 10ms/tick */
    if (out && !proc_check_user_range(out, sizeof(*out))) {
        out->tv_sec = ns / 1000000000ULL;
        out->tv_nsec = ns % 1000000000ULL;
    }
    return 0;
}

uint64_t usercall_clock_ns(void)
{ extern uint64_t irq_ticks(void); return irq_ticks() * 10000000ULL; }

/* 按需分页 mmap（文件映射）：只登记 VMA，不分配物理页、不读文件。
   首次访问由 #PF 走 usercall_page_fault() 分配页 + 按偏移读文件 + vm_map，
   然后原样返回用户态重跑故障指令。长度上限 256 MiB（地址空间保留量），
   实际物理占用只随访问过的页增长。 */
uint64_t usercall_mmap(int fd, uint64_t off, uint64_t len, int prot)
{
    struct ufd *f = fd_get(fd, cur_pid());
    struct proc *p = proc_current();
    if (!f || !p || !p->vm || !len || len > MMAP_MAX_LEN) return (uint64_t)-1;
    if (off + len > f->size) return (uint64_t)-1;
    uint64_t pages = (len + VM_PAGE - 1) / VM_PAGE;

    int slot = -1;
    for (int i = 0; i < UMAP_MAX; ++i) if (!g_maps[i].used) { slot = i; break; }
    if (slot < 0) return (uint64_t)-1;
    uint64_t va = g_map_next;
    if (va + pages * VM_PAGE > UMAP_LIMIT) return (uint64_t)-1;
    g_map_next = va + pages * VM_PAGE;

    struct umap *m = &g_maps[slot];
    m->used = 1; m->pid = p->pid;
    m->addr = va; m->len = pages * VM_PAGE;
    m->file_off = off; m->file_size = f->size;
    m->flags = VM_U | (prot & AI_PROT_WRITE ? VM_W : 0)
                    | (prot & AI_PROT_EXEC ? VM_X : 0);
    scopy(m->path, f->path, AI_FS_PATH);
    console_puts("usercall: mmap VMA "); console_put_hex(va);
    console_puts(" len="); console_put_u64(pages * VM_PAGE);
    console_puts(" (demand paging)\n");
    return va;
}

/* #PF 时由 proc.c 调用。返回 1 = 已补页，可原帧返回重跑指令；0 = 真错误。
   只处理「当前进程的 VMA 内、尚未驻留用户页」的缺页；越界/别的进程/
   已驻留页上的权限错误一律交回异常路径杀进程，保持隔离语义。

   fault-around：一次 #PF 顺带回填后续 16 页（局部性预取）。文件映射的
   权重本来就是顺序读的，逐页 #PF 会让「异常进出 + 全量刷 TLB + FAT 链
   重新定位」重复上百次，冒烟窗口内跑不完；预取后次数降到约 1/16。 */
#define FAULT_AROUND 16
int usercall_page_fault(uint64_t addr)
{
    struct proc *p = proc_current();
    if (!p || !p->vm) return 0;
#if !defined(AI_USRCALL_HOST_TEST)
    /* 关键：进程 cr3 下，用户 ELF 的只读代码页可能正好落在 pmm_alloc 即将
       清零的恒等映射 VA 上（例如物理页 0x400000 被分配到，而 VA 0x400000
       是 R-X 用户代码页）；CR0.WP=1 时 supervisor 写只读用户页会 #PF，
       内核态异常直接停机 —— 实机第二次补页就停在这里（cr2=0x400000）。
       补页全程在内核 cr3 下做：0..1GiB 恒等映射全是 RW supervisor，
       绝不撞用户页；返回前再恢复进程 cr3 并全量刷 TLB。 */
    vm_activate(vm_kernel_cr3());
#endif
    int rc = 0;
    uint64_t va = addr & ~(uint64_t)(VM_PAGE - 1);
    for (int i = 0; i < UMAP_MAX; ++i) {
        struct umap *m = &g_maps[i];
        if (!m->used || m->pid != p->pid) continue;
        if (va < m->addr || va >= m->addr + m->len) continue;
        uint32_t fl = 0;
        if (vm_lookup(p->vm, va, (uint64_t *)0, &fl) == 0 && (fl & VM_U))
            goto done;                   /* 已驻留却仍 #PF：真的权限/写错误 */
        console_puts("usercall: demand fault "); console_put_hex(va);
        console_puts("\n");
        uint64_t k0 = (va - m->addr) / VM_PAGE;
        uint64_t left = (m->len - (va - m->addr)) / VM_PAGE;
        uint64_t np = left < FAULT_AROUND ? left : FAULT_AROUND;
        uint64_t done = 0;
        for (uint64_t j = 0; j < np; ++j) {
            uint64_t v = m->addr + (k0 + j) * VM_PAGE;
            uint32_t f2 = 0;
            if (vm_lookup(p->vm, v, (uint64_t *)0, &f2) == 0 && (f2 & VM_U)) {
                ++done;                  /* 已驻留的页跳过 */
                continue;
            }
            uint64_t at = m->file_off + (k0 + j) * VM_PAGE;
            uint64_t avail = at < m->file_size ? m->file_size - at : 0;
            uint32_t want = (uint32_t)(avail < VM_PAGE ? avail : VM_PAGE);
            void *pa = pmm_alloc(1);    /* pmm_alloc 已清零，尾部自然补 0 */
            if (!pa) break;
            if (want) {
                uint32_t got = 0;
                if (fs_pread(m->path, at, pa, want, &got) || got != want) {
                    pmm_free(pa, 1); break;
                }
            }
            if (vm_map(p->vm, v, (uint64_t)(uintptr_t)pa, m->flags)) {
                pmm_free(pa, 1); break;
            }
            ++done;
        }
        if (!done) goto done;            /* 一页都没补上：真错误 */
        g_faults += done;
        console_puts("usercall: demand page "); console_put_hex(va);
        console_puts(" off="); console_put_hex(m->file_off + k0 * VM_PAGE);
        console_puts(" x"); console_put_u64(done);
        console_puts("\n");
        rc = 1;
        goto done;
    }
done:
#if !defined(AI_USRCALL_HOST_TEST)
    vm_activate(p->vm->cr3);       /* PD 大页展开后全量刷 paging cache */
#endif
    return rc;
}

/* 诊断/回归：成功缺页次数、某 VMA 已驻留的物理页地址（0 表示未驻留） */
uint64_t usercall_demand_faults(void) { return g_faults; }
uint64_t usercall_page_pa(uint64_t addr)
{
    struct proc *p = proc_current();
    if (!p || !p->vm) return 0;
    uint64_t pa = 0; uint32_t fl = 0;
    if (vm_lookup(p->vm, addr & ~(uint64_t)(VM_PAGE - 1), &pa, &fl) == 0 &&
        (fl & VM_U)) return pa;
    return 0;
}

int usercall_munmap(uint64_t addr, uint64_t len)
{
    struct proc *p = proc_current();
    if (!p || !p->vm) return -1;
    for (int i = 0; i < UMAP_MAX; ++i) {
        struct umap *m = &g_maps[i];
        if (!m->used || m->pid != cur_pid() || m->addr != addr) continue;
        if (len && len != m->len) return -1;
        unmap_resident(p, m);
        m->used = 0;
        return 0;
    }
    return -1;
}

/* 单核协作式降级：无 SMP、无线程、无 futex。std::thread 的 pthread_create
   桩会走这里同步执行函数体，语义等价于 n_threads=1 的直接调用。 */
uint64_t usercall_thread(uint64_t fn, uint64_t arg)
{
    if (!fn) return (uint64_t)-1;
    if (proc_check_user_range((const void *)(uintptr_t)fn, 1)) return (uint64_t)-1;
    typedef uint64_t (*fn_t)(uint64_t);
    return ((fn_t)(uintptr_t)fn)(arg);
}
