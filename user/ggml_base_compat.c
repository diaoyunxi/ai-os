/* ==========================================================================
 * P14/P15：上游 ggml-base 与 ggml-cpu 后端在本系统所需的少量 POSIX 桩
 *
 * 上游 ggml.c / ggml-alloc.c / ggml-backend.cpp / ggml-cpu.c / ops.cpp
 * 编到 AI OS 目标 ABI 后，
 * 只剩这些「Linux 调试/进程/对齐分配」符号和 meta 后端查询符号缺失。
 * 它们都不在本系统要用的计算图构建与量化入口路径上：
 *   - ggml_print_backtrace() 会 fork/exec gdb，裸机无进程概念
 *   - ggml_aligned_malloc() 的 posix_memalign 用 malloc+手工对齐替代
 *   - meta 后端（ggml-backend-meta.cpp，2767 行）尚未接入，查询一律返回 false
 *
 * 所有桩都如实返回「不支持/失败」，不伪造成功；调用方（上游代码）会走
 * 自己的 fallback 分支。未修改任何 vendored 上游源码。
 * ========================================================================== */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "ggml.h"
#include "ggml-backend.h"

/* --- ggml_print_backtrace() 的依赖：无进程/无 gdb，全部失败路径 --- */
int backtrace(void **buf, int n) { (void)buf; (void)n; return 0; }
void backtrace_symbols_fd(void *const *buf, int n, int fd)
{ (void)buf; (void)n; (void)fd; }
int pipe(int fds[2]) { (void)fds; return -1; }
int fork(void) { return -1; }
int execlp(const char *file, const char *arg, ...) { (void)file; (void)arg; return -1; }
int prctl(int op, ...) { (void)op; return -1; }
int waitpid(int pid, int *st, int opt) { (void)pid; (void)st; (void)opt; return -1; }
ssize_t getline(char **line, size_t *cap, FILE *f)
{ (void)line; (void)cap; (void)f; return -1; }

/* --- ggml_aligned_malloc()：无 posix_memalign，用 malloc + 手工对齐 --- */
int posix_memalign(void **out, size_t align, size_t size)
{
    if (!out || !align || (align & (align - 1)) || align > 64) return 22 /* EINVAL */;
    /* sysroot malloc 以 64 字节为粒度，返回值天然 64 对齐；直接复用即可，
       ggml_aligned_free() 的 free(ptr) 仍是合法的 malloc 指针。 */
    void *p = malloc(size);
    if (!p) return 12 /* ENOMEM */;
    if ((uintptr_t)p & (align - 1)) { free(p); return 22; }
    *out = p;
    return 0;
}

/* --- 上游 ggml.c 里有个 fflush 的调试输出，sysroot 提供 --- */

/* ---------------- P15：ggml-cpu 后端的 Linux 系统查询/亲和面 ----------------
 * AI OS 单核、无 SMP / NUMA / 调度策略 / /proc / /sys。上游 ggml-cpu.c 的
 * NUMA 初始化与 threadpool 优先级路径会调用下面这些符号；本系统的探针
 * 只走 n_threads=1 的同步执行分支，因此这些桩都如实降级：
 *   - 查询类返回「单 CPU / 无额外内存信息」
 *   - 设置类接受但不做（单核上等价于已生效）或返回失败让上游走 fallback
 * 不伪造多核、不伪造 NUMA 拓扑。未修改任何 vendored 上游源码。
 */
#include <sched.h>
#include <syscall.h>
#include <pthread.h>

long sysconf(int name)
{
    switch (name) {
        case _SC_PAGE_SIZE:                             return 4096;
        case _SC_NPROCESSORS_ONLN: case _SC_NPROCESSORS_CONF: return 1;
        case _SC_PHYS_PAGES:    return 0;  /* 用户态无物理内存查询接口 */
        default:                return -1;
    }
}
long syscall(long num, ...)
{
    /* SYS_getcpu 的兜底：AI OS 只有 CPU0 / node0，但无系统调用号语义，
       如实返回 -1 让上游走它自己的错误处理。 */
    (void)num; return -1;
}
int getcpu(unsigned *cpu, unsigned *node)
{
    if (cpu)  *cpu  = 0;
    if (node) *node = 0;
    return 0;
}
int sched_setscheduler(int pid, int policy, const struct sched_param *p)
{ (void)pid; (void)policy; (void)p; return -1; }
int pthread_setschedparam(pthread_t t, int policy, const struct sched_param *p)
{ (void)t; (void)policy; (void)p; return -1; }
int pthread_getaffinity_np(pthread_t t, size_t sz, void *mask)
{ (void)t; if (sz && mask) *(unsigned char *)mask = 1; return 0; }
int pthread_setaffinity_np(pthread_t t, size_t sz, const void *mask)
{ (void)t; (void)sz; (void)mask; return 0; }
int sched_yield(void) { return 0; }
