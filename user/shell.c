/* ==========================================================================
 * AI Shell (aish) —— 用户态 ELF 入口（make cross-user 产出 build/user/shell.elf）
 *
 * 与内核内嵌 shell 共用 user/aish_core.c；本文件只做 libc 适配：
 * 串口/控制台 I/O 落到 sysroot libc 的 write/read（AI_SYS_WRITE）。
 * AI OS 目前还没有用户态加载器与进程调度器，因此内核里运行的是同一份核心
 * 的 hooks 版本（kernel/shell.c）；本 ELF 证明该 shell 可被交叉编译工具链
 * 编译成标准 AI OS 用户态 ELF，加载器就绪后即可直接运行。
 * ========================================================================== */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include "aish_core.h"

static void sh_out(void *ctx, const char *s)
{ (void)ctx; (void)write(1, s, strlen(s)); }
static void sh_echo(void *ctx, const char *s)
{ (void)ctx; (void)write(1, s, strlen(s)); }

static const char *const kcmds[] = {
    "echo", "pwd", "cd", "history", "alias", "unalias", "export", "env",
    "unset", "true", "false", "source", "which", "jobs", "exit", "help",
    "disks", "parts", "vols", "ls", "cat", "settings", "persist"
};

static int sh_complete(void *ctx, const char *prefix,
                       char names[][AISH_NAME_MAX], int max, int cmdpos)
{
    (void)ctx;
    int n = 0;
    if (!cmdpos) return 0;
    size_t plen = strlen(prefix);
    for (unsigned i = 0; i < sizeof(kcmds)/sizeof(kcmds[0]) && n < max; ++i) {
        if (strncmp(kcmds[i], prefix, plen) == 0) {
            strncpy(names[n], kcmds[i], AISH_NAME_MAX - 1);
            names[n][AISH_NAME_MAX - 1] = 0;
            ++n;
        }
    }
    return n;
}

static int sh_command_exists(void *ctx, const char *name)
{
    (void)ctx;
    for (unsigned i = 0; i < sizeof(kcmds)/sizeof(kcmds[0]); ++i)
        if (strcmp(kcmds[i], name) == 0) return 1;
    return 0;
}

/* 历史在用户态进程内存里（内核版本才写 AIOS.HIS 到启动分区） */
static char saved_hist[AISH_HIST_MAX * (AISH_LINE_MAX + 1)];
static void sh_history_save(void *ctx, const char *text)
{ (void)ctx; strncpy(saved_hist, text, sizeof(saved_hist) - 1); saved_hist[sizeof(saved_hist)-1] = 0; }
static int sh_history_load(void *ctx, char *buf, uint32_t cap)
{
    (void)ctx;
    if (!saved_hist[0]) return -1;
    strncpy(buf, saved_hist, cap - 1);
    buf[cap - 1] = 0;
    return 0;
}

/* 外部命令：无进程加载器时给出明确提示，内建命令仍全部可用 */
static int sh_builtin(void *ctx, const char *argv[], int argc,
                      const char *stdin_data, char *out_buf, uint32_t cap,
                      uint32_t *out_len)
{
    (void)ctx; (void)stdin_data;
    const char *msg = "aish: external commands need the AI OS user loader\n";
    if (argc && strcmp(argv[0], "help") == 0)
        msg = "aish (zsh-like): history, glob, pipes, redirects, aliases, vars\n";
    uint32_t n = 0;
    while (msg[n] && n + 1 < cap) { out_buf[n] = msg[n]; ++n; }
    out_buf[n] = 0;
    *out_len = n;
    return 0;
}

int main(void)
{
    struct aish_hooks h;
    memset(&h, 0, sizeof(h));
    h.out = sh_out;
    h.echo = sh_echo;
    h.builtin = sh_builtin;
    h.complete = sh_complete;
    h.history_save = sh_history_save;
    h.history_load = sh_history_load;
    h.command_exists = sh_command_exists;
    aish_init(&h);
    aish_run_line("echo AI Shell ready - cross-compiled user ELF");
    for (;;) {
        char c;
        ssize_t n = read(0, &c, 1);
        if (n <= 0) break;          /* sysroot libc 尚无输入源 */
        aish_feed((uint8_t)c);
    }
    return 0;
}
