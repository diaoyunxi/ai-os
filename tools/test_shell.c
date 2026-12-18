/* AI Shell (aish) 核心 host 语义测试（make test-shell）
 * 直接编译 user/aish_core.c，用内存 hooks 验证 zsh 风格交互语义。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "aish_core.h"

static char OUT[65536];
static uint32_t out_len;
static int failures, checks;
static char last_args[1024];
static char redraw_line[AISH_LINE_MAX];

#define CHECK(c, msg) do { ++checks; if (!(c)) { printf("FAIL: %s\n", msg); ++failures; } \
                           else printf("ok  : %s\n", msg); } while (0)
#define RESET() do { out_len = 0; OUT[0] = 0; last_args[0] = 0; } while (0)
#define HAS(s) (strstr(OUT, (s)) != NULL)

static void t_out(void *ctx, const char *s)
{
    (void)ctx;
    uint32_t n = (uint32_t)strlen(s);
    if (out_len + n + 1 >= sizeof(OUT)) n = sizeof(OUT) - out_len - 1;
    memcpy(OUT + out_len, s, n);
    out_len += n;
    OUT[out_len] = 0;
}
static void t_echo(void *ctx, const char *s) { (void)ctx; (void)s; }
static void t_redraw(void *ctx, const char *p, const char *ln, uint32_t cur)
{ (void)ctx; (void)p; (void)cur; strncpy(redraw_line, ln, sizeof(redraw_line) - 1); }

struct vfile { char name[AISH_PATH_MAX]; char data[AISH_OUT_CAP]; };
static struct vfile files[16];
static int nfiles;
static char hist_mem[AISH_HIST_MAX * (AISH_LINE_MAX + 1)];

static struct vfile *file_find(const char *name)
{
    for (int i = 0; i < nfiles; ++i)
        if (!strcmp(files[i].name, name)) return &files[i];
    return NULL;
}

static int t_builtin(void *ctx, const char *argv[], int argc,
                     const char *in, char *out, uint32_t cap, uint32_t *on)
{
    (void)ctx;
    uint32_t n = 0;
    last_args[0] = 0;
    for (int i = 0; i < argc; ++i) {
        strncat(last_args, argv[i], sizeof(last_args) - strlen(last_args) - 2);
        strncat(last_args, " ", sizeof(last_args) - strlen(last_args) - 2);
    }
    if (argc && !strcmp(argv[0], "falsecmd")) { out[0] = 0; *on = 0; return 1; }
    const char *p = "K:";
    while (*p && n + 1 < cap) out[n++] = *p++;
    if (argc) {
        p = argv[0];
        while (*p && n + 1 < cap) out[n++] = *p++;
    }
    if (n + 1 < cap) out[n++] = '\n';
    if (in && *in) {
        p = "P:";
        while (*p && n + 1 < cap) out[n++] = *p++;
        p = in;
        while (*p && n + 1 < cap) out[n++] = *p++;
    }
    out[n] = 0;
    *on = n;
    return 0;
}

static const char *const cmd_names[] = {
    "echo", "pwd", "cd", "history", "alias", "unalias", "export", "env",
    "unset", "true", "false", "source", "which", "jobs", "exit",
    "kernel_cmd", "falsecmd"
};
static const char *const glob_names[] = {
    "0:/A.TXT", "0:/B.TXT", "0:/SUBDIR"
};

static int ci_pref(const char *s, const char *p)
{ return strncasecmp(s, p, strlen(p)) == 0; }

static int t_complete(void *ctx, const char *prefix,
                      char names[][AISH_NAME_MAX], int max, int cmdpos)
{
    (void)ctx;
    int n = 0;
    if (cmdpos) {
        for (unsigned i = 0; i < sizeof(cmd_names)/sizeof(cmd_names[0]) && n < max; ++i)
            if (ci_pref(cmd_names[i], prefix)) strncpy(names[n++], cmd_names[i], AISH_NAME_MAX - 1);
    } else {
        for (unsigned i = 0; i < sizeof(glob_names)/sizeof(glob_names[0]) && n < max; ++i)
            if (ci_pref(glob_names[i], prefix))
                strncpy(names[n++], glob_names[i], AISH_NAME_MAX - 1);
    }
    return n;
}

static int wild(const char *pat, const char *s)
{
    while (*pat) {
        if (*pat == '*') { ++pat; if (!*pat) return 1;
            for (const char *p = s; ; ++p) { if (wild(pat, p)) return 1; if (!*p) break; } return 0; }
        if (!*s || (*pat != '?' && *pat != *s)) return 0;
        ++pat; ++s;
    }
    return !*s;
}

static int t_glob(void *ctx, const char *pattern, char names[][AISH_PATH_MAX], int max)
{
    (void)ctx;
    int n = 0;
    const char *slash = strrchr(pattern, '/');
    const char *base = slash ? slash + 1 : pattern;
    for (unsigned i = 0; i < sizeof(glob_names)/sizeof(glob_names[0]) && n < max; ++i) {
        const char *cand = strrchr(glob_names[i], '/');
        cand = cand ? cand + 1 : glob_names[i];
        if (wild(base, cand)) strncpy(names[n++], glob_names[i], AISH_PATH_MAX - 1);
    }
    return n;
}

static int t_file_read(void *ctx, const char *path, char *buf, uint32_t cap, uint32_t *got)
{
    (void)ctx;
    struct vfile *f = file_find(path);
    if (!f) return -1;
    uint32_t n = (uint32_t)strlen(f->data);
    if (n > cap - 1) n = cap - 1;
    memcpy(buf, f->data, n);
    buf[n] = 0;
    *got = n;
    return 0;
}
static int t_file_write(void *ctx, const char *path, const char *data,
                        uint32_t len, int append)
{
    (void)ctx;
    struct vfile *f = file_find(path);
    if (!f) {
        if (nfiles >= 16) return -1;
        f = &files[nfiles++];
        strncpy(f->name, path, sizeof(f->name) - 1);
        f->data[0] = 0;
    }
    uint32_t n = append ? (uint32_t)strlen(f->data) : 0;
    if (n + len + 1 >= sizeof(f->data)) len = sizeof(f->data) - n - 1;
    memcpy(f->data + n, data, len);
    f->data[n + len] = 0;
    return 0;
}
static void t_hist_save(void *ctx, const char *text)
{ (void)ctx; strncpy(hist_mem, text, sizeof(hist_mem) - 1); hist_mem[sizeof(hist_mem)-1] = 0; }
static int t_hist_load(void *ctx, char *buf, uint32_t cap)
{
    (void)ctx;
    if (!hist_mem[0]) return -1;
    strncpy(buf, hist_mem, cap - 1);
    buf[cap - 1] = 0;
    return 0;
}
static int t_exists(void *ctx, const char *name)
{
    (void)ctx;
    for (unsigned i = 0; i < sizeof(cmd_names)/sizeof(cmd_names[0]); ++i)
        if (!strcmp(cmd_names[i], name)) return 1;
    return 0;
}

static void feed(const char *s)
{ while (*s) aish_feed((uint8_t)*s++); }

int main(void)
{
    struct aish_hooks h;
    memset(&h, 0, sizeof(h));
    h.out = t_out; h.echo = t_echo; h.redraw = t_redraw;
    h.builtin = t_builtin; h.complete = t_complete; h.glob = t_glob;
    h.file_read = t_file_read; h.file_write = t_file_write;
    h.history_save = t_hist_save; h.history_load = t_hist_load;
    h.command_exists = t_exists;
    aish_init(&h);
    RESET();

    /* 基本输出与提示符 */
    CHECK(aish_builtin_count > 20, "core exposes zsh-like builtin table");
    aish_prompt();
    CHECK(HAS("root@aios") && HAS("0:/") && HAS("#"), "zsh prompt %n@%m %~ %#");
    RESET();

    /* echo / 引号 / 变量 / $? */
    aish_run_line("echo hello world");
    CHECK(HAS("hello world\n"), "echo joins arguments");
    RESET();
    aish_run_line("echo 'a  b' \"c $HOST\"");
    CHECK(HAS("a  b") && HAS("c aios"), "single/double quotes + variable expansion");
    RESET();
    aish_run_line("FOO=bar"); aish_run_line("echo ${FOO}:$FOO");
    CHECK(HAS("bar:bar"), "variable assignment, ${VAR} and $VAR");
    RESET();
    aish_run_line("no_such_command_zz");
    CHECK(aish_run_line("falsecmd") == 1, "failed command sets status 1");
    RESET();
    aish_run_line("echo $?");
    CHECK(HAS("1\n"), "$? reflects last exit status");
    RESET();

    /* 别名 */
    aish_run_line("alias ll='echo ALIAS_OK'");
    aish_run_line("ll");
    CHECK(HAS("ALIAS_OK"), "alias expansion");
    RESET();
    aish_run_line("alias");
    CHECK(HAS("ll=echo ALIAS_OK"), "alias listing");
    RESET();
    aish_run_line("unalias ll"); aish_run_line("ll");
    CHECK(!HAS("ALIAS_OK"), "unalias removes alias");
    RESET();

    /* 环境 / unset */
    aish_run_line("export BAR=v"); aish_run_line("env");
    CHECK(HAS("BAR=v"), "export + env");
    RESET();
    aish_run_line("unset BAR"); aish_run_line("env");
    CHECK(!HAS("BAR=v"), "unset removes variable");
    RESET();

    /* 控制符 */
    aish_run_line("true && echo AND_OK");
    CHECK(HAS("AND_OK"), "&& runs on success");
    RESET();
    aish_run_line("false || echo OR_OK");
    CHECK(HAS("OR_OK"), "|| runs on failure");
    RESET();
    aish_run_line("false && echo BAD; echo SEMI_OK");
    CHECK(!HAS("BAD") && HAS("SEMI_OK"), "&& short-circuit + ; separator");
    RESET();
    aish_run_line("true || echo BAD2");
    CHECK(!HAS("BAD2"), "|| short-circuits on success");
    RESET();

    /* 管道：上游输出作为下游 stdin_data */
    aish_run_line("echo PIPE_DATA | kernel_cmd");
    CHECK(HAS("K:kernel_cmd") && HAS("P:PIPE_DATA"), "pipe passes stdout to next stage");
    RESET();
    aish_run_line("echo X | cat");
    CHECK(HAS("P:X"), "external command consumes piped input");
    RESET();

    /* 重定向 > 与 >> */
    aish_run_line("echo REDIR1 > OUT.TXT");
    CHECK(file_find("OUT.TXT") && strstr(file_find("OUT.TXT")->data, "REDIR1"),
          "> writes to virtual file");
    CHECK(!HAS("REDIR1"), "redirection suppresses terminal output");
    aish_run_line("echo REDIR2 >> OUT.TXT");
    CHECK(strstr(file_find("OUT.TXT")->data, "REDIR1") &&
          strstr(file_find("OUT.TXT")->data, "REDIR2"), ">> appends");
    RESET();

    /* glob */
    aish_run_line("echo *.TXT");
    CHECK(HAS("0:/A.TXT") && HAS("0:/B.TXT") && !HAS("SUBDIR"), "glob expands *");
    RESET();

    /* cd / pwd */
    aish_run_line("cd 1:/SUB"); aish_run_line("pwd");
    CHECK(HAS("1:/SUB/"), "cd absolute volume path + pwd");
    RESET();
    aish_run_line("cd .."); aish_run_line("pwd");
    CHECK(HAS("1:/"), "cd .. goes up");
    RESET();
    aish_run_line("cd DEEP"); aish_run_line("pwd");
    CHECK(HAS("/DEEP/"), "cd relative path");
    RESET();

    /* history / 交互 */
    feed("echo HIST_ONE\n");
    CHECK(HAS("HIST_ONE"), "interactive submit executes line");
    RESET();
    aish_run_line("!!");
    CHECK(HAS("HIST_ONE"), "!! repeats last command");
    RESET();
    aish_run_line("!1");
    CHECK(HAS("HIST_ONE"), "!n recalls numbered history");
    RESET();
    aish_run_line("^HIST_ONE^HIST_TWO");
    CHECK(HAS("HIST_TWO"), "^old^new substitution");
    RESET();
    aish_run_line("!ec");
    CHECK(HAS("HIST_"), "!prefix recalls matching history");
    RESET();
    feed("echo HIST_TWO\n");
    aish_run_line("history");
    CHECK(HAS("HIST_ONE") && HAS("HIST_TWO"), "history builtin lists entries");
    RESET();
    feed("\033[A\n");                 /* ↑ 召回上一条 */
    CHECK(HAS("HIST_"), "up-arrow history recall");
    RESET();

    /* Tab 补全 */
    feed("ec\t");
    CHECK(strstr(redraw_line, "echo ") != NULL, "Tab completes unique command");
    feed("\003");                    /* Ctrl+C 清空行 */
    CHECK(redraw_line[0] == 0, "Ctrl+C clears input line");
    RESET();
    feed("e\t");
    CHECK(HAS("echo"), "Tab lists multiple candidates");
    feed("\003");
    RESET();

    /* 行编辑 */
    feed("echo ABC\b\bZ\n");
    CHECK(HAS("AZ") && !HAS("ABC"), "backspace editing");
    RESET();
    feed("echo XY\001P");            /* Ctrl+A 然后插入 P */
    CHECK(strstr(redraw_line, "Pecho XY") != NULL, "Ctrl+A moves cursor to start");
    feed("\003");
    RESET();

    /* source */
    t_file_write(NULL, "SCRIPT", "echo FROM_SCRIPT\n", 17, 0);
    aish_run_line("source SCRIPT");
    CHECK(HAS("FROM_SCRIPT"), "source executes script lines");
    RESET();
    aish_run_line("which echo");
    CHECK(HAS("aish builtin"), "which reports builtins");
    RESET();
    aish_run_line("jobs");
    CHECK(HAS("no process scheduler"), "jobs honestly reports no job control");
    RESET();
    aish_run_line("echo ONE # trailing comment");
    CHECK(HAS("ONE") && !HAS("comment"), "# comment ignored");
    RESET();
    aish_run_line("echo $PROMPT");
    CHECK(HAS("%n@%m"), "PROMPT variable readable");
    RESET();
    aish_set_var("PROMPT", "CUSTOM> ");
    aish_prompt();
    CHECK(HAS("CUSTOM>"), "custom PROMPT variable");
    RESET();

    printf("\n%s (%d checks, %d failure(s))\n",
           failures ? "TESTS FAILED" : "ALL TESTS PASSED", checks, failures);
    return failures ? 1 : 0;
}
