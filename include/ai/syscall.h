#ifndef AI_SYSCALL_H
#define AI_SYSCALL_H

/* ==========================================================================
 * AI OS 用户态 ABI（内核与交叉编译出的用户程序共用）
 *   syscall 指令，rax = 调用号，参数按 SysV AMD64：rdi/rsi/rdx/r10/r8...
 *   （syscall 会破坏 rcx/r11；第 4 个用户参数必须放 r10），返回值 rax。
 *   内核入口把 r10 转到 C 调用约定的第 5 参数，故最多 4 个 ABI 参数。
 * ========================================================================== */
#include <stdint.h>

#define AI_SYS_WRITE   0u   /* (fd, const char *buf, uint64_t len) -> 写入字节数 */
#define AI_SYS_EXIT    1u   /* (status) 不返回 */
#define AI_SYS_SBRK    2u   /* (int64_t inc) -> 旧 break；按页映射用户堆 */
#define AI_SYS_YIELD   3u   /* 主动让出 CPU */
#define AI_SYS_GETPID  4u   /* () -> pid */
#define AI_SYS_OPEN    5u   /* (const char *path, int flags, int mode) -> fd */
#define AI_SYS_CLOSE   6u   /* (fd) -> 0 */
#define AI_SYS_READ    7u   /* (fd, void *buf, uint64_t len) -> 实际读字节数 */
#define AI_SYS_LSEEK   8u   /* (fd, int64_t off, int whence) -> 新偏移 */
#define AI_SYS_FSTAT   9u   /* (fd, struct ai_user_stat *out) -> 0 */
#define AI_SYS_CLOCK  10u   /* (clk_id, struct ai_timespec *out) -> 单调纳秒 */
#define AI_SYS_MMAP   11u   /* (fd, uint64_t off, uint64_t len, int prot) -> 虚拟地址 */
#define AI_SYS_MUNMAP 12u   /* (uint64_t addr, uint64_t len) -> 0 */
#define AI_SYS_THREAD 13u   /* (fn, arg, 0) -> tid：在当前进程地址空间内创建真线程 */
#define AI_SYS_XCR0   14u   /* () -> XCR0 位掩码（0 表示 AVX 不可用） */
#define AI_SYS_FUTEX  15u   /* (uint32_t *uaddr, int op, uint32_t val, int nr_wake) */
#define AI_SYS_TEXIT  16u   /* (status) 只结束当前线程，不返回 */
#define AI_SYS_MSYNC  17u   /* (addr, len, 0) -> 写回的脏页数 */
#define AI_SYS_FLUSH  18u   /* () 全局页缓存写回 -> 写回的脏页数 */

#define AI_FUTEX_WAIT     0
#define AI_FUTEX_WAKE     1
#define AI_FUTEX_WAKE_ALL 0x7fffffff
/* FUTEX_WAIT 返回 1 表示 uaddr 的值已变（不必睡），调用方应重新检查条件 */

#define AI_O_RDONLY  0
#define AI_O_WRONLY  1
#define AI_O_RDWR    2
#define AI_O_CREAT   0x40

#define AI_PROT_READ   1
#define AI_PROT_WRITE  2
#define AI_PROT_EXEC   4
#define AI_PROT_SHARED 8    /* 共享页缓存：多进程/线程映射同一物理页，写回文件 */

#define AI_CLOCK_MONOTONIC 1
#define AI_CLOCK_REALTIME  0

struct ai_user_stat {
    uint64_t size;
    uint32_t mode;          /* 1 = 目录，0 = 普通文件 */
    uint32_t reserved;
};

struct ai_timespec {
    uint64_t tv_sec;
    uint64_t tv_nsec;
};

static inline uint64_t ai_syscall0(uint64_t n)
{
    uint64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n) : "rcx", "r11", "memory");
    return r;
}

#ifdef AI_HOST_SYSCALL_STUB
/* 宿主回归：把 syscall 内联汇编替换为可观测的桩（仅测试编译期启用） */
uint64_t ai_host_syscall3(uint64_t n, uint64_t a, uint64_t b, uint64_t c);
#define ai_syscall3 ai_host_syscall3
#else
static inline uint64_t ai_syscall3(uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t r;
    __asm__ volatile("syscall"
                     : "=a"(r)
                     : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return r;
}
#endif

/* 第 4 个 ABI 参数走 r10（syscall 指令的 rcx 被破坏） */
static inline uint64_t ai_syscall4(uint64_t n, uint64_t a, uint64_t b,
                                   uint64_t c, uint64_t d)
{
    uint64_t r;
    register uint64_t r10 __asm__("r10") = d;
    __asm__ volatile("syscall"
                     : "=a"(r)
                     : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return r;
}

#endif
