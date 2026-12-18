#ifndef AI_KERNEL_CONSOLE_H
#define AI_KERNEL_CONSOLE_H

#include <stdint.h>

void console_init(void);
void console_putc(char c);
void console_puts(const char *s);
void console_put_hex(uint64_t v);
void console_put_u64(uint64_t v);
void console_serial_write(const char *s, uint64_t n);

/* 运行时日志汇聚：注册后所有控制台输出（含启动期）都会交给 sink。
   持久化层用它把日志写进启动设备的对应分区。 */
typedef void (*console_sink_t)(const char *s, uint32_t n);
void console_set_sink(console_sink_t fn);

#endif
