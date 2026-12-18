#ifndef AI_KERNEL_SHELL_H
#define AI_KERNEL_SHELL_H
#include <stdint.h>

/* 内核内嵌的 AI Shell (aish)：与 user/shell.c 共用 user/aish_core.c */
void shell_init(void);
void shell_feed(uint8_t c);
void shell_insert(const char *utf8);
void shell_out(const char *s);      /* cli_print 的统一出口：串口 + 图形 + 日志 sink */
const char *shell_pipe_input(void); /* 管道上游数据，供 cat 等命令消费 */
int  shell_resolve_path(const char *path, char *out, uint32_t cap);

#endif
