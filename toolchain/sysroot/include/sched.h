#ifndef _AI_SCHED_H
#define _AI_SCHED_H
/* P15：上游 ggml-cpu.c 的 NUMA/线程优先级路径需要 <sched.h>。
   用自有头取代宿主 sched.h，避免它把 glibc 的 struct timespec 带进来
   与 AI OS sysroot time.h 重定义。AI OS 单核无调度策略/亲和 API，
   实现都在 user/ggml_base_compat.c 中如实降级。 */
#ifdef __cplusplus
extern "C" {
#endif
#include <stddef.h>
#include <stdint.h>
#define SCHED_OTHER 0
#define SCHED_FIFO  1
#define SCHED_RR    2
#define SCHED_BATCH 3
#define SCHED_IDLE  5
struct sched_param { int sched_priority; };
int sched_setscheduler(int pid, int policy, const struct sched_param *p);
int sched_getaffinity(int pid, size_t sz, void *mask);
int sched_setaffinity(int pid, size_t sz, const void *mask);

#define CPU_SETSIZE 1024
#define __AI_CPU_BITS (CPU_SETSIZE / (8 * (int)sizeof(unsigned long)))
typedef struct { unsigned long __bits[__AI_CPU_BITS]; } cpu_set_t;
static inline void CPU_ZERO_S(size_t sz, cpu_set_t *s) {
    unsigned char *p = (unsigned char *)s;
    for (size_t i = 0; i < sz; ++i) p[i] = 0;
}
static inline void CPU_ZERO(cpu_set_t *s) { CPU_ZERO_S(sizeof(*s), s); }
static inline void CPU_SET_S(int c, size_t sz, cpu_set_t *s) {
    if ((unsigned)c < sz * 8)
        ((unsigned char *)s)[c / 8] |= (unsigned char)(1u << (c % 8));
}
static inline void CPU_SET(int c, cpu_set_t *s) { CPU_SET_S(c, sizeof(*s), s); }
static inline void CPU_CLR_S(int c, size_t sz, cpu_set_t *s) {
    if ((unsigned)c < sz * 8)
        ((unsigned char *)s)[c / 8] &= (unsigned char)~(1u << (c % 8));
}
static inline int CPU_ISSET_S(int c, size_t sz, cpu_set_t *s) {
    if ((unsigned)c >= sz * 8) return 0;
    return (((unsigned char *)s)[c / 8] >> (c % 8)) & 1;
}
static inline int CPU_ISSET(int c, cpu_set_t *s) { return CPU_ISSET_S(c, sizeof(*s), s); }
static inline int CPU_COUNT_S(size_t sz, const cpu_set_t *s) {
    int n = 0; const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < sz; ++i) for (int b = 0; b < 8; ++b) n += (p[i] >> b) & 1;
    return n;
}
#define CPU_ALLOC_SIZE(n) ((size_t)(((n) + 7) / 8))
static inline cpu_set_t *CPU_ALLOC(int n) {
    (void)n; return (cpu_set_t *)0;   /* 单核：动态 cpuset 不使用，如实失败 */
}
static inline void CPU_FREE(cpu_set_t *s) { (void)s; }
#ifdef __cplusplus
}
#endif
#endif
