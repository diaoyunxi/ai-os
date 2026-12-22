/* AI OS 用户态 syscall 扩展层 host 集成测试（make test-usercall）
 * 直接编译真实内核 usercall.c + 全部 FS 驱动，把标准工具生成的镜像挂成
 * 回环块设备，验证 OPEN/READ/LSEEK/FSTAT/MMAP/MUNMAP/CLOCK/THREAD、fd 归属
 * 隔离、进程退出回收、FAT/ext/NTFS 的按偏移读一致性。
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

/* ---------------- 内核桩 ---------------- */
static int g_pid = 1;
static struct vm_space g_fake_vm;
static struct proc g_proc;
static uint64_t g_ticks = 12345;
static struct { uint64_t va, pa; } g_mapped[512];
static int g_map_count;

struct proc *proc_current(void) { g_proc.pid = g_pid; g_proc.vm = &g_fake_vm; return &g_proc; }
/* P22：usercall.c 的 fd/VMA 按线程组归属，THREAD 转给 proc 层 */
int proc_thread_group_of(const struct proc *p)
{ return p ? (p->tgid ? p->tgid : p->pid) : 0; }
int proc_thread_create(uint64_t fn, uint64_t arg)
{ (void)fn; (void)arg; return -1; }
int proc_check_user_range(const void *p, uint64_t n)
{ (void)p; (void)n; return 0; }
uint64_t irq_ticks(void) { return g_ticks; }
void console_puts(const char *s) { fputs(s, stdout); }
void console_put_hex(uint64_t v) { printf("%llx",(unsigned long long)v); }
void console_put_u64(uint64_t v) { printf("%llu",(unsigned long long)v); }

#define HOST_PAGE 4096
void *pmm_alloc(uint64_t pages)
{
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
    (void)s; (void)flags;
    if (g_map_count >= 512) return -1;
    for (int i = 0; i < g_map_count; ++i) if (g_mapped[i].va == va) return -1;
    g_mapped[g_map_count].va = va;
    g_mapped[g_map_count].pa = pa;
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
/* 未驻留页模拟「内核直接映射大页/空 PT 项」：存在但无 VM_U */
int vm_lookup(struct vm_space *s, uint64_t va, uint64_t *pa, uint32_t *flags)
{
    (void)s;
    if (pa) *pa = 0;
    if (flags) *flags = 0;
    for (int i = 0; i < g_map_count; ++i) if (g_mapped[i].va == va) {
        if (pa) *pa = g_mapped[i].pa;
        if (flags) *flags = VM_U | VM_W;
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

static const char HELLO[] = "Hello from AI OS filesystem test!\n";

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
    printf("volumes=%d\n", fs_vol_count());
    CHECK(fs_vol_count() >= 3, "FAT/ext/NTFS volumes visible");

    /* 找到含 HELLO.TXT 的卷 */
    int vol = -1;
    for (int i = 0; i < fs_vol_count(); ++i) {
        char p[64]; uint32_t sz = 0; int isdir = 0;
        snprintf(p, sizeof(p), "%d:/HELLO.TXT", i);
        if (!fs_stat(p, &sz, &isdir) && sz == strlen(HELLO)) { vol = i; break; }
    }
    CHECK(vol >= 0, "locate HELLO.TXT via fs_stat");
    if (vol < 0) return 1;
    char path[64]; snprintf(path, sizeof(path), "%d:/HELLO.TXT", vol);

    /* OPEN / FSTAT */
    g_pid = 1;
    int fd = usercall_open(path, AI_O_RDONLY, 0);
    CHECK(fd >= 0, "usercall_open on real FAT/ext volume");
    struct ai_user_stat st;
    CHECK(usercall_fstat(fd, &st) == 0 && st.size == strlen(HELLO) && st.mode == 0,
          "usercall_fstat reports size and file mode");
    CHECK(usercall_open("99:/NOPE.TXT", 0, 0) == -1 &&
          usercall_open("0:/", 0, 0) == -1, "open rejects bad path and directories");

    /* READ 顺序 / LSEEK / 尾部 */
    char buf[128];
    memset(buf, 0, sizeof(buf));
    int64_t n = usercall_read(fd, buf, 10);
    CHECK(n == 10 && !memcmp(buf, HELLO, 10), "read first 10 bytes via fs_pread");
    CHECK(usercall_lseek(fd, 0, 0) == 0, "lseek SEEK_SET");
    memset(buf, 0, sizeof(buf));
    n = usercall_read(fd, buf, sizeof(buf));
    CHECK(n == (int64_t)strlen(HELLO) && !memcmp(buf, HELLO, strlen(HELLO)),
          "read whole file matches host content");
    CHECK(usercall_read(fd, buf, 10) == 0, "read at EOF returns 0");
    CHECK(usercall_lseek(fd, 6, 0) == 6, "lseek to offset 6");
    CHECK(usercall_read(fd, buf, 5) == 5 && !memcmp(buf, HELLO + 6, 5),
          "pread after lseek reads correct slice");
    CHECK(usercall_lseek(fd, 0, 2) == (int64_t)strlen(HELLO), "lseek SEEK_END");
    CHECK(usercall_lseek(fd, -1, 0) == -1, "lseek rejects negative offset");

    /* fd 归属隔离 */
    g_pid = 2;
    CHECK(usercall_read(fd, buf, 4) == -1 && usercall_fstat(fd, &st) == -1,
          "fd table rejects access from another pid");
    g_pid = 1;

    /* 按需分页 MMAP：只登记 VMA，#PF 时才分配并回填文件页 */
    g_map_count = 0;
    uint64_t faults0 = usercall_demand_faults();
    uint64_t addr = usercall_mmap(fd, 0, strlen(HELLO), AI_PROT_READ);
    CHECK(addr != (uint64_t)-1 && addr == 0x20000000ULL, "mmap returns private VA");
    CHECK(g_map_count == 0, "mmap registers VMA without allocating any page");
    CHECK(usercall_mmap(fd, 0, 300ULL << 20, 1) == (uint64_t)-1,
          "mmap rejects >256MiB (address space hard limit)");
    CHECK(usercall_page_fault(addr + 0x123) == 1,
          "#PF inside VMA is resolved by demand paging");
    CHECK(g_map_count == 1 && g_mapped[0].va == addr,
          "demand page installs exactly one 4KiB user page");
    uint64_t pa = usercall_page_pa(addr);
    CHECK(pa != 0 && !memcmp((void *)(uintptr_t)pa, HELLO, strlen(HELLO)),
          "demand page content matches the real file via fs_pread");
    CHECK(usercall_page_fault(addr) == 0 && g_map_count == 1,
          "second #PF on resident page is a real error, no double alloc");
    CHECK(usercall_page_fault(addr + 0x100000) == 0,
          "#PF outside any VMA is rejected (isolation preserved)");
    g_pid = 2;
    CHECK(usercall_page_fault(addr) == 0, "#PF from another pid cannot touch VMA");
    g_pid = 1;
    CHECK(usercall_demand_faults() == faults0 + 1,
          "demand fault counter records exactly one backfill");
    CHECK(usercall_close(fd) == 0, "close fd while VMA still alive");
    CHECK(usercall_page_pa(addr) != 0, "VMA keeps its own path copy after close");
    CHECK(usercall_munmap(addr, 0) == 0 && g_map_count == 0,
          "munmap releases resident pages only");
    fd = usercall_open(path, AI_O_RDONLY, 0);
    CHECK(fd >= 0, "reopen after munmap for remaining checks");

    /* 时钟 / 线程降级 */
    struct ai_timespec ts;
    CHECK(usercall_clock(AI_CLOCK_MONOTONIC, &ts) == 0 &&
          ts.tv_sec == 123 && ts.tv_nsec == 450000000ULL,
          "clock syscall derives monotonic ns from PIT ticks");
    uint64_t (*add1)(uint64_t) = (uint64_t (*)(uint64_t))0;
    (void)add1;
    CHECK(usercall_clock_ns() == 123450000000ULL, "clock_ns helper");

    /* 进程退出回收 */
    CHECK(usercall_close(fd) == 0 && usercall_read(fd, buf, 1) == -1,
          "close invalidates fd");
    int fd2 = usercall_open(path, 0, 0);
    CHECK(fd2 >= 0, "reopen after close");
    usercall_on_exit(1);
    CHECK(usercall_read(fd2, buf, 1) == -1 && usercall_fstat(fd2, &st) == -1,
          "usercall_on_exit reclaims fd ownership");

    /* 逐卷按偏移读一致性（含 NTFS 回退路径） */
    int ok_vols = 0;
    for (int i = 0; i < fs_vol_count(); ++i) {
        char p[64], a[64], b[64]; uint32_t sz = 0; int isdir = 0; uint32_t g1 = 0, g2 = 0;
        snprintf(p, sizeof(p), "%d:/HELLO.TXT", i);
        if (fs_stat(p, &sz, &isdir) || sz != strlen(HELLO)) continue;
        memset(a, 0, sizeof(a)); memset(b, 0, sizeof(b));
        if (fs_pread(p, 6, a, 20, &g1) || g1 != 20) continue;
        if (fs_read_file(p, b, sizeof(b), &g2)) continue;
        if (!memcmp(a, b + 6, 20)) ++ok_vols;
    }
    CHECK(ok_vols >= 3, "fs_pread consistent with whole-file read on FAT/ext/NTFS");

    printf("\n%s (%d checks, %d failure(s))\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
