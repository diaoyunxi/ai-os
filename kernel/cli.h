#ifndef AI_KERNEL_CLI_H
#define AI_KERNEL_CLI_H
#include <stdint.h>
#include <ai/boot_info.h>

void cli_init(const struct ai_boot_info *bi);
void cli_poll(void);
void cli_feed(uint8_t c);
void cli_print(const char *s);
void cli_set_ime(int on);
/* 供 shell 调用的内核命令分派，返回退出码 */
int  cli_execute(const char *argv[], int argc);
int  cli_ime(void);

#endif
