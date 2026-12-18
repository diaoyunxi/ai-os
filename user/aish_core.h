#ifndef AI_AISH_CORE_H
#define AI_AISH_CORE_H

/* ==========================================================================
 * AI Shell (aish) —— 仿 zsh 交互语义的可移植核心
 *
 * 纯 C、只依赖 <stdint.h>：既可编入 AI OS 内核（freestanding），也可用
 * x86_64-ai-elf-gcc 交叉编译成用户态 ELF（user/shell.c 提供 libc 适配层）。
 * 不依赖 fork/exec（AI OS 尚无进程调度器），命令执行通过 hooks 回调。
 *
 * 支持的 zsh 风格特性：
 *   行编辑（左右/Home/End/退格/Delete/ANSI 转义）、历史（↑↓ / !! / !n /
 *   !-n / !前缀 / ^旧^新）、Tab 补全、变量与 $?、别名、glob、
 *   管道 |、重定向 > >>、&& || ;、引号/转义/注释、cd/pwd、source、
 *   zsh 风格 PROMPT 转义（%n %m %~ %#）。
 * ========================================================================== */
#include <stdint.h>

#define AISH_LINE_MAX   256
#define AISH_ARGC_MAX   24
#define AISH_HIST_MAX   64
#define AISH_VAR_MAX    32
#define AISH_ALIAS_MAX  24
#define AISH_NAME_MAX   64
#define AISH_PATH_MAX   128
#define AISH_OUT_CAP    8192

struct aish_hooks {
    void *ctx;
    /* 终端输出（提示符、回显、命令输出） */
    void (*out)(void *ctx, const char *s);
    /* 行编辑逐字符回显（只走串口，不画图形控制台）；可为 NULL */
    void (*echo)(void *ctx, const char *s);
    /* 图形控制台整行重绘；可为 NULL */
    void (*redraw)(void *ctx, const char *prompt, const char *line, uint32_t cursor);
    /* 外部命令分派：stdin_data 为管道上游输出；结果写 out_buf */
    int  (*builtin)(void *ctx, const char *argv[], int argc,
                    const char *stdin_data, char *out_buf, uint32_t cap,
                    uint32_t *out_len);
    /* Tab 补全候选（cmdpos=1 表示补全命令名） */
    int  (*complete)(void *ctx, const char *prefix, char names[][AISH_NAME_MAX],
                     int max, int cmdpos);
    /* glob 展开（* 与 ?）；返回候选路径数，0 表示无匹配 */
    int  (*glob)(void *ctx, const char *pattern, char names[][AISH_PATH_MAX], int max);
    int  (*file_read)(void *ctx, const char *path, char *buf, uint32_t cap, uint32_t *got);
    int  (*file_write)(void *ctx, const char *path, const char *data,
                       uint32_t len, int append);
    void (*history_save)(void *ctx, const char *text);
    int  (*history_load)(void *ctx, char *buf, uint32_t cap);
    /* 命令是否存在（供 which / 补全） */
    int  (*command_exists)(void *ctx, const char *name);
};

void        aish_init(const struct aish_hooks *hooks);
void        aish_feed(uint8_t c);          /* 逐字节输入，含 ANSI 转义 */
void        aish_insert(const char *s);    /* IME / UTF-8 文本插入 */
int         aish_run_line(const char *line); /* 执行一行，返回退出码 */
void        aish_prompt(void);
const char *aish_var(const char *name);
int         aish_set_var(const char *name, const char *value);
const char *aish_cwd(void);
int         aish_history_count(void);
const char *aish_history_at(int i);
/* 供宿主做诊断 / 序列化 */
void        aish_history_text(char *buf, uint32_t cap);
void        aish_load_history_text(const char *text);
extern const char *const aish_builtin_names[];
extern const int aish_builtin_count;

#endif
