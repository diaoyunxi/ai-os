#ifndef AI_KERNEL_USERCALL_H
#define AI_KERNEL_USERCALL_H
#include <stdint.h>
#include <ai/syscall.h>

void     usercall_on_exit(int pid);
int      usercall_open(const char *path, int flags, int mode);
int      usercall_close(int fd);
int64_t  usercall_read(int fd, void *buf, uint64_t len);
int64_t  usercall_lseek(int fd, int64_t off, int whence);
int      usercall_fstat(int fd, struct ai_user_stat *out);
int      usercall_clock(int clk, struct ai_timespec *out);
uint64_t usercall_clock_ns(void);
uint64_t usercall_mmap(int fd, uint64_t off, uint64_t len, int prot);
int      usercall_munmap(uint64_t addr, uint64_t len);
uint64_t usercall_thread(uint64_t fn, uint64_t arg);
int      usercall_page_fault(uint64_t addr);   /* #PF 按需补页：1=已修复 */
uint64_t usercall_demand_faults(void);
uint64_t usercall_page_pa(uint64_t addr);

#endif
