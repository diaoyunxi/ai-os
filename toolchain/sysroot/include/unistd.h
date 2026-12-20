#ifndef _AI_UNISTD_H
#define _AI_UNISTD_H
#ifdef __cplusplus
extern "C" {
#endif
#include <sys/types.h>
#include <stdint.h>
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
ssize_t write(int fd, const void *buf, size_t n);
ssize_t read(int fd, void *buf, size_t n);
int     close(int fd);
off_t   lseek(int fd, off_t off, int whence);
void   *sbrk(intptr_t inc);
pid_t   getpid(void);
int     isatty(int fd);
/* 上游 ggml.c 调试反追踪路径的 POSIX 声明；AI OS 无进程概念，
   由 user/ggml_base_compat.c 提供如实失败的实现。 */
int     pipe(int fds[2]);
int     fork(void);
int     execlp(const char *file, const char *arg, ...);
int     getcpu(unsigned *cpu, unsigned *node);
int     sched_yield(void);
long    syscall(long num, ...);
unsigned int sleep(unsigned int sec);
int     usleep(unsigned long usec);
int     access(const char *path, int mode);
long    sysconf(int name);
#define _SC_PAGE_SIZE      30
#define _SC_PHYS_PAGES     85
#define _SC_NPROCESSORS_ONLN 84
#define _SC_NPROCESSORS_CONF 83
int     chdir(const char *path);
char   *getcwd(char *buf, size_t n);
void    _exit(int status) __attribute__((noreturn));
#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1
#ifdef __cplusplus
}
#endif
#endif
