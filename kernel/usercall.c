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
    uint64_t addr, len;
};

static struct ufd  g_fds[UFD_MAX];
static struct umap g_maps[UMAP_MAX];
static uint64_t    g_map_next = UMAP_BASE;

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

/* 进程退出时回收其 fd 与映射，避免占满表 */
void usercall_on_exit(int pid)
{
    for (int i = 0; i < UFD_MAX; ++i)
        if (g_fds[i].used && g_fds[i].pid == pid) g_fds[i].used = 0;
    struct proc *p = proc_current();
    for (int i = 0; i < UMAP_MAX; ++i) {
        if (!g_maps[i].used || g_maps[i].pid != pid) continue;
        if (p && p->vm) {
            for (uint64_t va = g_maps[i].addr; va < g_maps[i].addr + g_maps[i].len;
                 va += VM_PAGE) vm_unmap(p->vm, va, 1);
        }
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

/* 真 mmap（文件映射）：逐页分配物理内存、按偏移读文件内容、挂进进程私有页表。
   不做按需分页，也不共享页缓存；长度上限 256 MiB，超出明确失败。 */
uint64_t usercall_mmap(int fd, uint64_t off, uint64_t len, int prot)
{
    struct ufd *f = fd_get(fd, cur_pid());
    struct proc *p = proc_current();
    if (!f || !p || !p->vm || !len || len > MMAP_MAX_LEN) return (uint64_t)-1;
    if (off + len > f->size) return (uint64_t)-1;
    uint64_t pages = (len + VM_PAGE - 1) / VM_PAGE;
    if (pages > pmm_free_count() / 2) return (uint64_t)-1;

    int slot = -1;
    for (int i = 0; i < UMAP_MAX; ++i) if (!g_maps[i].used) { slot = i; break; }
    if (slot < 0) return (uint64_t)-1;
    uint64_t va = g_map_next;
    if (va + pages * VM_PAGE > UMAP_LIMIT) return (uint64_t)-1;
    g_map_next = va + pages * VM_PAGE;

    uint32_t flags = VM_U | (prot & AI_PROT_WRITE ? VM_W : 0)
                          | (prot & AI_PROT_EXEC ? VM_X : 0);
    uint64_t done = 0;
    for (uint64_t k = 0; k < pages; ++k) {
        void *pa = pmm_alloc(1);
        if (!pa) goto fail;
        uint32_t got = 0;
        uint64_t at = off + k * VM_PAGE;
        uint32_t want = (uint32_t)(len - k * VM_PAGE < VM_PAGE ? len - k * VM_PAGE : VM_PAGE);
        if (fs_pread(f->path, at, pa, want, &got)) { pmm_free(pa, 1); goto fail; }
        if (vm_map(p->vm, va + k * VM_PAGE, (uint64_t)(uintptr_t)pa, flags)) {
            pmm_free(pa, 1); goto fail;
        }
        done = k + 1;
    }
    g_maps[slot].used = 1; g_maps[slot].pid = p->pid;
    g_maps[slot].addr = va; g_maps[slot].len = pages * VM_PAGE;
    console_puts("usercall: mmap "); console_put_hex(va);
    console_puts(" len="); console_put_u64(pages * VM_PAGE);
    console_puts("\n");
    return va;

fail:
    for (uint64_t k = 0; k < done; ++k) vm_unmap(p->vm, va + k * VM_PAGE, 1);
    return (uint64_t)-1;
}

int usercall_munmap(uint64_t addr, uint64_t len)
{
    struct proc *p = proc_current();
    if (!p || !p->vm) return -1;
    for (int i = 0; i < UMAP_MAX; ++i) {
        struct umap *m = &g_maps[i];
        if (!m->used || m->pid != cur_pid() || m->addr != addr) continue;
        if (len && len != m->len) return -1;
        for (uint64_t va = m->addr; va < m->addr + m->len; va += VM_PAGE)
            vm_unmap(p->vm, va, 1);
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
