/* AI OS FAT 长文件名 host 回归测试（make test-lfn）
 * 编译真实内核 blkdev.c/vfs.c/fat.c/ext.c/ntfs.c，把 mkimage.py 生成的
 * 含 LFN 目录项的 FAT32 卷挂成回环块设备，验证长名能被 stat/list/read 找到。
 * 背景：mkimage.py 原先只写 8.3 短名，"TINY.GGUF" 会退化成 "TINY.GGU"，
 * 内核的 fs_stat("1:/TINY.GGUF") 找不到文件，GGUF 自动推理探针无法启动。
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

static int checks, failures;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

/* ---- 内核桩 ---- */
void *pmm_alloc(uint64_t pages) { return calloc(pages, 4096); }
void pmm_free(void *p, uint64_t pages) { (void)pages; free(p); }
int blkdev_hw_init(void) { return 0; }
void console_puts(const char *s) { (void)s; }
void console_putc(char c) { (void)c; }
void console_put_hex(uint64_t v) { (void)v; }
void console_put_u64(uint64_t v) { (void)v; }

struct seen { int tiny, longname, entries; };
static int lcb(const char *name, uint32_t size, int is_dir, void *ctx)
{
    struct seen *s = ctx;
    ++s->entries;
    if (!strcasecmp(name, "TINY.GGUF")) s->tiny = 1;
    if (!strcasecmp(name, "LONG_NAME_TEST.TXT")) s->longname = 1;
    (void)size; (void)is_dir;
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "build/lfn.img";
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("FAIL: cannot open %s\n", path); return 1; }
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return 1; }
    void *p = mmap(0, (size_t)st.st_size, PROT_READ | PROT_WRITE,
                   MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { printf("FAIL: mmap %s\n", path); return 1; }
    CHECK(blkdev_add_ramdisk("lfn", p, (uint64_t)st.st_size, 512) >= 0,
          "ramdisk registered");
    CHECK(fs_init() >= 1, "FAT32 volume mounted");

    uint32_t size = 0;
    int isdir = 1;
    CHECK(fs_stat("0:/TINY.GGUF", &size, &isdir) == 0 && !isdir && size > 0,
          "stat TINY.GGUF via LFN");
    uint32_t size2 = 0;
    int isdir2 = 1;
    CHECK(fs_stat("0:/LONG_NAME_TEST.TXT", &size2, &isdir2) == 0 &&
          !isdir2 && size2 > 0,
          "stat LONG_NAME_TEST.TXT via LFN");

    struct seen s = {0};
    CHECK(fs_list("0:/", lcb, &s) == 0 && s.tiny && s.longname,
          "root listing reports long names, not 8.3 truncated ones");

    char buf[64];
    uint32_t got = 0;
    memset(buf, 0, sizeof(buf));
    CHECK(fs_read_file("0:/LONG_NAME_TEST.TXT", buf, sizeof(buf), &got) == 0 &&
          got > 0 && !memcmp(buf, "hello", 5),
          "read through LFN name returns file content");

    printf("\nLFN regression: %d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
