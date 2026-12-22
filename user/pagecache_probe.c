/* ==========================================================================
 * P23 实机探针：共享页缓存 + 写回
 * 在 ring3 用标准 mmap(MAP_SHARED)/msync 走完整链路：
 *   共享只读挂页 -> 首次写 #PF 标脏 -> msync 经 fs_pwrite 真正落盘 ->
 *   独立 fd 读回校验 -> 第二次 mmap 命中同一缓存页（内核打印命中行）
 * 与 tools/test_pagecache.c（内核态 35 项回归）互补，由 ci-cross-check.sh
 * 编进 gguf_infer.elf 目标 ABI，CI 冒烟升为硬断言。
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <ai/syscall.h>

#define PC_LEN 4096

int ai_pagecache_run(const char *path)
{
    static unsigned char ref[PC_LEN];
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("p23: open failed: %s\n", path); return -1; }
    ssize_t n = read(fd, ref, PC_LEN);
    if (n != PC_LEN) { printf("p23: short read %ld\n", (long)n); close(fd); return -2; }
    if (memcmp(ref, "AIOS_P23_PAGECACHE_V1", 21)) {
        printf("p23: bad magic in %s\n", path); close(fd); return -3;
    }

    unsigned char *p1 = (unsigned char *)mmap(0, PC_LEN, PROT_READ | PROT_WRITE,
                                              MAP_SHARED, fd, 0);
    if (p1 == MAP_FAILED || !p1) { printf("p23: shared mmap failed\n"); close(fd); return -4; }
    volatile unsigned char sink = p1[0];       /* 触发首次补页 */
    (void)sink;
    if (memcmp(p1, ref, PC_LEN)) {
        printf("p23: shared page content mismatch\n"); return -5;
    }

    p1[64] = 0xa5;                             /* 写 #PF：共享缓存页标脏 */
    int wb = msync(p1, PC_LEN, 0);
    printf("P23 pagecache: msync wrote back %d page(s)\n", wb);
    if (wb < 1) { printf("p23: msync wrote back nothing\n"); return -6; }

    /* 独立 fd 从头读，确认脏字节真的写进了磁盘文件 */
    int rd = open(path, O_RDONLY);
    unsigned char back = 0;
    if (rd >= 0) {
        if (lseek(rd, 64, SEEK_SET) == 64) {
            ssize_t got = read(rd, &back, 1);
            if (got != 1) back = 0;
        }
        close(rd);
    }
    printf("P23 pagecache: disk byte[64]=0x%x\n", (unsigned)back);
    if (back != 0xa5) { printf("p23: writeback not visible on disk\n"); return -7; }

    /* 第二次映射：不同 VA、同一文件同一偏移，应命中全局缓存的同一物理页 */
    unsigned char *p2 = (unsigned char *)mmap(0, PC_LEN, PROT_READ,
                                              MAP_SHARED, fd, 0);
    if (p2 == MAP_FAILED || !p2 || p2 == p1) {
        printf("p23: second shared mmap failed\n"); return -8;
    }
    volatile unsigned char hit = p2[64];
    if (hit != 0xa5) { printf("p23: cache hit page has stale byte\n"); return -9; }
    int flush = (int)ai_syscall0(AI_SYS_FLUSH);
    munmap(p2, PC_LEN);
    munmap(p1, PC_LEN);
    close(fd);
    printf("P23 pagecache: cache hit shared byte=0x%x flush=%d\n",
           (unsigned)hit, flush);
    printf("AI OS page cache: PASS (shared mmap + write #PF + msync writeback + cache hit)\n");
    return 0;
}
