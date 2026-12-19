/* AI OS 磁盘 / 分区 / 文件系统 host 集成测试（make test-fs）
 * 直接编译真实内核的 blkdev.c / vfs.c / fat.c / ext.c / ntfs.c，
 * 用 mmap(MAP_SHARED) 把标准工具生成的镜像挂成回环块设备，验证：
 *   MBR/EBR/GPT 扫描、7 种文件系统识别、目录枚举、读、覆盖写、新建、删除、stat。
 * 写入会落回镜像文件，随后由 Python 用 debugfs / ntfscat 交叉验证。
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
#include "../kernel/fs/fs_internal.h"

static const char HELLO[] = "Hello from AI OS filesystem test!\n";
static const char NEWTEXT[] = "AI OS write test on volume";
void *pmm_alloc(uint64_t pages) { return calloc(pages, 4096); }
void pmm_free(void *p, uint64_t pages) { (void)pages; free(p); }
static int failures, checks;

#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

/* ---- 内核桩 ---- */

int blkdev_hw_init(void) { return 0; }
void console_puts(const char *s) { fputs(s, stdout); }
void console_putc(char c) { fputc(c, stdout); }
void console_put_hex(uint64_t v) { printf("0x%llx", (unsigned long long)v); }
void console_put_u64(uint64_t v) { printf("%llu", (unsigned long long)v); }

static int add_image(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("FAIL: cannot open %s\n", path); return -1; }
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return -1; }
    void *p = mmap((void *)0, (size_t)st.st_size, PROT_READ | PROT_WRITE,
                   MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { printf("FAIL: mmap %s\n", path); close(fd); return -1; }
    return blkdev_add_ramdisk(name, p, (uint64_t)st.st_size, 512);
}

struct list_state { int n, has_hello, has_subdir; };
static int lcb(const char *name, uint32_t size, int is_dir, void *ctx)
{
    struct list_state *s = ctx;
    ++s->n;
    if (!strcasecmp(name, "HELLO.TXT")) s->has_hello = 1;
    if (!strcasecmp(name, "SUBDIR")) s->has_subdir = 1;
    (void)size; (void)is_dir;
    return 0;
}

static void test_volume(int idx)
{
    char path[AI_FS_PATH], buf[512];
    struct ai_vol_info vi;
    fs_vol_info(idx, &vi);
    const char *fs = fs_type_name(vi.fstype);
    printf("\n---- vol %d (%s) ----\n", idx, fs);

    struct list_state ls = {0, 0, 0};
    snprintf(path, sizeof(path), "%d:/", idx);
    int r = fs_list(path, lcb, &ls);
    printf("     list=%d entries=%d hello=%d subdir=%d\n", r, ls.n, ls.has_hello, ls.has_subdir);
    CHECK(r == 0 && ls.has_hello, "root listing contains HELLO.TXT");

    snprintf(path, sizeof(path), "%d:/HELLO.TXT", idx);
    uint32_t got = 0;
    memset(buf, 0, sizeof(buf));
    r = fs_read_file(path, buf, sizeof(buf), &got);
    CHECK(r == 0 && got == strlen(HELLO) && !memcmp(buf, HELLO, got),
          "read HELLO.TXT matches reference");

    uint32_t sz = 0; int isdir = -1;
    CHECK(fs_stat(path, &sz, &isdir) == 0 && sz == strlen(HELLO) && !isdir,
          "stat HELLO.TXT");

    /* 覆盖写 + 回读 */
    r = fs_write_file(path, NEWTEXT, (uint32_t)strlen(NEWTEXT), 0);
    CHECK(r == 0, "overwrite HELLO.TXT");
    memset(buf, 0, sizeof(buf)); got = 0;
    r = fs_read_file(path, buf, sizeof(buf), &got);
    CHECK(r == 0 && got == strlen(NEWTEXT) && !memcmp(buf, NEWTEXT, got),
          "read back overwritten content");

    /* 新建（NTFS 明确不支持） */
    snprintf(path, sizeof(path), "%d:/NEW.TXT", idx);
    r = fs_write_file(path, "created by AI OS", 16, 1);
    if (vi.fstype == AI_FS_NTFS) {
        CHECK(r == -1, "NTFS create unsupported (documented)");
    } else {
        CHECK(r == 0, "create NEW.TXT");
        memset(buf, 0, sizeof(buf)); got = 0;
        CHECK(fs_read_file(path, buf, sizeof(buf), &got) == 0 &&
              got == 16 && !memcmp(buf, "created by AI OS", 16),
              "read new file");
        CHECK(fs_delete_file(path) == 0, "delete NEW.TXT");
    }
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "build/fsimg";
    const char *names[] = {
        "fat12.img", "fat16.img", "fat32.img",
        "ext2.img", "ext3.img", "ext4.img", "ntfs.img",
        "disk_gpt.img", "disk_mbr.img"
    };
    for (unsigned i = 0; i < sizeof(names)/sizeof(names[0]); ++i)
        if (add_image(dir, names[i]) < 0) return 1;

    fs_init();
    fs_print_devices();
    int nv = fs_vol_count();
    printf("\n== totals: disks=%d parts=%d vols=%d ==\n",
           fs_disk_count(), fs_part_count(), nv);
    CHECK(fs_disk_count() == 9, "all 9 block devices registered");
    CHECK(fs_part_count() >= 15, "MBR/EBR/GPT + whole-disk partitions found");
    CHECK(nv >= 15, "every partition/whole-disk mounted");

    /* 7 种文件系统都要被识别到 */
    int seen[9] = {0};
    for (int i = 0; i < nv; ++i) {
        struct ai_vol_info vi;
        fs_vol_info(i, &vi);
        if (vi.fstype > 0 && vi.fstype < 9) seen[vi.fstype] = 1;
    }
    static const char *need[] = {"", "FAT12", "FAT16", "FAT32", "ext2", "ext3", "ext4", "NTFS"};
    for (int t = 1; t <= 7; ++t) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s detected", need[t]);
        CHECK(seen[t], msg);
    }

    /* 分区方案覆盖 */
    int ngpt = 0, nmbr = 0;
    for (int i = 0; i < fs_part_count(); ++i) {
        struct ai_part_info pi;
        fs_part_info(i, &pi);
        if (pi.scheme == AI_PART_GPT) ++ngpt;
        if (pi.scheme == AI_PART_MBR) ++nmbr;
    }
    CHECK(ngpt == 4, "GPT disk: 4 partitions");
    CHECK(nmbr >= 4, "MBR disk: primary + EBR logical partitions");

    for (int i = 0; i < nv; ++i)
        if (i < 7) test_volume(i);      /* 单卷镜像覆盖 7 种 FS */

    /* 分区盘上的卷也要能读写（验证 vol_read_sectors 的分区偏移换算） */
    for (int i = 7; i < nv && i < 12; ++i) {
        char path[AI_FS_PATH], buf[256]; uint32_t got = 0;
        struct ai_vol_info vi; fs_vol_info(i, &vi);
        snprintf(path, sizeof(path), "%d:/HELLO.TXT", i);
        int r = fs_read_file(path, buf, sizeof(buf), &got);
        char msg[80];
        snprintf(msg, sizeof(msg), "partition-mounted %s reads HELLO.TXT", fs_type_name(vi.fstype));
        CHECK(r == 0 && got == strlen(HELLO) && !memcmp(buf, HELLO, got), msg);
    }

    printf("\n%s (%d checks, %d failure(s))\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
