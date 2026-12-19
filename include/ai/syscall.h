#ifndef AI_SYSCALL_H
#define AI_SYSCALL_H

/* ==========================================================================
 * AI OS 用户态 ABI（内核与交叉编译出的用户程序共用）
 *   syscall 指令，rax = 调用号，参数按 SysV AMD64：rdi/rsi/rdx/...
 *   （syscall 会破坏 rcx/r11；若使用第 4 个参数须改放 r10），返回值 rax。
 * ========================================================================== */
#include <stdint.h>

#define AI_SYS_WRITE  0u   /* (fd, const char *buf, uint64_t len) -> 写入字节数 */
#define AI_SYS_EXIT   1u   /* (status) 不返回；当前实现为停机 */
#define AI_SYS_SBRK   2u   /* (int64_t inc) -> 旧 break；按页映射用户堆 */
#define AI_SYS_YIELD  3u   /* 主动让出 CPU */
#define AI_SYS_GETPID 4u   /* () -> pid */

static inline uint64_t ai_syscall0(uint64_t n)
{
    uint64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n) : "rcx", "r11", "memory");
    return r;
}

static inline uint64_t ai_syscall3(uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t r;
    __asm__ volatile("syscall"
                     : "=a"(r)
                     : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return r;
}

#endif /* AI_SYSCALL_H */
