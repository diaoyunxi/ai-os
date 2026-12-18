/* ==========================================================================
 * AI Shell 内核桥接：把 aish 核心的 hooks 接到内核 CLI / 文件系统 / 持久化。
 *   out      -> 串口 + 图形控制台 + 日志 sink（管道捕获时只走日志）
 *   echo     -> 行编辑回显（串口）
 *   redraw   -> 图形控制台整行重绘
 *   builtin  -> cli_execute（内核命令分派，输出被捕获用于管道/重定向）
 *   complete -> 命令名 / 卷内路径补全；glob -> fs_list 通配符
 *   file_*   -> fs_read_file / fs_write_file（相对路径按 cwd 解析）
 *   history  -> 持久化卷 AIOS.HIS
 * ========================================================================== */
#include <stdint.h>
#include <ai/fs.h>
#include <ai/persist.h>
#include "shell.h"
#include "cli.h"
#include "console.h"
#include "fb.h"
#include "../user/aish_core.h"

static char     cap_buf[AISH_OUT_CAP];
static uint32_t cap_len;
static int      cap_on;
static const char *g_pipe_in;

static uint32_t sl(const char *s)
{ uint32_t n = 0; while (s[n]) ++n; return n; }
static void cp(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }
static int eq(const char *a, const char *b)
{ while (*a && *b) { if (*a != *b) return 0; ++a; ++b; } return *a == *b; }
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static int ci_prefix(const char *s, const char *p)
{ while (*p) { if (lower(*s) != lower(*p)) return 0; ++s; ++p; } return 1; }
static uint32_t scpy(char *d, uint32_t cap, const char *s)
{
    uint32_t n = 0;
    while (*s && n + 1 < cap) d[n++] = *s++;
    if (cap) d[n] = 0;
    return n;
}

void shell_out(const char *s)
{
    console_puts(s);                     /* 同时进入持久化日志 sink */
    if (cap_on) {
        uint32_t n = sl(s);
        if (cap_len + n + 1 < sizeof(cap_buf)) {
            cp(cap_buf + cap_len, s, n);
            cap_len += n;
            cap_buf[cap_len] = 0;
        }
        return;                          /* 管道/重定向：不画图形控制台 */
    }
    if (fb_ready()) fb_puts(s);
}

static void sh_out(void *ctx, const char *s)
{ (void)ctx; shell_out(s); }
static void sh_echo(void *ctx, const char *s)
{ (void)ctx; console_puts(s); }

static void sh_redraw(void *ctx, const char *prompt, const char *ln, uint32_t cursor)
{
    (void)ctx; (void)cursor;
    if (!fb_ready()) return;
    uint32_t row = fb_line();
    fb_clear_line(row);
    fb_move_to_line(row);
    fb_set_fg(0x0080ff80u);
    fb_puts(prompt);
    fb_set_fg(0x00f0f0f0u);
    fb_puts(ln);
    fb_move_to_line(row);
}

const char *shell_pipe_input(void) { return g_pipe_in; }

/* ---------------- 路径解析 ---------------- */
int shell_resolve_path(const char *path, char *out, uint32_t cap)
{
    uint32_t i = 0;
    for (; path[i]; ++i) if (path[i] == ':') break;
    if (path[i] == ':') return scpy(out, cap, path) ? 0 : -1;
    const char *cwd = aish_cwd();
    uint32_t n = scpy(out, cap, cwd);
    uint32_t cl = n;
    if (n && out[n - 1] != '/' && n + 1 < cap) out[n++] = '/';
    (void)cl;
    for (const char *p = path; *p && n + 1 < cap; ++p) out[n++] = *p;
    if (cap) out[n] = 0;
    return 0;
}

/* ---------------- 命令分派（捕获输出） ---------------- */
static int sh_builtin(void *ctx, const char *argv[], int argc,
                      const char *stdin_data, char *out_buf, uint32_t cap,
                      uint32_t *out_len)
{
    (void)ctx;
    cap_on = 1; cap_len = 0; cap_buf[0] = 0;
    g_pipe_in = stdin_data;
    int rc = cli_execute(argv, argc);
    g_pipe_in = (const char *)0;
    cap_on = 0;
    uint32_t n = cap_len < cap - 1 ? cap_len : cap - 1;
    if (n) cp(out_buf, cap_buf, n);
    out_buf[n] = 0;
    *out_len = n;
    return rc;
}

/* ---------------- 命令名与补全 ---------------- */
static const char *const kcmds[] = {
    "help", "clear", "info", "settings", "set", "net", "arp", "dns", "ping",
    "ifconfig", "dhcp", "wifi", "disks", "parts", "vols", "ls", "cat",
    "write", "rm", "fsstat", "fstest", "selftest", "persist", "fontsize", "ime",
    "echo", "cd", "pwd", "history", "alias", "unalias", "export", "env",
    "unset", "source", ".", "which", "jobs", "fg", "bg", "exit", "true",
    "false", ":", "setopt", "print", "printf"
};
static const int kcmd_count = (int)(sizeof(kcmds) / sizeof(kcmds[0]));

static int sh_command_exists(void *ctx, const char *name)
{
    (void)ctx;
    for (int i = 0; i < kcmd_count; ++i) if (eq(kcmds[i], name)) return 1;
    return 0;
}

/* 通配符匹配：* 与 ?，大小写不敏感 */
static int wild(const char *pat, const char *s)
{
    while (*pat) {
        if (*pat == '*') {
            ++pat;
            if (!*pat) return 1;
            for (const char *p = s; ; ++p) {
                if (wild(pat, p)) return 1;
                if (!*p) break;
            }
            return 0;
        }
        if (!*s) return 0;
        if (*pat != '?' && lower(*pat) != lower(*s)) return 0;
        ++pat; ++s;
    }
    return !*s;
}

struct glob_ctx {
    char dir[AISH_PATH_MAX];
    char names[24][AISH_PATH_MAX];
    int  n, max;
};

static const char *g_match_pat;
static int g_match_wild;

static int match_cb(const char *name, uint32_t size, int is_dir, void *ctx)
{
    struct glob_ctx *g = ctx;
    (void)size; (void)is_dir;
    if (g->n >= g->max || !g_match_pat) return 0;
    int ok = g_match_wild ? wild(g_match_pat, name) : ci_prefix(name, g_match_pat);
    if (!ok) return 0;
    uint32_t n = scpy(g->names[g->n], AISH_PATH_MAX, g->dir);
    for (const char *p = name; *p && n + 1 < AISH_PATH_MAX; ++p)
        g->names[g->n][n++] = *p;
    g->names[g->n][n] = 0;
    ++g->n;
    return 0;
}

/* 拆 "<dir>/<base>"，dir 含结尾 '/'；返回 base 在 pattern 中的偏移 */
static uint32_t split_path(const char *pattern, char *dir, uint32_t cap)
{
    uint32_t last = 0;
    for (uint32_t i = 0; pattern[i]; ++i) if (pattern[i] == '/') last = i + 1;
    if (!last) { dir[0] = 0; return 0; }
    uint32_t n = 0;
    for (uint32_t i = 0; i < last && n + 1 < cap; ++i) dir[n++] = pattern[i];
    dir[n] = 0;
    return last;
}

static int collect_names(const char *dir, const char *pat, int wildmode,
                         struct glob_ctx *g, int max)
{
    g->n = 0; g->max = max < 24 ? max : 24;
    scpy(g->dir, sizeof(g->dir), dir);
    if (!g->dir[0]) return 0;
    g_match_pat = pat;
    g_match_wild = wildmode;
    fs_list(g->dir, match_cb, g);
    g_match_pat = (const char *)0;
    return g->n;
}

static int sh_glob(void *ctx, const char *pattern, char names[][AISH_PATH_MAX], int max)
{
    (void)ctx; (void)names; (void)max;
    char full[AISH_PATH_MAX];
    if (shell_resolve_path(pattern, full, sizeof(full))) return 0;
    char dir[AISH_PATH_MAX];
    uint32_t base = split_path(full, dir, sizeof(dir));
    struct glob_ctx g;
    int n = collect_names(dir, full + base, 1, &g, max);
    for (int i = 0; i < n && i < max; ++i)
        scpy(names[i], AISH_PATH_MAX, g.names[i]);
    return n;
}

/* ---------------- 补全 ---------------- */
static int sh_complete(void *ctx, const char *prefix,
                       char names[][AISH_NAME_MAX], int max, int cmdpos)
{
    (void)ctx;
    int n = 0;
    if (cmdpos) {
        for (int i = 0; i < kcmd_count && n < max; ++i)
            if (ci_prefix(kcmds[i], prefix))
                scpy(names[n++], AISH_NAME_MAX, kcmds[i]);
        return n;
    }
    char full[AISH_PATH_MAX];
    if (shell_resolve_path(prefix, full, sizeof(full))) return 0;
    char dir[AISH_PATH_MAX];
    uint32_t base = split_path(full, dir, sizeof(dir));
    struct glob_ctx g;
    int got = collect_names(dir, full + base, 0, &g, max);
    for (int i = 0; i < got && n < max; ++i)
        scpy(names[n++], AISH_NAME_MAX, g.names[i]);
    return n;
}

/* ---------------- 文件读写（重定向 / source） ---------------- */
static int sh_file_read(void *ctx, const char *path, char *buf, uint32_t cap, uint32_t *got)
{
    (void)ctx;
    char full[AISH_PATH_MAX];
    if (shell_resolve_path(path, full, sizeof(full))) return -1;
    if (fs_read_file(full, buf, cap - 1, got)) return -1;
    buf[*got] = 0;
    return 0;
}

static int sh_file_write(void *ctx, const char *path, const char *data,
                         uint32_t len, int append)
{
    (void)ctx;
    char full[AISH_PATH_MAX];
    if (shell_resolve_path(path, full, sizeof(full))) return -1;
    if (!append) return fs_write_file(full, data, len, 1);
    static char old[AISH_OUT_CAP];
    uint32_t got = 0;
    if (fs_read_file(full, old, sizeof(old) - 1, &got)) got = 0;
    if (got + len + 1 >= sizeof(old)) {
        /* 保留尾部，保证追加内容完整 */
        uint32_t keep = sizeof(old) - len - 1;
        for (uint32_t i = 0; i < keep; ++i) old[i] = old[got - keep + i];
        got = keep;
    }
    for (uint32_t i = 0; i < len && got + 1 < sizeof(old); ++i) old[got++] = data[i];
    old[got] = 0;
    return fs_write_file(full, old, got, 1);
}

static void sh_history_save(void *ctx, const char *text)
{ (void)ctx; persist_save_history(text); }

static int sh_history_load(void *ctx, char *buf, uint32_t cap)
{ (void)ctx; return persist_load_history(buf, cap, (uint32_t *)0); }

/* ---------------- 初始化 ---------------- */
void shell_init(void)
{
    struct aish_hooks h;
    for (uint32_t i = 0; i < sizeof(h); ++i) ((uint8_t *)&h)[i] = 0;
    h.ctx = (void *)0;
    h.out = sh_out;
    h.echo = sh_echo;
    h.redraw = sh_redraw;
    h.builtin = sh_builtin;
    h.complete = sh_complete;
    h.glob = sh_glob;
    h.file_read = sh_file_read;
    h.file_write = sh_file_write;
    h.history_save = sh_history_save;
    h.history_load = sh_history_load;
    h.command_exists = sh_command_exists;
    cli_print("shell: aish (zsh-like) ready, 历史已加载\n");
    aish_init(&h);
}

void shell_feed(uint8_t c) { aish_feed(c); }
void shell_insert(const char *s) { aish_insert(s); }
