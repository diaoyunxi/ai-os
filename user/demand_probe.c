/* ==========================================================================
 * P10 实机探针：ring3 侧验证 mmap 的按需分页
 *
 * 映射 1:/TINY_LL.GGUF 从文件偏移 4096 起的 3 个页，先关闭 fd（VMA 自带
 * 路径副本），再逐页首次访问触发 3 次 #PF；内核补页后原帧返回重跑指令。
 * 映射内容与另一个 fd 的普通 read() 独立基准逐字节比对，验证文件偏移换算、
 * 尾部内容与按需回填的正确性；最后 munmap 回收。
 *
 * 既是宿主回归（tools/test_demand_probe_host.c，用桩模拟 mmap），也交叉进
 * gguf_infer.elf 在 QEMU/OVMF 的 ring3 实跑。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#define DP_PAGES   3
#define DP_LEN     (DP_PAGES * 4096)
#define DP_OFF     4096ULL

int ai_demand_probe(const char *path)
{
    static unsigned char ref[DP_LEN];
    int rd = open(path, O_RDONLY);
    int fd = open(path, O_RDONLY);
    if (rd < 0 || fd < 0) { printf("demand: open failed: %s\n", path); return -1; }
    if (lseek(rd, (off_t)DP_OFF, SEEK_SET) != (off_t)DP_OFF) {
        printf("demand: lseek failed\n"); return -2;
    }
    ssize_t n = read(rd, ref, DP_LEN);
    close(rd);
    if (n != DP_LEN) { printf("demand: reference read short (%ld)\n", (long)n); return -3; }

    unsigned char *p = (unsigned char *)mmap(0, DP_LEN, PROT_READ,
                                             MAP_PRIVATE, fd, (off_t)DP_OFF);
    if (p == MAP_FAILED || !p) { printf("demand: mmap failed\n"); close(fd); return -4; }
    close(fd);                       /* VMA 必须不依赖 fd 生命周期 */

    /* 逐页首次访问：每次都要触发一次 #PF 并由内核补页 */
    volatile unsigned char sink = 0;
    for (int k = 0; k < DP_PAGES; ++k) sink ^= p[k * 4096];
    (void)sink;

    int cmp = memcmp(p, ref, DP_LEN);
    unsigned char first = p[0], last = p[DP_LEN - 1];
    if (cmp) {
        printf("demand: content mismatch at off=%lld\n", (long long)DP_OFF);
        munmap(p, DP_LEN);
        return -5;
    }
    if (munmap(p, DP_LEN)) {
        printf("demand: munmap failed\n");
        return -6;
    }
    printf("AI OS demand paging: PASS (%d pages, file offset %llu, first=%u last=%u)\n",
           DP_PAGES, (unsigned long long)DP_OFF, first, last);
    return 0;
}
