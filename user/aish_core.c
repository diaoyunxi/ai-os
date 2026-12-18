/* ==========================================================================
 * AI Shell (aish) 核心 —— 见 user/aish_core.h
 * 不依赖 libc：内存/字符串操作全部自带，可同时编入内核与用户态 ELF。
 * ========================================================================== */
#include "aish_core.h"

/* ---------------- 小工具 ---------------- */
static uint32_t sl(const char *s)
{ uint32_t n = 0; while (s[n]) ++n; return n; }

static void sm(void *d, const void *s, uint32_t n)
{ uint8_t *a = d; const uint8_t *b = s; for (uint32_t i = 0; i < n; ++i) a[i] = b[i]; }

static void sz(void *d, uint32_t n)
{ uint8_t *a = d; for (uint32_t i = 0; i < n; ++i) a[i] = 0; }

static int se(const char *a, const char *b)
{ while (*a && *b) { if (*a != *b) return 0; ++a; ++b; } return *a == *b; }

static int sp(const char *s, const char *p)   /* s 是否以 p 开头 */
{ while (*p) { if (*s != *p) return 0; ++s; ++p; } return 1; }

static uint32_t sc(char *d, uint32_t cap, const char *s)
{
    uint32_t n = 0;
    while (*s && n + 1 < cap) d[n++] = *s++;
    if (cap) d[n] = 0;
    return n;
}

static uint32_t sa(char *d, uint32_t cap, uint32_t n, const char *s)
{
    while (*s && n + 1 < cap) d[n++] = *s++;
    if (cap) d[n] = 0;
    return n;
}

static uint32_t snum(char *d, uint32_t cap, uint32_t n, uint64_t v)
{
    char t[21];
    uint32_t k = 0;
    if (!v) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + v % 10); v /= 10; }
    while (k && n + 1 < cap) d[n++] = t[--k];
    if (cap) d[n] = 0;
    return n;
}

static int is_space(char c) { return c == ' ' || c == '\t'; }
static int is_oper(char c)
{ return c == '|' || c == ';' || c == '&' || c == '>' || c == '<'; }
static int is_name(char c)
{ return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_'; }

/* ---------------- 全局状态 ---------------- */
static struct aish_hooks h;
static int      ready;

static char     line[AISH_LINE_MAX + 8];
static uint32_t llen, cur;
static uint8_t  esc_state;

static char     hist[AISH_HIST_MAX][AISH_LINE_MAX + 1];
static int      hn, hp;

struct aish_var { char k[32], v[128]; };
static struct aish_var vars[AISH_VAR_MAX];
static int      vn;
static char     qbuf[24];

struct aish_alias { char k[32], v[AISH_LINE_MAX]; };
static struct aish_alias aliases[AISH_ALIAS_MAX];
static int      an;

static char     cwd[AISH_PATH_MAX];
static char     prompt_buf[AISH_LINE_MAX];
static int      status;

const char *const aish_builtin_names[] = {
    "echo", "pwd", "cd", "history", "alias", "unalias", "export", "env",
    "unset", "true", "false", ":", "source", ".", "which", "jobs", "fg",
    "bg", "exit", "setopt", "print", "printf"
};
const int aish_builtin_count =
    (int)(sizeof(aish_builtin_names) / sizeof(aish_builtin_names[0]));

/* ---------------- 变量 ---------------- */
static struct aish_var *var_find(const char *k)
{
    for (int i = 0; i < vn; ++i) if (se(vars[i].k, k)) return &vars[i];
    return (struct aish_var *)0;
}

const char *aish_var(const char *name)
{
    if (se(name, "?")) {
        char t[24];
        snum(t, sizeof(t), 0, (uint64_t)status);
        sc(qbuf, sizeof(qbuf), t);
        return qbuf;
    }
    if (se(name, "PWD")) return cwd;
    struct aish_var *v = var_find(name);
    return v ? v->v : "";
}

int aish_set_var(const char *name, const char *value)
{
    if (!name[0] || sl(name) >= sizeof(vars[0].k)) return -1;
    struct aish_var *v = var_find(name);
    if (!v) {
        if (vn >= AISH_VAR_MAX) return -1;
        v = &vars[vn++];
        sc(v->k, sizeof(v->k), name);
    }
    sc(v->v, sizeof(v->v), value);
    return 0;
}

const char *aish_cwd(void) { return cwd; }
int aish_history_count(void) { return hn; }
const char *aish_history_at(int i)
{ return (i >= 0 && i < hn) ? hist[i] : ""; }

/* ---------------- 历史 ---------------- */
static void hist_add(const char *s)
{
    if (!s[0]) return;
    if (hn > 0 && se(hist[hn - 1], s)) { hp = hn; return; }
    if (hn == AISH_HIST_MAX) {
        for (int i = 1; i < hn; ++i) sc(hist[i - 1], sizeof(hist[i]), hist[i]);
        --hn;
    }
    sc(hist[hn], sizeof(hist[hn]), s);
    ++hn;
    hp = hn;
}

void aish_history_text(char *buf, uint32_t cap)
{
    uint32_t n = 0;
    if (cap) buf[0] = 0;
    for (int i = 0; i < hn; ++i) {
        n = sa(buf, cap, n, hist[i]);
        n = sa(buf, cap, n, "\n");
    }
}

void aish_load_history_text(const char *text)
{
    char tmp[AISH_LINE_MAX + 1];
    uint32_t n = 0;
    while (*text) {
        if (*text == '\n' || *text == '\r') {
            if (n) { tmp[n] = 0; hist_add(tmp); n = 0; }
            ++text;
        } else {
            if (n + 1 < sizeof(tmp)) tmp[n++] = *text;
            ++text;
        }
    }
    if (n) { tmp[n] = 0; hist_add(tmp); }
    hp = hn;
}

static void hist_save(void)
{
    static char text[AISH_HIST_MAX * (AISH_LINE_MAX + 1)];
    aish_history_text(text, sizeof(text));
    if (h.history_save) h.history_save(h.ctx, text);
}

/* zsh 风格 !! / !n / !-n / !prefix / ^old^new */
static void hist_expand(char *out, uint32_t cap, const char *in)
{
    uint32_t n = 0;
    if (cap) out[0] = 0;
    if (in[0] == '^' && hn) {                 /* ^old^new 替换上一条命令 */
        const char *a = in + 1, *b = in + 1;
        while (*b && *b != '^') ++b;
        if (*b) {
            uint32_t olen = (uint32_t)(b - a);
            const char *nv = b + 1;
            const char *last = hist[hn - 1];
            const char *pos = (const char *)0;
            for (const char *p = last; *p; ++p) {
                uint32_t k = 0;
                while (k < olen && a[k] == p[k]) ++k;
                if (k == olen) { pos = p; break; }
            }
            if (pos) {
                for (const char *p = last; p < pos; ++p)
                    if (n + 1 < cap) out[n++] = *p;
                n = sa(out, cap, n, nv);
                n = sa(out, cap, n, pos + olen);
                if (cap) out[n] = 0;
                return;
            }
        }
    }
    for (const char *p = in; *p; ) {
        if (*p == '!' && hn) {
            const char *q = p + 1;
            int idx = -1;
            char word[AISH_LINE_MAX];
            uint32_t wn = 0;
            if (*q == '!') { idx = hn - 1; ++q; }
            else if (*q == '-' && q[1] >= '0' && q[1] <= '9') {
                int back = 0; ++q;
                while (*q >= '0' && *q <= '9') { back = back * 10 + (*q - '0'); ++q; }
                idx = hn - back;
            } else if (*q >= '0' && *q <= '9') {
                int num = 0;
                while (*q >= '0' && *q <= '9') { num = num * 10 + (*q - '0'); ++q; }
                idx = num - 1;
            } else {
                while (*q && !is_space(*q) && !is_oper(*q) &&
                       wn + 1 < sizeof(word)) word[wn++] = *q++;
                word[wn] = 0;
                if (wn)
                    for (int i = hn - 1; i >= 0; --i)
                        if (sp(hist[i], word)) { idx = i; break; }
            }
            if (idx >= 0 && idx < hn) {
                n = sa(out, cap, n, hist[idx]);
                p = q;
                continue;
            }
        }
        if (n + 1 < cap) out[n++] = *p;
        ++p;
    }
    if (cap) out[n] = 0;
}

/* ---------------- 别名 ---------------- */
static struct aish_alias *alias_find(const char *k)
{
    for (int i = 0; i < an; ++i) if (se(aliases[i].k, k)) return &aliases[i];
    return (struct aish_alias *)0;
}

static void alias_expand(char *out, uint32_t cap, const char *in)
{
    char first[AISH_LINE_MAX];
    uint32_t k = 0;
    const char *p = in;
    while (*p && !is_space(*p) && !is_oper(*p) && k + 1 < sizeof(first))
        first[k++] = *p++;
    first[k] = 0;
    struct aish_alias *a = alias_find(first);
    if (!a) { sc(out, cap, in); return; }
    uint32_t n = sa(out, cap, 0, a->v);
    sa(out, cap, n, p);
}

/* ---------------- 提示符 ---------------- */
void aish_prompt(void)
{
    uint32_t n = 0;
    const char *fmt = aish_var("PROMPT");
    if (!fmt[0]) fmt = "%n@%m %~ %# ";
    while (*fmt && n + 1 < sizeof(prompt_buf)) {
        if (*fmt == '%' && fmt[1]) {
            ++fmt;
            switch (*fmt) {
            case 'n': n = sa(prompt_buf, sizeof(prompt_buf), n, aish_var("USER")); break;
            case 'm': n = sa(prompt_buf, sizeof(prompt_buf), n, aish_var("HOST")); break;
            case '~': n = sa(prompt_buf, sizeof(prompt_buf), n, cwd); break;
            case '#': n = sa(prompt_buf, sizeof(prompt_buf), n, "#"); break;
            case '%': n = sa(prompt_buf, sizeof(prompt_buf), n, "%"); break;
            default:  prompt_buf[n++] = '%';
                      if (n + 1 < sizeof(prompt_buf)) prompt_buf[n++] = *fmt;
                      break;
            }
            ++fmt;
        } else prompt_buf[n++] = *fmt++;
    }
    prompt_buf[n] = 0;
    if (h.out) h.out(h.ctx, prompt_buf);
    if (h.redraw) h.redraw(h.ctx, prompt_buf, line, cur);
}

/* ---------------- 行编辑 ---------------- */
static void refresh(void)
{ if (h.redraw) h.redraw(h.ctx, prompt_buf, line, cur); }

static void line_insert(const char *s, uint32_t n)
{
    if (llen + n + 1 > sizeof(line)) return;
    if (cur < llen)
        for (uint32_t i = llen; i > cur; --i) line[i + n - 1] = line[i - 1];
    for (uint32_t i = 0; i < n; ++i) line[cur + i] = s[i];
    cur += n; llen += n; line[llen] = 0;
    if (h.echo) h.echo(h.ctx, s);
    else if (h.out) h.out(h.ctx, s);
    refresh();
}

void aish_insert(const char *s)
{ if (ready && s) line_insert(s, sl(s)); }

static void utf8_prev(uint32_t *pos)
{
    if (!*pos) return;
    --*pos;
    while (*pos && ((uint8_t)line[*pos] & 0xc0) == 0x80) --*pos;
}
static void utf8_next(uint32_t *pos)
{
    if (*pos >= llen) return;
    ++*pos;
    while (*pos < llen && ((uint8_t)line[*pos] & 0xc0) == 0x80) ++*pos;
}

static void line_backspace(void)
{
    if (!cur) return;
    uint32_t start = cur;
    utf8_prev(&start);
    uint32_t n = cur - start;
    for (uint32_t i = cur; i < llen; ++i) line[i - n] = line[i];
    llen -= n; cur = start; line[llen] = 0;
    if (h.echo) h.echo(h.ctx, "\b \b");
    else if (h.out) h.out(h.ctx, "\b \b");
    refresh();
}
static void line_delete(void)
{
    if (cur >= llen) return;
    uint32_t end = cur;
    utf8_next(&end);
    uint32_t n = end - cur;
    for (uint32_t i = end; i < llen; ++i) line[i - n] = line[i];
    llen -= n; line[llen] = 0;
    refresh();
}
static void line_clear(void)
{ llen = cur = 0; line[0] = 0; refresh(); }

static void history_prev(void)
{
    if (!hn) return;
    if (hp > 0) --hp;
    sc(line, sizeof(line), hist[hp]);
    llen = sl(line); cur = llen;
    refresh();
}
static void history_next(void)
{
    if (!hn) return;
    if (hp < hn - 1) ++hp;
    else { hp = hn; line[0] = 0; llen = cur = 0; refresh(); return; }
    sc(line, sizeof(line), hist[hp]);
    llen = sl(line); cur = llen;
    refresh();
}

static void tab_complete(void)
{
    uint32_t start = cur;
    while (start > 0 && !is_space(line[start - 1]) && !is_oper(line[start - 1])) --start;
    char prefix[AISH_LINE_MAX];
    uint32_t pn = cur - start;
    if (pn >= sizeof(prefix)) return;
    for (uint32_t i = 0; i < pn; ++i) prefix[i] = line[start + i];
    prefix[pn] = 0;
    int cmdpos = start == 0;
    if (start > 0) {
        uint32_t j = start - 1;
        while (j && is_space(line[j])) --j;
        if (is_oper(line[j])) cmdpos = 1;
    }
    char names[16][AISH_NAME_MAX];
    int n = h.complete ? h.complete(h.ctx, prefix, names, 16, cmdpos) : 0;
    if (n == 1) {
        char repl[AISH_LINE_MAX];
        uint32_t rn = sc(repl, sizeof(repl), names[0]);
        if (rn + 1 < sizeof(repl)) repl[rn++] = ' ';
        repl[rn] = 0;
        uint32_t tail = llen - cur;
        if (start + rn + tail + 1 > sizeof(line)) return;
        for (uint32_t i = 0; i < tail; ++i) line[start + rn + i] = line[cur + i];
        for (uint32_t i = 0; i < rn; ++i) line[start + i] = repl[i];
        llen = start + rn + tail; cur = start + rn; line[llen] = 0;
        const char *suffix = names[0];
        for (uint32_t i = 0; i < pn && *suffix; ++i) ++suffix;
        if (h.echo) { h.echo(h.ctx, suffix); h.echo(h.ctx, " "); }
        else if (h.out) { h.out(h.ctx, suffix); h.out(h.ctx, " "); }
        refresh();
    } else if (n > 1) {
        if (h.out) {
            h.out(h.ctx, "\n");
            for (int i = 0; i < n; ++i) { h.out(h.ctx, names[i]); h.out(h.ctx, "  "); }
            h.out(h.ctx, "\n");
            h.out(h.ctx, prompt_buf);
            h.out(h.ctx, line);
        }
        refresh();
    }
}

/* ---------------- 词法 ---------------- */
#define TOK_MAX 64
#define T_WORD 0
#define T_PIPE 1
#define T_GT   2
#define T_APP  3
#define T_AND  4
#define T_OR   5
#define T_SEMI 6

struct tok { int kind; char text[AISH_LINE_MAX]; };
static struct tok toks[TOK_MAX];
static int ntok;

static void add_tok(int kind, const char *text)
{
    if (ntok >= TOK_MAX) return;
    toks[ntok].kind = kind;
    sc(toks[ntok].text, sizeof(toks[ntok].text), text);
    ++ntok;
}

static void append_var(char *w, uint32_t *wn, uint32_t cap, const char **pp)
{
    const char *p = *pp + 1;       /* 跳过 '$' */
    char name[64];
    uint32_t k = 0;
    if (*p == '{') {
        ++p;
        while (*p && *p != '}' && k + 1 < sizeof(name)) name[k++] = *p++;
        if (*p == '}') ++p;
    } else if (*p == '?') {
        name[k++] = '?'; ++p;
    } else {
        while (is_name(*p) && k + 1 < sizeof(name)) name[k++] = *p++;
    }
    name[k] = 0;
    if (!k) { if (*wn + 1 < cap) w[(*wn)++] = '$'; *pp = p; return; }
    const char *v = aish_var(name);
    while (*v && *wn + 1 < cap) w[(*wn)++] = *v++;
    *pp = p;
}

static int has_glob(const char *s)
{ for (; *s; ++s) if (*s == '*' || *s == '?') return 1; return 0; }

static void tokenize(const char *s)
{
    ntok = 0;
    const char *p = s;
    while (*p) {
        while (is_space(*p)) ++p;
        if (!*p || *p == '#') break;
        /* 操作符 */
        if (*p == '|' && p[1] == '|') { add_tok(T_OR, ""); p += 2; continue; }
        if (*p == '&' && p[1] == '&') { add_tok(T_AND, ""); p += 2; continue; }
        if (*p == '>' && p[1] == '>') { add_tok(T_APP, ""); p += 2; continue; }
        if (*p == '|') { add_tok(T_PIPE, ""); ++p; continue; }
        if (*p == '>') { add_tok(T_GT, ""); ++p; continue; }
        if (*p == ';') { add_tok(T_SEMI, ""); ++p; continue; }
        if (*p == '&' || *p == '<') { ++p; continue; }   /* 后台作业/输入重定向不支持 */
        /* 词 */
        char w[AISH_LINE_MAX];
        uint32_t wn = 0;
        while (*p && !is_space(*p) && !is_oper(*p)) {
            char c = *p;
            if (c == '\\' && p[1]) { if (wn + 1 < sizeof(w)) w[wn++] = p[1]; p += 2; continue; }
            if (c == '\'' || c == '"') {
                char q = c;
                ++p;
                while (*p && *p != q) {
                    if (*p == '$' && q == '"') append_var(w, &wn, sizeof(w), &p);
                    else { if (wn + 1 < sizeof(w)) w[wn++] = *p; ++p; }
                }
                if (*p == q) ++p;
                continue;
            }
            if (c == '$') { append_var(w, &wn, sizeof(w), &p); continue; }
            if (wn + 1 < sizeof(w)) w[wn++] = c;
            ++p;
        }
        w[wn] = 0;
        if (!wn) { ++p; continue; }
        if (has_glob(w) && h.glob) {
            char names[24][AISH_PATH_MAX];
            int n = h.glob(h.ctx, w, names, 24);
            if (n > 0) {
                for (int i = 0; i < n; ++i) add_tok(T_WORD, names[i]);
                continue;
            }
        }
        add_tok(T_WORD, w);
    }
}

/* ---------------- 命令执行 ---------------- */
static char ob[2][AISH_OUT_CAP];
static char final_out[AISH_OUT_CAP];
static uint32_t final_len;
static int source_depth;

static void ob_sa(char *b, uint32_t cap, uint32_t *n, const char *s)
{ *n = sa(b, cap, *n, s); }
static void ob_num(char *b, uint32_t cap, uint32_t *n, uint64_t v)
{ *n = snum(b, cap, *n, v); }

static int do_cd(const char *arg)
{
    if (!arg || !arg[0] || se(arg, "~")) { sc(cwd, sizeof(cwd), "0:/"); return 0; }
    if (se(arg, "..")) {
        uint32_t n = sl(cwd);
        if (n > 3 && cwd[n - 1] == '/') --n;
        while (n > 0 && cwd[n - 1] != '/') --n;
        /* 至少保留 "n:/" */
        const char *colon = cwd;
        uint32_t base = 0;
        while (*colon && *colon != ':') ++colon;
        if (*colon == ':') base = (uint32_t)(colon + 2 - cwd);
        if (n <= base) n = base;
        cwd[n] = 0;
        return 0;
    }
    if (arg[0] >= '0' && arg[0] <= '9' && arg[1] == ':') {
        uint32_t n = sc(cwd, sizeof(cwd), arg);
        if (!n) return -1;
        if (n == 2) { cwd[n++] = '/'; cwd[n] = 0; }
        else if (cwd[n - 1] != '/' && n + 2 < sizeof(cwd)) { cwd[n++] = '/'; cwd[n] = 0; }
        return 0;
    }
    if (arg[0] == '/') {           /* 卷内绝对路径 */
        char tmp[AISH_PATH_MAX];
        uint32_t k = 0;
        while (cwd[k] && cwd[k] != ':') ++k;
        if (!cwd[k]) return -1;
        uint32_t n = 0;
        for (uint32_t i = 0; i <= k; ++i) tmp[n++] = cwd[i];
        if (n + 1 < sizeof(tmp)) tmp[n++] = '/';
        for (const char *q = arg + 1; *q && n + 1 < sizeof(tmp); ++q) tmp[n++] = *q;
        tmp[n] = 0;
        sc(cwd, sizeof(cwd), tmp);
        return 0;
    }
    uint32_t n = sl(cwd);
    if (cwd[n - 1] != '/' && n + 1 < sizeof(cwd)) cwd[n++] = '/';
    for (const char *q = arg; *q && n + 1 < sizeof(cwd); ++q) cwd[n++] = *q;
    if (n && cwd[n - 1] != '/' && n + 1 < sizeof(cwd)) cwd[n++] = '/';
    cwd[n] = 0;
    return 0;
}

static int run_command(int argc, const char *argv[], const char *in,
                       char *out, uint32_t cap, uint32_t *on)
{
    uint32_t n = 0;
    if (cap) out[0] = 0;
    *on = 0;
    (void)in;
    if (!argc) { *on = n; return 0; }
    const char *c = argv[0];

    /* 赋值语句 NAME=value */
    if (argc == 1) {
        const char *eq = argv[0];
        while (*eq && *eq != '=') ++eq;
        if (*eq == '=' && eq != argv[0] && is_name(argv[0][0])) {
            char k[32];
            uint32_t i = 0;
            for (const char *p = argv[0]; p < eq && i + 1 < sizeof(k); ++p, ++i)
                k[i] = *p;
            k[i] = 0;
            aish_set_var(k, eq + 1);
            *on = 0;
            return 0;
        }
    }

    if (se(c, "echo") || se(c, "print") || se(c, "printf")) {
        int start = 1, nonl = 0;
        if (argc > 1 && se(argv[1], "-n")) { nonl = 1; start = 2; }
        for (int i = start; i < argc; ++i) {
            ob_sa(out, cap, &n, argv[i]);
            if (i + 1 < argc) ob_sa(out, cap, &n, " ");
        }
        if (!nonl) ob_sa(out, cap, &n, "\n");
        *on = n; return 0;
    }
    if (se(c, "pwd")) { ob_sa(out, cap, &n, cwd); ob_sa(out, cap, &n, "\n"); *on = n; return 0; }
    if (se(c, "cd"))  { int r = do_cd(argc > 1 ? argv[1] : (const char *)0); *on = n; return r; }
    if (se(c, "true") || se(c, ":")) { *on = n; return 0; }
    if (se(c, "false")) { *on = n; return 1; }
    if (se(c, "jobs") || se(c, "fg") || se(c, "bg")) {
        ob_sa(out, cap, &n, "aish: job control unavailable (no process scheduler)\n");
        *on = n; return 1;
    }
    if (se(c, "setopt")) { ob_sa(out, cap, &n, "aish: setopt is a no-op\n"); *on = n; return 0; }
    if (se(c, "exit")) { ob_sa(out, cap, &n, "aish: no process to exit (kernel shell)\n"); *on = n; return 0; }
    if (se(c, "history")) {
        if (argc > 1 && se(argv[1], "-c")) {
            hn = 0; hp = 0; hist_save(); *on = n; return 0;
        }
        for (int i = 0; i < hn; ++i) {
            ob_num(out, cap, &n, (uint64_t)(i + 1));
            ob_sa(out, cap, &n, "  ");
            ob_sa(out, cap, &n, hist[i]);
            ob_sa(out, cap, &n, "\n");
        }
        *on = n; return 0;
    }
    if (se(c, "alias")) {
        if (argc == 1) {
            for (int i = 0; i < an; ++i) {
                ob_sa(out, cap, &n, aliases[i].k);
                ob_sa(out, cap, &n, "=");
                ob_sa(out, cap, &n, aliases[i].v);
                ob_sa(out, cap, &n, "\n");
            }
            *on = n; return 0;
        }
        for (int a = 1; a < argc; ++a) {
            const char *eq = argv[a];
            while (*eq && *eq != '=') ++eq;
            if (*eq != '=' || eq == argv[a]) continue;
            char k[32];
            uint32_t i = 0;
            for (const char *p = argv[a]; p < eq && i + 1 < sizeof(k); ++p, ++i) k[i] = *p;
            k[i] = 0;
            struct aish_alias *al = alias_find(k);
            if (!al) {
                if (an >= AISH_ALIAS_MAX) continue;
                al = &aliases[an++];
                sc(al->k, sizeof(al->k), k);
            }
            sc(al->v, sizeof(al->v), eq + 1);
        }
        *on = n; return 0;
    }
    if (se(c, "unalias")) {
        for (int a = 1; a < argc; ++a)
            for (int i = 0; i < an; ++i)
                if (se(aliases[i].k, argv[a])) {
                    for (int j = i + 1; j < an; ++j) aliases[j - 1] = aliases[j];
                    --an; break;
                }
        *on = n; return 0;
    }
    if (se(c, "export") || se(c, "env")) {
        if (se(c, "export") && argc > 1) {
            const char *eq = argv[1];
            while (*eq && *eq != '=') ++eq;
            if (*eq == '=') {
                char k[32];
                uint32_t i = 0;
                for (const char *p = argv[1]; p < eq && i + 1 < sizeof(k); ++p, ++i) k[i] = *p;
                k[i] = 0;
                aish_set_var(k, eq + 1);
                *on = n; return 0;
            }
        }
        for (int i = 0; i < vn; ++i) {
            ob_sa(out, cap, &n, vars[i].k); ob_sa(out, cap, &n, "=");
            ob_sa(out, cap, &n, vars[i].v); ob_sa(out, cap, &n, "\n");
        }
        *on = n; return 0;
    }
    if (se(c, "unset")) {
        for (int a = 1; a < argc; ++a)
            for (int i = 0; i < vn; ++i)
                if (se(vars[i].k, argv[a])) {
                    for (int j = i + 1; j < vn; ++j) vars[j - 1] = vars[j];
                    --vn; break;
                }
        *on = n; return 0;
    }
    if (se(c, "which")) {
        for (int a = 1; a < argc; ++a) {
            int isb = 0;
            for (int i = 0; i < aish_builtin_count; ++i)
                if (se(aish_builtin_names[i], argv[a])) isb = 1;
            if (isb) { ob_sa(out, cap, &n, argv[a]); ob_sa(out, cap, &n, ": aish builtin\n"); }
            else if (h.command_exists && h.command_exists(h.ctx, argv[a])) {
                ob_sa(out, cap, &n, argv[a]); ob_sa(out, cap, &n, ": kernel command\n");
            } else { ob_sa(out, cap, &n, argv[a]); ob_sa(out, cap, &n, " not found\n"); }
        }
        *on = n; return 0;
    }
    if (se(c, "source") || se(c, ".")) {
        if (argc < 2 || !h.file_read || source_depth > 3) { *on = n; return 1; }
        static char text[AISH_OUT_CAP];
        uint32_t got = 0;
        if (h.file_read(h.ctx, argv[1], text, sizeof(text), &got)) { *on = n; return 1; }
        text[got] = 0;
        ++source_depth;
        const char *p = text;
        static char one[AISH_LINE_MAX];
        while (*p) {
            uint32_t k = 0;
            while (*p && *p != '\n' && *p != '\r' && k + 1 < sizeof(one)) one[k++] = *p++;
            one[k] = 0;
            while (*p == '\n' || *p == '\r') ++p;
            if (k) aish_run_line(one);
        }
        --source_depth;
        *on = n; return 0;
    }

    /* 外部命令交给宿主 */
    if (h.builtin) {
        int rc = h.builtin(h.ctx, argv, argc, in, out, cap, on);
        return rc;
    }
    ob_sa(out, cap, &n, "aish: unknown command: ");
    ob_sa(out, cap, &n, c);
    ob_sa(out, cap, &n, "\n");
    *on = n;
    return 127;
}

/* 执行一组（管道阶段），把最终输出追加到 final_out */
static int run_stages(int a, int b)
{
    const char *in = (const char *)0;
    int which = 0;
    int s = a;
    while (s < b) {
        int e = s;
        while (e < b && toks[e].kind != T_PIPE) ++e;
        const char *argv[AISH_ARGC_MAX];
        int argc = 0;
        char redir[AISH_PATH_MAX];
        int append = 0;
        redir[0] = 0;
        for (int i = s; i < e; ++i) {
            if (toks[i].kind == T_WORD && argc < AISH_ARGC_MAX) argv[argc++] = toks[i].text;
            else if ((toks[i].kind == T_GT || toks[i].kind == T_APP) &&
                     i + 1 < e && toks[i + 1].kind == T_WORD) {
                sc(redir, sizeof(redir), toks[i + 1].text);
                append = toks[i].kind == T_APP;
                ++i;
            }
        }
        uint32_t n = 0;
        char *buf = ob[which];
        int rc = run_command(argc, argv, in, buf, AISH_OUT_CAP, &n);
        if (n >= AISH_OUT_CAP) n = AISH_OUT_CAP - 1;
        buf[n] = 0;
        status = rc;
        if (redir[0]) {
            if (h.file_write) h.file_write(h.ctx, redir, buf, n, append);
            n = 0; buf[0] = 0;
        }
        in = buf;
        which ^= 1;
        s = e < b ? e + 1 : b;
    }
    if (in && *in) {
        uint32_t k = 0;
        while (in[k] && final_len + 1 < sizeof(final_out))
            final_out[final_len++] = in[k++];
        final_out[final_len] = 0;
    }
    return status;
}

int aish_run_line(const char *in)
{
    if (!ready) return -1;
    static char w1[AISH_LINE_MAX], w2[AISH_LINE_MAX], w3[AISH_LINE_MAX];
    hist_expand(w1, sizeof(w1), in);
    alias_expand(w2, sizeof(w2), w1);
    (void)w3;
    tokenize(w2);
    final_len = 0;
    final_out[0] = 0;
    int i = 0, prev_sep = T_SEMI;
    while (i < ntok) {
        int j = i;
        while (j < ntok && toks[j].kind < T_AND) ++j;
        int run = 1;
        if (prev_sep == T_AND && status != 0) run = 0;
        if (prev_sep == T_OR && status == 0) run = 0;
        if (run) run_stages(i, j);
        if (j >= ntok) break;
        prev_sep = toks[j].kind;
        i = j + 1;
    }
    if (final_len && h.out) h.out(h.ctx, final_out);
    return status;
}

/* ---------------- 输入 ---------------- */
static void submit(void)
{
    if (h.out) h.out(h.ctx, "\n");
    if (llen) {
        hist_add(line);
        hist_save();
        status = aish_run_line(line);
    }
    line_clear();
    aish_prompt();
}

void aish_feed(uint8_t c)
{
    if (!ready) return;
    if (esc_state == 1) { esc_state = c == '[' ? 2 : 0; return; }
    if (esc_state == 2) {
        esc_state = 0;
        switch (c) {
        case 'A': history_prev(); return;
        case 'B': history_next(); return;
        case 'C': utf8_next(&cur); refresh(); return;
        case 'D': utf8_prev(&cur); refresh(); return;
        case 'H': cur = 0; refresh(); return;
        case 'F': cur = llen; refresh(); return;
        case '3': esc_state = 3; return;
        default: return;
        }
    }
    if (esc_state == 3) { esc_state = 0; if (c == '~') line_delete(); return; }
    if (c == 0x1b) { esc_state = 1; return; }
    if (c == '\r' || c == '\n') { submit(); return; }
    if (c == '\t') { tab_complete(); return; }
    if (c == '\b' || c == 0x7f) { line_backspace(); return; }
    if (c == 0x01) { cur = 0; refresh(); return; }        /* Ctrl+A */
    if (c == 0x05) { cur = llen; refresh(); return; }     /* Ctrl+E */
    if (c == 0x15) { line_clear(); return; }              /* Ctrl+U */
    if (c == 0x0c) { aish_run_line("clear"); aish_prompt(); return; } /* Ctrl+L */
    if (c == 0x03) {                                     /* Ctrl+C */
        if (h.out) h.out(h.ctx, "^C\n");
        line_clear(); aish_prompt(); return;
    }
    if (c == 0x04) {                                     /* Ctrl+D */
        if (!llen) { status = aish_run_line("exit"); aish_prompt(); }
        else line_delete();
        return;
    }
    if (c >= 0x20) { char s[2] = { (char)c, 0 }; line_insert(s, 1); }
}

void aish_init(const struct aish_hooks *hooks)
{
    sm(&h, hooks, sizeof(h));
    sz(line, sizeof(line));
    llen = cur = 0; esc_state = 0;
    hn = hp = 0; vn = an = 0; status = 0; source_depth = 0;
    aish_set_var("HOST", "aios");
    aish_set_var("USER", "root");
    aish_set_var("SHELL", "aish");
    aish_set_var("VERSION", "0.2");
    aish_set_var("PROMPT", "%n@%m %~ %# ");
    sc(cwd, sizeof(cwd), "0:/");
    ready = 1;
    if (h.history_load) {
        static char text[AISH_HIST_MAX * (AISH_LINE_MAX + 1)];
        if (h.history_load(h.ctx, text, sizeof(text)) == 0)
            aish_load_history_text(text);
    }
    aish_prompt();
}
