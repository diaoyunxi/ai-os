/* P16 回归：fat_pread 的连续簇快路径 + FAT 扇区缓存。
 * 用真实内核 fat.c/vfs.c/blkdev.c 挂载 mkimage.py 生成的 GPT+ESP FAT32，
 * 在 200 KiB 文件的多个偏移做按偏移读，与宿主原始文件逐字节比对。
 * 覆盖簇内偏移、跨簇、跨 FAT 扇区、接近 EOF 等情形。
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

void *pmm_alloc(uint64_t pages) { return calloc(pages, 4096); }
void pmm_free(void *p, uint64_t pages) { (void)pages; free(p); }
int blkdev_hw_init(void) { return 0; }
void console_puts(const char *s) { fputs(s, stdout); }
void console_putc(char c) { fputc(c, stdout); }
void console_put_hex(uint64_t v) { printf("0x%llx", (unsigned long long)v); }
void console_put_u64(uint64_t v) { printf("%llu", (unsigned long long)v); }

static int failures, checks;
#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)

int main(int argc, char **argv)
{
    if (argc < 3) { printf("usage: test_fat_pread <img> <big.bin>\n"); return 2; }
    const char *img = argv[1], *ref = argv[2];
    int fd = open(img, O_RDWR);
    if (fd < 0) return 2;
    struct stat st; if (fstat(fd, &st)) return 2;
    void *p = mmap(0, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) return 2;
    if (blkdev_add_ramdisk("fatpread", p, (uint64_t)st.st_size, 512) < 0) return 2;
    fs_init();
    int nv = fs_vol_count();
    CHECK(nv >= 1, "FAT32 volume mounted");
    if (nv < 1) return 1;

    FILE *rf = fopen(ref, "rb");
    if (!rf) return 2;
    fseek(rf, 0, SEEK_END); long n = ftell(rf); fseek(rf, 0, SEEK_SET);
    unsigned char *want = malloc((size_t)n);
    if (fread(want, 1, (size_t)n, rf) != (size_t)n) return 2;
    fclose(rf);

    static const long offs[] = {0, 1, 511, 512, 513, 4096, 4097, 65535,
                                65536, 131071, 196608, 204000, 204700};
    static const int lens[] = {512, 2048, 8192, 65536};
    static unsigned char gotbuf[70000];
    char msg[128];
    for (unsigned i = 0; i < sizeof(offs)/sizeof(offs[0]); ++i) {
        for (unsigned j = 0; j < sizeof(lens)/sizeof(lens[0]); ++j) {
            int len = lens[j];
            if (offs[i] + len > n) len = (int)(n - offs[i]);
            if (len <= 0) continue;
            uint32_t got = 0;
            int r = fs_pread("0:/BIG.BIN", (uint64_t)offs[i], gotbuf,
                             (uint32_t)len, &got);
            snprintf(msg, sizeof(msg), "fat_pread off=%ld len=%d", offs[i], len);
            CHECK(r == 0 && got == (uint32_t)len &&
                  !memcmp(gotbuf, want + offs[i], (size_t)len), msg);
        }
    }
    /* 整文件读也要一致 */
    uint32_t got = 0;
    unsigned char *full = malloc((size_t)n + 4096);
    int r = fs_read_file("0:/BIG.BIN", full, (uint32_t)n + 4096, &got);
    CHECK(r == 0 && got == (uint32_t)n && !memcmp(full, want, (size_t)n),
          "full file read matches reference");
    free(full);
    printf("\nfat_pread: %s (%d checks, %d failure(s))\n",
           failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
