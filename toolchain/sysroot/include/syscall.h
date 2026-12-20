#ifndef _AI_SYSCALL_H
#define _AI_SYSCALL_H
/* P15：上游 ggml-cpu.c 在 __gnu_linux__ 下 include <syscall.h>，
   为 getcpu 兜底取 SYS_getcpu。避免宿主 syscall.h 引入 glibc 头链。 */
#ifdef __cplusplus
extern "C" {
#endif
#define SYS_getcpu 309
long syscall(long num, ...);
#ifdef __cplusplus
}
#endif
#endif
