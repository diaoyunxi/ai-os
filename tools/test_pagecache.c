/* AI OS 共享页缓存 + 写回 host 回归（make test-pagecache）
 * 编译真实内核 usercall.c + 全部 FS 驱动 + 回环镜像，验证：
 *   缓存登记/命中、跨 pid 共享同一物理页、首次写 #PF 标脏、
 *   msync/flush 经 fs_pwrite 真正落盘、munmap 不释放共享页、旧私有路径不变。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <ai/fs.h>
#include <ai/syscall.h>
#include "usercall.h"
#include "proc.h"
#include "../kernel/fs/fs_internal.h"
int blkdev_hw_init(void) { return 0; }

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                            else printf("ok  : %s\n", msg); } while (0)

/* ---------------- 内核桩（vm_map 记录真实权限） ---------------- */
static int g_pid = 1;
static struct vm_space g_fake_vm;
static struct proc g_proc;
static uint64_t g_ticks = 12345;
static struct { uint64_t va, pa; uint32_t flags; } g_mapped[512];
static int g_map_count;

struct proc *proc_current(void) { g_proc.pid = g_pid; g_proc.vm = &g_fake_vm; return &g_proc; }
int proc_thread_group_of(const struct proc *p)
{ return p ? (p->tgid ? p->tgid : p->pid) : 0; }
int proc_thread_create(uint64_t fn, uint64_t arg) { (void)fn; (void)arg; return -1; }
int proc_check_user_range(const void *p, uint64_t n) { (void)p; (void)n; return 0; }
uint64_t irq_ticks(void) { return g_ticks; }
void console_puts(const char *s) { (void)s; }
void console_put_hex(uint64_t v) { (void)v; }
void console_put_u64(uint64_t v) { (void)v; }

#define HOST_PAGE 4096
void *pmm_alloc(uint64_t pages)
{
    if (!pages) return NULL;
    void *p = mmap(NULL, pages * HOST_PAGE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    memset(p, 0, pages * HOST_PAGE);
    return p;
}
void pmm_free(void *p, uint64_t pages) { if (p) munmap(p, pages * HOST_PAGE); }
uint64_t pmm_free_count(void) { return 100000; }
int vm_map(struct vm_space *s, uint64_t va, uint64_t pa, uint32_t flags)
{
    (void)s;
    if (g_map_count >= 512) return -1;
    for (int i = 0; i < g_map_count; ++i) if (g_mapped[i].va == va) return -1;
    g_mapped[g_map_count].va = va;
    g_mapped[g_map_count].pa = pa;
    g_mapped[g_map_count].flags = VM_U | (flags & VM_W ? VM_W : 0);
    ++g_map_count;
    return 0;
}
int vm_unmap(struct vm_space *s, uint64_t va, int free_phys)
{
    (void)s;
    for (int i = 0; i < g_map_count; ++i) if (g_mapped[i].va == va) {
        if (free_phys) pmm_free((void *)(uintptr_t)g_mapped[i].pa, 1);
        g_mapped[i] = g_mapped[--g_map_count];
        return 0;
    }
    return -1;
}
int vm_lookup(struct vm_space *s, uint64_t va, uint64_t *pa, uint32_t *flags)
{
    (void)s;
    if (pa) *pa = 0;
    if (flags) *flags = 0;
    for (int i = 0; i < g_map_count; ++i) if (g_mapped[i].va == va) {
        if (pa) *pa = g_mapped[i].pa;
        if (flags) *flags = g_mapped[i].flags;
        break;
    }
    return 0;
}

static int add_image(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    int fd = open(path, O_RDWR);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return -1; }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return -1; }
    return blkdev_add_ramdisk(name, p, (uint64_t)st.st_size, 512);
}

#define FILE_LEN (2 * HOST_PAGE)
static uint8_t gold[FILE_LEN];

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "build/fsimg";
    if (add_image(dir, "fat32.img") < 0 ||
        add_image(dir, "ext4.img") < 0 ||
        add_image(dir, "ntfs.img") < 0 ||
        add_image(dir, "disk_gpt.img") < 0) {
        printf("FAIL: mount test images (run make test-fs first)\n");
        return 1;
    }
    CHECK(fs_init() >= 3, "fs_init with real kernel drivers");

    /* 造一个两页的可写文件（FAT 覆盖写路径），内容由确定性公式给出 */
    for (int i = 0; i < FILE_LEN; ++i) gold[i] = (uint8_t)(i * 7 + 3);
    int vol = -1;
    for (int i = 0; i < fs_vol_count(); ++i) {
        char p[64]; uint32_t sz = 0; int isdir = 0;
        snprintf(p, sizeof(p), "%d:/HELLO.TXT", i);
        if (!fs_stat(p, &sz, &isdir)) { vol = i; break; }
    }
    CHECK(vol >= 0, "locate a FAT volume with HELLO.TXT");
    if (vol < 0) return 1;
    char path[64]; snprintf(path, sizeof(path), "%d:/P23.DAT", vol);
    CHECK(fs_write_file(path, gold, FILE_LEN, 1) == 0, "create a 2-page file via real FS driver");
    uint32_t sz = 0; int isdir = 0;
    CHECK(fs_stat(path, &sz, &isdir) == 0 && sz == FILE_LEN, "new file has 8192 bytes");

    /* ---- 进程 1：共享写映射 ---- */
    g_pid = 1;
    int fd = usercall_open(path, AI_O_RDWR, 0);
    CHECK(fd >= 0, "open the 2-page file");
    uint64_t va1 = usercall_mmap(fd, 0, FILE_LEN,
                                 AI_PROT_READ | AI_PROT_WRITE | AI_PROT_SHARED);
    CHECK(va1 != (uint64_t)-1, "MAP_SHARED mmap registers VMA");
    CHECK(usercall_page_fault(va1) == 1, "first #PF fills both pages");
    CHECK(usercall_pcache_entries() == 2 && usercall_pcache_misses() == 2,
          "two pages entered the global cache (2 misses)");
    uint64_t pa1 = usercall_page_pa(va1);
    CHECK(pa1 != 0, "first page is resident");
    CHECK(memcmp((void *)(uintptr_t)pa1, gold, HOST_PAGE) == 0,
          "cached page content matches the file on disk");

    /* 首次写 #PF：标脏 + 补写权限（不重新读盘） */
    CHECK(usercall_page_fault(va1) == 1, "write #PF on shared page is handled");
    uint64_t pa1b = usercall_page_pa(va1);
    CHECK(pa1b == pa1, "write fault keeps the same cached physical page");
    uint32_t fl = 0;
    CHECK(vm_lookup(&g_fake_vm, va1, (uint64_t *)0, &fl) == 0 && (fl & VM_W),
          "write fault upgrades this mapping to writable");
    uint8_t *p1 = (uint8_t *)(uintptr_t)pa1;
    p1[16] = 0x5a;
    CHECK(usercall_msync(va1, FILE_LEN) == 1, "msync writes back exactly one dirty page");
    CHECK(usercall_pcache_writes() == 1, "writeback counter incremented");
    uint8_t probe = 0; uint32_t got = 0;
    CHECK(fs_pread(path, 16, &probe, 1, &got) == 0 && got == 1 && probe == 0x5a,
          "dirty byte really landed in the disk image");
    gold[16] = 0x5a;

    /* ---- 进程 2：同文件同偏移，命中同一物理页 ---- */
    g_pid = 2;
    int fd2 = usercall_open(path, AI_O_RDWR, 0);
    CHECK(fd2 >= 0, "second process opens the same file");
    uint64_t va2 = usercall_mmap(fd2, 0, FILE_LEN,
                                 AI_PROT_READ | AI_PROT_WRITE | AI_PROT_SHARED);
    CHECK(va2 != (uint64_t)-1 && va2 != va1, "second VMA gets a distinct virtual address");
    CHECK(usercall_page_fault(va2) == 1, "second process #PF is handled");
    CHECK(usercall_pcache_hits() >= 2, "both pages were cache hits, no re-read");
    CHECK(usercall_page_pa(va2) == pa1,
          "two processes share the SAME physical page (real shared cache)");
    CHECK(memcmp((void *)(uintptr_t)usercall_page_pa(va2), gold, HOST_PAGE) == 0,
          "shared page shows the already-written byte");
    CHECK(usercall_pcache_entries() == 2, "sharing does not duplicate cache entries");

    /* ---- munmap 保留缓存页，重新映射仍命中 ---- */
    CHECK(usercall_munmap(va2, FILE_LEN) == 0, "munmap succeeds");
    uint64_t va3 = usercall_mmap(fd2, 0, FILE_LEN,
                                 AI_PROT_READ | AI_PROT_WRITE | AI_PROT_SHARED);
    CHECK(va3 != (uint64_t)-1 && usercall_page_fault(va3) == 1,
          "remap after munmap works");
    CHECK(usercall_page_pa(va3) == pa1, "cache page survived munmap (not freed)");

    /* ---- 第二页写 + 全局 flush ---- */
    g_pid = 1;                      /* va1 属于进程 1 的 VMA */
    uint64_t va2nd = va1 + HOST_PAGE;
    CHECK(usercall_page_fault(va2nd) == 1, "write #PF on second page is handled");
    ((uint8_t *)(uintptr_t)usercall_page_pa(va2nd))[32] = 0x3c;
    CHECK(usercall_flush() == 1, "global flush writes back the remaining dirty page");
    uint8_t probe2 = 0;
    CHECK(fs_pread(path, HOST_PAGE + 32, &probe2, 1, &got) == 0 && probe2 == 0x3c,
          "flush landed the second page byte in the image");
    CHECK(usercall_flush() == 0, "second flush is a no-op (all clean)");

    /* ---- 旧的私有只读按需分页路径不受影响 ---- */
    g_pid = 3;
    int fd3 = usercall_open(path, AI_O_RDONLY, 0);
    uint64_t vap = usercall_mmap(fd3, 0, FILE_LEN, AI_PROT_READ);
    CHECK(vap != (uint64_t)-1, "private MAP_PRIVATE mmap still works");
    CHECK(usercall_page_fault(vap) == 1, "private demand paging still fills pages");
    CHECK(usercall_page_pa(vap) != pa1,
          "private mapping allocates its own page, not the shared cache page");
    CHECK(usercall_msync(vap, FILE_LEN) == 0,
          "msync on a private VMA is a no-op");
    CHECK(usercall_munmap(vap, FILE_LEN) == 0, "private munmap frees its page");

    printf("shared page cache + writeback: %d checks, %d failures\n",
           checks, failures);
    return failures ? 1 : 0;
}
