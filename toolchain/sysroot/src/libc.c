/* ==========================================================================
 * AI OS sysroot libc（stub 级）
 * 由 x86_64-ai-elf-gcc 交叉编译成 libc.a，供交叉编译到本系统的
 * C/C++ 程序与 CPython 链接使用。I/O 全部落到 AI_SYS_WRITE（串口），
 * 堆为静态 1 MiB bump allocator（内核尚未实现 AI_SYS_SBRK）。
 * ========================================================================== */
#include <ai/syscall.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <ctype.h>
#include <math.h>
#include <locale.h>
#include <setjmp.h>
#include <wchar.h>
#include <dirent.h>

int errno;

static FILE f_out = { 1 }, f_err = { 2 }, f_in = { 0 };
FILE *stdout = &f_out;
FILE *stderr = &f_err;
FILE *stdin  = &f_in;

/* ---------------- 系统调用 ---------------- */
ssize_t write(int fd, const void *buf, size_t n)
{
    (void)fd;
    return (ssize_t)ai_syscall3(AI_SYS_WRITE, 1, (uint64_t)(uintptr_t)buf, n);
}
ssize_t read(int fd, void *buf, size_t n)
{
    (void)fd; (void)buf; (void)n;
    errno = EIO;
    return -1;
}
void _exit(int status) { ai_syscall3(AI_SYS_EXIT, (uint64_t)status, 0, 0); for (;;) {} }
void exit(int status) { _exit(status); }
void _Exit(int status) { _exit(status); }
void abort(void) { _exit(134); for (;;) {} }
void *sbrk(intptr_t inc) { (void)inc; return (void *)0; }
pid_t getpid(void) { return 1; }
int isatty(int fd) { return fd >= 0 && fd <= 2; }
unsigned int sleep(unsigned int sec) { (void)sec; return 0; }
int usleep(unsigned long usec) { (void)usec; return 0; }
int close(int fd) { (void)fd; return 0; }
off_t lseek(int fd, off_t off, int whence)
{ (void)fd; (void)off; (void)whence; errno = ENOSYS; return -1; }
int open(const char *path, int flags, ...) { (void)path; (void)flags; errno = ENOENT; return -1; }
int stat(const char *path, struct stat *st) { (void)path; (void)st; errno = ENOENT; return -1; }
int fstat(int fd, struct stat *st)
{
    (void)fd;
    if (st) memset(st, 0, sizeof(*st));
    return 0;
}
int mkdir(const char *path, mode_t mode) { (void)path; (void)mode; errno = ENOSYS; return -1; }
int access(const char *path, int mode) { (void)path; (void)mode; errno = ENOENT; return -1; }
int chdir(const char *path) { (void)path; errno = ENOSYS; return -1; }
char *getcwd(char *buf, size_t n)
{
    if (buf && n >= 2) { buf[0] = '/'; buf[1] = 0; return buf; }
    return (char *)0;
}
clock_t clock(void) { return 0; }
time_t time(time_t *t) { if (t) *t = 0; return 0; }
int gettimeofday(struct timeval *tv, void *tz)
{
    if (tv) { tv->tv_sec = 0; tv->tv_usec = 0; }
    (void)tz;
    return 0;
}
double difftime(time_t a, time_t b) { return (double)(a - b); }
struct tm *gmtime(const time_t *t) { (void)t; return (struct tm *)0; }
struct tm *localtime(const time_t *t) { (void)t; return (struct tm *)0; }
char *ctime(const time_t *t) { (void)t; return "Thu Jan  1 00:00:00 1970\n"; }
sighandler_t signal(int sig, sighandler_t h) { (void)sig; return h; }
int raise(int sig) { (void)sig; return 0; }
int setjmp(jmp_buf env) { (void)env; return 0; }
void longjmp(jmp_buf env, int val) { (void)env; _exit(val); for (;;) {} }

/* ---------------- 堆 ---------------- */
#define HEAP_SIZE (1u << 20)
static uint8_t heap[HEAP_SIZE] __attribute__((aligned(16)));
static size_t heap_used;

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!n || n > HEAP_SIZE - heap_used) { errno = ENOMEM; return (void *)0; }
    void *p = heap + heap_used;
    heap_used += n;
    return p;
}
void *calloc(size_t n, size_t sz)
{
    if (sz && n > (size_t)-1 / sz) { errno = ENOMEM; return (void *)0; }
    size_t total = n * sz;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}
void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (!n) { free(p); return (void *)0; }
    /* bump allocator：整块区间内直接沿用 */
    uint8_t *q = p;
    if (q >= heap && q < heap + HEAP_SIZE) return p;
    void *r = malloc(n);
    if (r) memcpy(r, p, n);
    return r;
}
void free(void *p) { (void)p; }   /* bump 不回收 */

/* ---------------- 字符串 / 内存 ---------------- */
void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    for (size_t i = 0; i < n; ++i) a[i] = b[i];
    return d;
}
void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if (a < b) for (size_t i = 0; i < n; ++i) a[i] = b[i];
    else for (size_t i = n; i > 0; --i) a[i - 1] = b[i - 1];
    return d;
}
void *memset(void *d, int c, size_t n)
{
    uint8_t *a = d;
    for (size_t i = 0; i < n; ++i) a[i] = (uint8_t)c;
    return d;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; ++i) if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    return 0;
}
void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    for (size_t i = 0; i < n; ++i) if (p[i] == (uint8_t)c) return (void *)(p + i);
    return (void *)0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }
size_t strnlen(const char *s, size_t m) { size_t n = 0; while (n < m && s[n]) ++n; return n; }
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || !a[i]) return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
    }
    return 0;
}
char *strcpy(char *d, const char *s) { char *o = d; while ((*d++ = *s++)) {} return o; }
char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; ++i) d[i] = s[i];
    for (; i < n; ++i) d[i] = 0;
    return d;
}
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
char *strncat(char *d, const char *s, size_t n)
{
    size_t l = strlen(d), i = 0;
    for (; i < n && s[i]; ++i) d[l + i] = s[i];
    d[l + i] = 0;
    return d;
}
char *strchr(const char *s, int c)
{
    for (; *s; ++s) if (*s == (char)c) return (char *)s;
    return c ? (char *)0 : (char *)s;
}
char *strrchr(const char *s, int c)
{
    const char *last = 0;
    for (; *s; ++s) if (*s == (char)c) last = s;
    return (char *)last;
}
char *strstr(const char *s, const char *pat)
{
    if (!*pat) return (char *)s;
    for (; *s; ++s) {
        const char *a = s, *b = pat;
        while (*a && *a == *b) { ++a; ++b; }
        if (!*b) return (char *)s;
    }
    return (char *)0;
}
char *strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    return p ? memcpy(p, s, n) : (char *)0;
}
char *strerror(int err) { (void)err; return "AI OS: operation not supported"; }
size_t strspn(const char *s, const char *set)
{
    size_t n = 0;
    while (s[n] && strchr(set, s[n])) ++n;
    return n;
}
size_t strcspn(const char *s, const char *set)
{
    size_t n = 0;
    while (s[n] && !strchr(set, s[n])) ++n;
    return n;
}
char *strtok(char *s, const char *sep)
{
    static char *next;
    if (s) next = s;
    if (!next) return (char *)0;
    next += strspn(next, sep);
    if (!*next) { next = (char *)0; return (char *)0; }
    char *start = next;
    next += strcspn(next, sep);
    if (*next) *next++ = 0;
    return start;
}
int wcslen(const wchar_t *s) { int n = 0; while (s[n]) ++n; return n; }
wchar_t *wcscpy(wchar_t *d, const wchar_t *s)
{
    wchar_t *o = d;
    while ((*d++ = *s++)) {}
    return o;
}

/* ---------------- 格式化输出 ---------------- */
static void put_digits(char **p, uint64_t v, unsigned base, int upper, int sign)
{
    static const char lo[] = "0123456789abcdef";
    static const char up[] = "0123456789ABCDEF";
    const char *dig = upper ? up : lo;
    char tmp[32];
    int n = 0;
    if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = dig[v % base]; v /= base; }
    if (sign) *(*p)++ = '-';
    while (n) *(*p)++ = tmp[--n];
}

int vsnprintf(char *buf, size_t max, const char *fmt, va_list ap)
{
    char tmp[4096];
    char *p = tmp;
    const char *f = fmt;
    const char *end = tmp + sizeof(tmp) - 1;
    while (*f && p < end) {
        if (*f != '%') { *p++ = *f++; continue; }
        ++f;
        int longness = 0;
        if (*f == 'l') { longness = 1; ++f; if (*f == 'l') { longness = 2; ++f; } }
        int upper = 0, sign = 0;
        char c = *f++;
        if (c == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s && p < end) *p++ = *s++;
        } else if (c == 'c') {
            *p++ = (char)va_arg(ap, int);
        } else if (c == 'd' || c == 'i') {
            int64_t v = longness ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
            if (v < 0) { sign = 1; v = (int64_t)(uint64_t)(-v); }
            put_digits(&p, (uint64_t)v, 10, 0, sign);
        } else if (c == 'u' || c == 'x' || c == 'X' || c == 'p' || c == 'o') {
            uint64_t v = (c == 'p') ? (uint64_t)(uintptr_t)va_arg(ap, void *)
                         : longness ? va_arg(ap, uint64_t)
                                    : (uint64_t)va_arg(ap, unsigned int);
            upper = (c == 'X');
            unsigned base = (c == 'o') ? 8 : ((c == 'x' || c == 'X' || c == 'p') ? 16 : 10);
            if (c == 'p' && p + 2 < end) { *p++ = '0'; *p++ = 'x'; }
            put_digits(&p, v, base, upper, 0);
        } else if (c == '%') {
            *p++ = '%';
        } else {
            *p++ = '%'; *p++ = c;
        }
    }
    *p = 0;
    size_t n = (size_t)(p - tmp);
    if (max) {
        size_t copy = n < max - 1 ? n : max - 1;
        memcpy(buf, tmp, copy);
        buf[copy] = 0;
    }
    return (int)n;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}
int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, (size_t)-1, fmt, ap);
    va_end(ap);
    return r;
}
int printf(const char *fmt, ...)
{
    char buf[4096];
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return (int)write(1, buf, (size_t)r);
}
int vprintf(const char *fmt, va_list ap)
{
    char buf[4096];
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    return (int)write(1, buf, (size_t)r);
}
int fprintf(FILE *s, const char *fmt, ...)
{
    char buf[4096];
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return (int)write(s ? s->fd : 2, buf, (size_t)r);
}
int vfprintf(FILE *s, const char *fmt, va_list ap)
{
    char buf[4096];
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    return (int)write(s ? s->fd : 2, buf, (size_t)r);
}
int puts(const char *s)
{
    int r = (int)write(1, s, strlen(s));
    write(1, "\n", 1);
    return r + 1;
}
int fputs(const char *s, FILE *f) { return (int)write(f ? f->fd : 1, s, strlen(s)); }
int putchar(int c) { char b = (char)c; return (int)write(1, &b, 1); }
int fputc(int c, FILE *f) { char b = (char)c; return (int)write(f ? f->fd : 1, &b, 1); }
int getchar(void) { return EOF; }
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    size_t total = sz * n;
    return (size_t)write(f ? f->fd : 1, p, total) / (sz ? sz : 1);
}
size_t fread(void *p, size_t sz, size_t n, FILE *f)
{ (void)p; (void)sz; (void)n; (void)f; return 0; }
int fflush(FILE *f) { (void)f; return 0; }
void setbuf(FILE *f, char *buf) { (void)f; (void)buf; }
FILE *fopen(const char *path, const char *mode) { (void)path; (void)mode; errno = ENOENT; return (FILE *)0; }
int fclose(FILE *f) { (void)f; return 0; }
int fseek(FILE *f, long off, int whence) { (void)f; (void)off; (void)whence; errno = ENOSYS; return -1; }
long ftell(FILE *f) { (void)f; return 0; }
int remove(const char *path) { (void)path; errno = ENOSYS; return -1; }
int rename(const char *a, const char *b) { (void)a; (void)b; errno = ENOSYS; return -1; }
void perror(const char *s) { if (s && *s) fprintf(stderr, "%s: %s\n", s, strerror(errno)); }
int wprintf(const wchar_t *fmt, ...) { (void)fmt; return 0; }

/* ---------------- 杂项 ---------------- */
int atoi(const char *s) { return (int)strtol(s, (char **)0, 10); }
long atol(const char *s) { return strtol(s, (char **)0, 10); }
long strtol(const char *s, char **end, int base)
{
    long v = 0; int neg = 0;
    while (*s == ' ' || (*s >= 9 && *s <= 13)) ++s;
    if (*s == '-') { neg = 1; ++s; } else if (*s == '+') ++s;
    if (!base) base = 10;
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
        ++s;
    }
    if (end) *end = (char *)s;
    return neg ? -v : v;
}
unsigned long strtoul(const char *s, char **end, int base)
{ return (unsigned long)strtol(s, end, base); }
double strtod(const char *s, char **end)
{
    double v = 0, frac = 0, scale = 1; int neg = 0;
    if (*s == '-') { neg = 1; ++s; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); }
    if (*s == '.') { ++s; while (*s >= '0' && *s <= '9') { frac = frac * 10 + (*s++ - '0'); scale *= 10; } }
    if (end) *end = (char *)s;
    double r = v + frac / scale;
    return neg ? -r : r;
}
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    uint8_t *a = base;
    for (size_t i = 1; i < n; ++i)
        for (size_t j = i; j > 0 && cmp(a + (j - 1) * sz, a + j * sz) > 0; --j) {
            for (size_t k = 0; k < sz; ++k) {
                uint8_t t = a[(j - 1) * sz + k];
                a[(j - 1) * sz + k] = a[j * sz + k];
                a[j * sz + k] = t;
            }
        }
}
void *bsearch(const void *key, const void *base, size_t n, size_t sz,
              int (*cmp)(const void *, const void *))
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const uint8_t *p = (const uint8_t *)base + mid * sz;
        int c = cmp(key, p);
        if (!c) return (void *)p;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return (void *)0;
}
char *getenv(const char *name) { (void)name; return (char *)0; }
int system(const char *cmd) { (void)cmd; errno = ENOSYS; return -1; }
int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }
static unsigned long rng = 1;
int rand(void) { rng = rng * 6364136223846793005ULL + 1; return (int)((rng >> 33) & 0x7fffffff); }
void srand(unsigned seed) { rng = seed ? seed : 1; }
int atexit(void (*fn)(void)) { (void)fn; return 0; }
char *setlocale(int category, const char *locale) { (void)category; (void)locale; return "C"; }
struct lconv *localeconv(void) { static struct lconv c = { ".", "" }; return &c; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isprint(int c) { return c >= 0x20 && c < 0x7f; }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }
double fabs(double x) { return x < 0 ? -x : x; }
double floor(double x) { return (double)(int64_t)(x < 0 ? x - 1 : x); }
double ceil(double x) { return (double)(int64_t)(x < 0 ? x : x + 1); }
double sqrt(double x) { return __builtin_sqrt(x); }
double pow(double x, double y) { return __builtin_pow(x, y); }
double log(double x) { return __builtin_log(x); }
double exp(double x) { return __builtin_exp(x); }
double fmod(double x, double y) { return __builtin_fmod(x, y); }
DIR *opendir(const char *name) { (void)name; errno = ENOENT; return (DIR *)0; }
struct dirent *readdir(DIR *d) { (void)d; return (struct dirent *)0; }
int closedir(DIR *d) { (void)d; return 0; }

/* C++ ABI / 栈保护所需符号 */
void __stack_chk_fail(void) { abort(); }
int __cxa_atexit(void (*fn)(void *), void *arg, void *dso)
{ (void)fn; (void)arg; (void)dso; return 0; }
int __cxa_guard_acquire(void *g) { (void)g; return 1; }
void __cxa_guard_release(void *g) { (void)g; }
void *__dso_handle = 0;
