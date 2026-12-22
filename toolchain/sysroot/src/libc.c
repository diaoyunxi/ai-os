/* ==========================================================================
 * AI OS sysroot libc（hosted 能力补齐版）
 * 由 x86_64-ai-elf-gcc 交叉编译成 libc.a，供交叉编译到本系统的
 * C/C++ 程序与 CPython 链接使用。文件/映射/时钟/线程桩全部转发到
 * AI_SYS_OPEN/READ/MMAP/CLOCK/THREAD，堆由 SBRK syscall 按页供给。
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
#include <pthread.h>
#include <sys/mman.h>
#include <getopt.h>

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
    int64_t r = (int64_t)ai_syscall3(AI_SYS_READ, (uint64_t)fd,
                                     (uint64_t)(uintptr_t)buf, n);
    if (r < 0) { errno = EBADF; return -1; }
    return (ssize_t)r;
}
void _exit(int status) { ai_syscall3(AI_SYS_EXIT, (uint64_t)status, 0, 0); for (;;) {} }
void exit(int status) { _exit(status); }
void _Exit(int status) { _exit(status); }
void abort(void) { _exit(134); for (;;) {} }
pid_t getpid(void) { return (pid_t)ai_syscall0(AI_SYS_GETPID); }
int isatty(int fd) { return fd >= 0 && fd <= 2; }
unsigned int sleep(unsigned int sec) { (void)sec; return 0; }
int usleep(unsigned long usec) { (void)usec; return 0; }
int close(int fd)
{
    int r = (int)ai_syscall3(AI_SYS_CLOSE, (uint64_t)fd, 0, 0);
    if (r) errno = EBADF;
    return r;
}
off_t lseek(int fd, off_t off, int whence)
{
    int64_t r = (int64_t)ai_syscall3(AI_SYS_LSEEK, (uint64_t)fd,
                                     (uint64_t)off, (uint64_t)whence);
    if (r < 0) { errno = EINVAL; return (off_t)-1; }
    return (off_t)r;
}
int open(const char *path, int flags, ...)
{
    int fd = (int)(int64_t)ai_syscall3(AI_SYS_OPEN,
                (uint64_t)(uintptr_t)path, (uint64_t)flags, 0);
    if (fd < 0) errno = ENOENT;
    return fd;
}
int stat(const char *path, struct stat *st)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int r = fstat(fd, st);
    close(fd);
    return r;
}
int fstat(int fd, struct stat *st)
{
    struct ai_user_stat u;
    int r = (int)ai_syscall3(AI_SYS_FSTAT, (uint64_t)fd,
                             (uint64_t)(uintptr_t)&u, 0);
    if (r) { errno = EBADF; return -1; }
    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)u.size;
    st->st_mode = u.mode ? S_IFDIR : S_IFREG;
    return 0;
}
int mkdir(const char *path, mode_t mode) { (void)path; (void)mode; errno = ENOSYS; return -1; }
int access(const char *path, int mode)
{
    (void)mode;
    return stat(path, &(struct stat){0}) ? -1 : 0;
}
int chdir(const char *path) { (void)path; errno = ENOSYS; return -1; }
char *getcwd(char *buf, size_t n)
{
    if (buf && n >= 2) { buf[0] = '/'; buf[1] = 0; return buf; }
    return (char *)0;
}
static uint64_t mono_ns(void)
{ return ai_syscall0(AI_SYS_CLOCK); }
clock_t clock(void) { return (clock_t)(mono_ns() / 1000); }
time_t time(time_t *t)
{ uint64_t ns = mono_ns(); time_t s = (time_t)(ns / 1000000000ULL);
  if (t) *t = s; return s; }
int gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    uint64_t ns = mono_ns();
    if (tv) { tv->tv_sec = (time_t)(ns / 1000000000ULL);
              tv->tv_usec = (int64_t)((ns / 1000ULL) % 1000000ULL); }
    return 0;
}
int clock_gettime(int clk, struct timespec *tp)
{
    (void)clk;
    uint64_t ns = mono_ns();
    if (tp) { tp->tv_sec = (time_t)(ns / 1000000000ULL);
              tp->tv_nsec = (long)(ns % 1000000000ULL); }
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

/* ---------------- 堆：接 SBRK syscall 的真实分配器 ----------------
 * 显式空闲双链表 + 边界标记，支持百 MiB 级单次分配、free 回收与相邻合并。
 * 内核 proc_sys_sbrk 按 4KiB 页映射进程私有堆；这里只按页申请、自己切块。
 */
struct block {
    uint64_t   size;            /* 含头的总字节数，bit0 = used */
    struct block *next, *prev;  /* 空闲链表（仅未用块有效） */
};
/* 64 字节块头 + 64 字节粒度：malloc 返回值天然 64 对齐，可满足上游
   ggml_aligned_malloc() 的 posix_memalign(64) 而无需改写 free()。 */
#define BLK_HDR   ((sizeof(struct block) + 63) & ~(size_t)63)
#define BLK_USED  1ULL
#define BLK_SIZE(b) ((b)->size & ~BLK_USED)
#define PAGE_SZ   4096ULL

static struct block *g_free;
static uint8_t *g_heap_lo, *g_heap_hi;

static void fl_insert(struct block *b)
{ b->prev = 0; b->next = g_free; if (g_free) g_free->prev = b; g_free = b; }
static void fl_remove(struct block *b)
{
    if (b->prev) b->prev->next = b->next; else g_free = b->next;
    if (b->next) b->next->prev = b->prev;
    b->next = b->prev = 0;
}
/* 与物理相邻的空闲块合并（O(free_list) 扫描，堆规模下足够） */
static void coalesce(struct block *b)
{
    for (int pass = 0; pass < 64; ++pass) {
        int merged = 0;
        for (struct block *f = g_free; f; f = f->next) {
            if ((uint8_t *)f + BLK_SIZE(f) == (uint8_t *)b) {
                fl_remove(f);
                f->size = BLK_SIZE(f) + BLK_SIZE(b);
                b = f; merged = 1; break;
            }
            if ((uint8_t *)b + BLK_SIZE(b) == (uint8_t *)f) {
                fl_remove(f);
                b->size = BLK_SIZE(b) + BLK_SIZE(f);
                merged = 1; break;
            }
        }
        if (!merged) break;
    }
    fl_insert(b);
}

static int heap_grow(size_t need)
{
    /* 多留一块头：若 need 恰好是页大小的整数倍，新段会正好等于 need，
       malloc 的 real_brk 硬防线 (f + need + BLK_HDR > brk) 会误判并丢弃
       刚登记的新段。多要一页让段严格大于 need + BLK_HDR。 */
    uint64_t inc = (need + BLK_HDR + PAGE_SZ - 1) & ~(PAGE_SZ - 1);
    uint64_t old = ai_syscall3(AI_SYS_SBRK, (uint64_t)(int64_t)inc, 0, 0);
    if (old == 0 || old == (uint64_t)-1) return -1;
    /* SBRK 单调不减；若 lo/hi 被覆盖成无关值，以本次返回值为准重起堆。 */
    if (!g_heap_lo || (uint8_t *)(uintptr_t)old < g_heap_lo ||
        (uint64_t)((uint8_t *)(uintptr_t)old - g_heap_lo) > (1ULL << 30)) {
        g_heap_lo = (uint8_t *)(uintptr_t)old;
        g_free = (struct block *)0;
    }
    /* 新空闲块必须从本次 SBRK 的返回地址开始。此前误用 g_heap_lo（堆起点）
       作为新块起点，第二次 heap_grow 会把整个堆重新声明为空闲，覆盖所有
       已分配块的头，后续 malloc 返回已用/越界地址：实机表现为 ring3 进程
       #PF 在 brk 附近（quant_infer 读 21 KiB GGUF 时首次触发）。 */
    uint8_t *lo = (uint8_t *)(uintptr_t)old;
    uint8_t *hi = (uint8_t *)(uintptr_t)(old + inc);
    g_heap_hi = hi;
    struct block *b = (struct block *)(void *)lo;
    if ((uint8_t *)b + BLK_HDR > hi) return -1;
    b->size = (uint64_t)(hi - (uint8_t *)b) & ~BLK_USED;
    b->next = b->prev = 0;
    /* 丢弃旧链后再登记新段：旧链里任何被越界写放大过 size 的块都要作废，
       否则 malloc 仍可能选中它、切块 tail 写到从未映射的地址（实机 #PF 根因）。
       每个 free 块的 size 因此严格等于某次 SBRK 实际映射的字节数。 */
    g_free = (struct block *)0;
    fl_insert(b);
    return 0;
}

void *malloc(size_t n)
{
    if (!n) return (void *)0;
    size_t need = (n + BLK_HDR + 63) & ~(size_t)63;
    /* g_heap_hi 由 heap_grow 严格设为本次 SBRK 实际映射的上界，free 块
       也只覆盖各自那一段；不依赖任何可能被越界写放大的全局 size。 */
    for (int retry = 0; retry < 2; ++retry) {
        /* g_heap_hi 由 heap_grow 严格同步为本次 SBRK 实际映射的上界；
           free 链在每次 grow 时重建，只含合法段内块。不额外发 syscall
           查询（实测查询会干扰用户态路径）。 */
        uint8_t *heap_end = g_heap_hi;
        if (heap_end < g_heap_lo) { g_heap_lo = 0; g_free = (struct block *)0; }
        for (struct block *f = g_free; f; f = f->next) {
            /* 元数据被覆盖时（例如相邻静态区越界写碰到了 free list），
               块指针可能落在堆外甚至是未映射页；继续解引用会 #PF。
               只认可 [g_heap_lo, g_heap_hi) 内的块，否则丢弃整条链并
               重新向 SBRK 要页（下面 heap_grow 会重建）。 */
            if (!g_heap_lo || (uint8_t *)f < g_heap_lo ||
                (uint8_t *)f + BLK_HDR > heap_end) {
                g_free = (struct block *)0;
                break;
            }
            uint64_t sz = BLK_SIZE(f);
            if ((uint8_t *)f + sz > heap_end) {
                g_free = (struct block *)0;   /* size 声明超过真实 break：整链作废 */
                break;
            }
            if (sz < need) continue;
            /* 硬防线：写 tail 头之前，向内核确认该地址确实落在已映射的
               break 内。用户态任何被越界写放大的 size / 堆上界都骗不过
               这一关；不通过就整链作废、重新向 SBRK 要页。 */
            uint64_t real_brk = ai_syscall3(AI_SYS_SBRK, 0, 0, 0);
            if ((uint8_t *)f + need + BLK_HDR > (uint8_t *)(uintptr_t)real_brk) {
                g_free = (struct block *)0;
                break;
            }
            fl_remove(f);
            if (sz - need >= BLK_HDR + 64) {
                struct block *tail = (struct block *)(void *)((uint8_t *)f + need);
                tail->size = sz - need;
                tail->next = tail->prev = 0;
                f->size = need | BLK_USED;
                fl_insert(tail);
            } else {
                f->size = sz | BLK_USED;
            }
            return (void *)((uint8_t *)f + BLK_HDR);
        }
        if (heap_grow(need)) break;
    }
    errno = ENOMEM;
    return (void *)0;
}
void *calloc(size_t n, size_t sz)
{
    if (sz && n > (size_t)-1 / sz) { errno = ENOMEM; return (void *)0; }
    size_t total = n * sz;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}
void free(void *p)
{
    if (!p) return;
    struct block *b = (struct block *)(void *)((uint8_t *)p - BLK_HDR);
    if (!(b->size & BLK_USED)) return;         /* 双重释放保护 */
    b->size &= ~BLK_USED;
    coalesce(b);
}
void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (!n) { free(p); return (void *)0; }
    struct block *b = (struct block *)(void *)((uint8_t *)p - BLK_HDR);
    uint64_t old = BLK_SIZE(b) - BLK_HDR;
    if (n <= old) return p;
    void *q = malloc(n);
    if (!q) return (void *)0;
    memcpy(q, p, (size_t)old);
    free(p);
    return q;
}
void *sbrk(intptr_t inc)
{
    uint64_t old = ai_syscall3(AI_SYS_SBRK, (uint64_t)inc, 0, 0);
    return (old == (uint64_t)-1) ? (void *)-1 : (void *)(uintptr_t)old;
}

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
        /* 标准格式顺序：%[flags][width][.precision][length]conv。
           之前只认 length，遇到 "%.5f" 会把 '.' 落进 else 分支输出字面量
           且不消费 va_arg，实机诊断文本变成 "x[0]=%.5f"、max_err=%.7f
           （P17 串口实测），后续参数还会错位。 */
        while (*f == '-' || *f == '+' || *f == ' ' || *f == '#' || *f == '0') ++f;
        int width = 0;
        while (*f >= '0' && *f <= '9') { width = width * 10 + (*f++ - '0'); }
        if (*f == '*') { ++f; (void)va_arg(ap, int); }   /* 宽度由参数给出，暂不填充 */
        int prec = -1;
        if (*f == '.') {
            ++f; prec = 0;
            if (*f == '*') { ++f; prec = va_arg(ap, int); if (prec < 0) prec = -1; }
            else while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0');
        }
        int longness = 0;
        if (*f == 'l') { longness = 1; ++f; if (*f == 'l') { longness = 2; ++f; } }
        /* z/j/t 对应 size_t/intmax_t/ptrdiff_t，本 ABI 均为 64 位，按 long
           取 va_arg；h/hh 的实参仍按 int 传递，忽略修饰符即可。
           缺 z 时 %zu 会落进 else 分支输出 "%zu" 且不消费参数，导致后续
           %d 全部错位（P14 实机标记 "byte-diff=36" 的根因）。 */
        else if (*f == 'z' || *f == 'j' || *f == 't') { longness = 1; ++f; }
        else if (*f == 'h') { ++f; if (*f == 'h') ++f; }
        int upper = 0, sign = 0;
        (void)width;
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
        } else if (c == 'f' || c == 'F' || c == 'e' || c == 'E' ||
                   c == 'g' || c == 'G') {
            /* 定点渲染：e/g 也按 f 输出（上游探针只用 %f / %.Nf），
               但必须消费 double 参数，否则后续转换全部错位。 */
            double v = va_arg(ap, double);
            int pr = prec < 0 ? 6 : (prec > 18 ? 18 : prec);
            if (v < 0) { *p++ = '-'; v = -v; }
            if (!(v < 1e18)) { *p++ = 'i'; *p++ = 'n'; *p++ = 'f'; continue; }
            uint64_t ip = (uint64_t)v;
            double frac = v - (double)ip;
            uint64_t scale = 1;
            for (int k = 0; k < pr; ++k) scale *= 10;
            uint64_t fp = (uint64_t)(frac * (double)scale + 0.5);
            if (fp >= scale) { ++ip; fp -= scale; }
            put_digits(&p, ip, 10, 0, 0);
            if (pr) {
                if (p < end) *p++ = '.';
                char digs[20]; int nd = 0;
                if (!fp) { digs[nd++] = '0'; }
                else { while (fp) { digs[nd++] = (char)('0' + fp % 10); fp /= 10; } }
                for (int k = nd; k < pr && p < end; ++k) *p++ = '0';
                for (int k = nd - 1; k >= 0 && p < end; --k) *p++ = digs[k];
            }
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
/* 无缓冲 stdio：write() 直接落到 fd，fflush 恒成功。
   上游 ggml.c 的 GGML_LOG_DEBUG 路径会在 fprintf 后调 fflush(stderr)。 */
int fflush(FILE *f) { (void)f; return 0; }
int fputs(const char *s, FILE *f)
{ int fd = f ? f->fd : 1; return (fd >= 0 && fd <= 2) ? (int)write(fd, s, strlen(s)) : EOF; }
int putchar(int c) { char b = (char)c; return (int)write(1, &b, 1); }
off_t ftello(FILE *f) { return (off_t)lseek(f->fd - 1, 0, SEEK_CUR); }
int fseeko(FILE *f, off_t off, int whence)
{
    if (!f) return -1;
    off_t r = lseek(f->fd - 1, off, whence);
    if (r == (off_t)-1) return -1;
    f->eof = 0;
    return 0;
}
/* 无缓冲 stdio 的行读取：上游 ggml-cpu.cpp 读 /proc/cpuinfo、ggml-cpu.c
   读 /sys 时会调；AI OS 无这些文件，fopen 已返回 NULL，此实现仅为链接
   完整与将来真实文件读取用。逐字节 read 直到换行或缓冲满。 */
char *fgets(char *s, int n, FILE *f)
{
    if (!s || n <= 1 || !f) return (char *)0;
    int i = 0;
    while (i < n - 1) {
        char c;
        if (read(f->fd, &c, 1) != 1) break;
        s[i++] = c;
        if (c == '\n') break;
    }
    if (!i) return (char *)0;
    s[i] = 0;
    return s;
}
int fputc(int c, FILE *f)
{ char b = (char)c; int fd = f ? f->fd : 1;
  return (fd >= 0 && fd <= 2) ? (int)write(fd, &b, 1) : EOF; }
int getchar(void) { return EOF; }
#define FILE_SLOTS 16
static FILE g_files[FILE_SLOTS];
FILE *fopen(const char *path, const char *mode)
{
    (void)mode;                        /* 当前仅支持只读 */
    int fd = open(path, O_RDONLY);
    if (fd < 0) return (FILE *)0;
    for (int i = 0; i < FILE_SLOTS; ++i)
        if (!g_files[i].fd) { g_files[i].fd = fd + 1; g_files[i].eof = 0;
                              g_files[i].err = 0; return &g_files[i]; }
    close(fd);
    errno = ENOMEM;
    return (FILE *)0;
}
int fclose(FILE *f)
{
    if (!f) return -1;
    int r = close(f->fd - 1);
    f->fd = 0;          /* 归还 FILE 槽位，否则长探针链会耗尽 16 个槽 */
    return r;
}
int fseek(FILE *f, long off, int whence)
{
    if (!f) return -1;
    off_t r = lseek(f->fd - 1, (off_t)off, whence);
    if (r == (off_t)-1) return -1;
    f->eof = 0;
    return 0;
}
long ftell(FILE *f)
{ return f ? (long)lseek(f->fd - 1, 0, SEEK_CUR) : -1; }
int feof(FILE *f) { return f ? f->eof : 0; }
int ferror(FILE *f) { return f ? f->err : 0; }
void clearerr(FILE *f) { if (f) { f->eof = f->err = 0; } }
size_t fread(void *p, size_t sz, size_t n, FILE *f)
{
    if (!f || !sz || !n) return 0;
    ssize_t got = read(f->fd - 1, p, sz * n);
    if (got < 0) { f->err = 1; return 0; }
    if ((size_t)got < sz * n) f->eof = 1;
    return (size_t)got / sz;
}
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    if (sz == 0 || n == 0) return 0;
    if (f && f->fd >= 0 && f->fd <= 2) {
        /* 标准流走串口 WRITE；无文件写 syscall，故只支持 stdout/stderr */
        ssize_t w = write(f->fd, p, sz * n);
        return w < 0 ? 0 : (size_t)w / sz;
    }
    errno = ENOSYS;
    return 0;
}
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
int iscntrl(int c) { return (c >= 0 && c < 0x20) || c == 0x7f; }
int isgraph(int c) { return c > 0x20 && c < 0x7f; }
int ispunct(int c) { return isgraph(c) && !isalnum(c); }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }
double fabs(double x) { return x < 0 ? -x : x; }
double floor(double x) { return (double)(int64_t)(x < 0 ? x - 1 : x); }
double ceil(double x) { return (double)(int64_t)(x < 0 ? x : x + 1); }
double sqrt(double x) { return __builtin_sqrt(x); }
/* 交叉编译用 -fno-builtin，__builtin_exp/log/pow/fmod 会被 GCC 降级成
   对同名函数的调用，而函数体正是该 builtin -> 编出 `jmp exp` 的无限递归，
   一调用就栈溢出（P8 的 softmax 首次触发，实机 ring3 #PF）。
   这里给自包含的 double 实现：只用 C 运算与位操作，不依赖 libm.o，
   因此只链接 libc.o 的链路（CPython ABI 探针等）也不会缺符号。 */
static const double AI_LN2 = 0.6931471805599453;
double exp(double x)
{
    if (x > 709.0) return __builtin_huge_val();
    if (x < -745.0) return 0.0;
    double kd = x * 1.4426950408889634;
    double k = (double)(int64_t)(kd >= 0 ? kd + 0.5 : kd - 0.5);
    double r = x - k * AI_LN2;                 /* |r| <= 0.347 */
    double p = 1.0 + r * (1.0 + r * (0.5 + r * (1.0/6.0 + r * (1.0/24.0 +
              r * (1.0/120.0 + r * (1.0/720.0 + r * (1.0/5040.0 +
              r * (1.0/40320.0))))))));
    union { double d; uint64_t u; } s = { .u = (uint64_t)((int64_t)k + 1023) << 52 };
    return p * s.d;
}
double log(double x)
{
    if (isnan(x) || x < 0.0) return __builtin_nan("");
    if (x == 0.0) return -__builtin_huge_val();
    union { double d; uint64_t u; } v = { .d = x };
    int e = (int)((v.u >> 52) & 0x7ff) - 1023;
    v.u = (v.u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL; /* m in [1,2) */
    double m = v.d;
    if (m > 1.4142135623730951) { m *= 0.5; ++e; }
    double s = (m - 1.0) / (m + 1.0);        /* |s| <= 0.1716 */
    double s2 = s * s, a = s, sum = s;
    for (int i = 1; i <= 12; ++i) { a *= s2; sum += a / (double)(2 * i + 1); }
    return 2.0 * sum + (double)e * AI_LN2;
}
double pow(double x, double y)
{
    if (y == 0.0) return 1.0;
    if (x == 0.0) return y > 0 ? 0.0 : __builtin_huge_val();
    if (x < 0.0) return __builtin_nan("");
    return exp(y * log(x));
}
double fmod(double x, double y)
{
    if (y == 0.0) return __builtin_nan("");
    double q = x / y;
    if (q > 9e15 || q < -9e15) return x;
    return x - (double)(int64_t)q * y;
}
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

/* ---------------- 文件映射（AI_SYS_MMAP / MUNMAP） ---------------- */
void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    (void)addr;
    /* P23：MAP_SHARED 走内核全局页缓存（共享物理页 + 脏页写回） */
    uint64_t p = (uint64_t)prot |
                 ((flags & MAP_SHARED) ? (uint64_t)AI_PROT_SHARED : 0);
    uint64_t r = ai_syscall4(AI_SYS_MMAP, (uint64_t)fd, (uint64_t)off,
                             (uint64_t)len, p);
    if (r == (uint64_t)-1) { errno = ENOMEM; return (void *)-1; }
    return (void *)(uintptr_t)r;
}
/* P23：脏页写回（返回实际写回的页数） */
int msync(void *addr, size_t len, int flags)
{
    (void)flags;
    return (int)ai_syscall3(AI_SYS_MSYNC, (uint64_t)(uintptr_t)addr, len, 0);
}
int munmap(void *addr, size_t len)
{
    int r = (int)ai_syscall3(AI_SYS_MUNMAP, (uint64_t)(uintptr_t)addr, len, 0);
    if (r) errno = EINVAL;
    return r;
}

/* ---------------- P22：真线程 + futex 同步 ----------------
 * AI_SYS_THREAD 在内核建独立调度实体（共享地址空间、私有栈）；互斥锁、
 * 条件变量、join、once 全部用 AI_SYS_FUTEX 在内核等待队列上睡眠。
 * 单核抢占调度下仍需真原子指令：切线程可能发生在任意两条指令之间。
 */
#define AI_THR_MAX 16
struct ai_thr_ent {
    pthread_t tid;
    volatile int done;
    void *(*fn)(void *);
    void *arg;
    void *ret;
};
static struct ai_thr_ent g_thr[AI_THR_MAX];

static void *ai_thread_trampoline(void *p)
{
    struct ai_thr_ent *e = (struct ai_thr_ent *)p;
    void *r = e->fn(e->arg);
    e->ret = r;
    __atomic_store_n(&e->done, 1, __ATOMIC_RELEASE);
    ai_syscall4(AI_SYS_FUTEX, (uint64_t)(uintptr_t)&e->done,
                AI_FUTEX_WAKE, 0, AI_FUTEX_WAKE_ALL);
    ai_syscall3(AI_SYS_TEXIT, 0, 0, 0);      /* 不返回 */
    return r;
}

static uint64_t ai_futex_wait(const volatile int *w, uint32_t val)
{
    return ai_syscall4(AI_SYS_FUTEX, (uint64_t)(uintptr_t)w,
                       AI_FUTEX_WAIT, val, 0);
}
static uint64_t ai_futex_wake(const volatile int *w, int n)
{
    return ai_syscall4(AI_SYS_FUTEX, (uint64_t)(uintptr_t)w,
                       AI_FUTEX_WAKE, 0, (uint64_t)(uint32_t)n);
}

int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg)
{
    (void)attr;
    if (!fn) return EINVAL;
    int slot = -1;
    for (int i = 0; i < AI_THR_MAX; ++i)
        if (__atomic_load_n(&g_thr[i].tid, __ATOMIC_ACQUIRE) == 0) { slot = i; break; }
    if (slot < 0) return EAGAIN;
    struct ai_thr_ent *e = &g_thr[slot];
    e->fn = fn; e->arg = arg; e->ret = 0;
    __atomic_store_n(&e->done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&e->tid, (pthread_t)(uintptr_t)-1, __ATOMIC_RELEASE);
    uint64_t r = ai_syscall3(AI_SYS_THREAD,
                             (uint64_t)(uintptr_t)ai_thread_trampoline,
                             (uint64_t)(uintptr_t)e, 0);
    if ((int64_t)r < 0) {
        __atomic_store_n(&e->tid, 0, __ATOMIC_RELEASE);
        return EAGAIN;
    }
    __atomic_store_n(&e->tid, (pthread_t)r, __ATOMIC_RELEASE);
    if (t) *t = (pthread_t)r;
    return 0;
}

int pthread_join(pthread_t t, void **ret)
{
    struct ai_thr_ent *e = 0;
    for (int i = 0; i < AI_THR_MAX; ++i)
        if (__atomic_load_n(&g_thr[i].tid, __ATOMIC_ACQUIRE) == t) {
            e = &g_thr[i]; break;
        }
    if (!e) return EINVAL;
    while (!__atomic_load_n(&e->done, __ATOMIC_ACQUIRE)) ai_futex_wait(&e->done, 0);
    if (ret) *ret = e->ret;
    __atomic_store_n(&e->tid, 0, __ATOMIC_RELEASE);
    return 0;
}

pthread_t pthread_self(void) { return (pthread_t)ai_syscall0(AI_SYS_GETPID); }

/* 三态互斥：0=未锁，1=已锁无等待者，2=已锁有等待者 */
int pthread_mutex_init(pthread_mutex_t *m, const void *a)
{ (void)a; if (!m) return EINVAL;
  __atomic_store_n(&m->word, 0, __ATOMIC_RELEASE); return 0; }
int pthread_mutex_lock(pthread_mutex_t *m)
{
    if (!m) return EINVAL;
    int expected = 0;
    if (__atomic_compare_exchange_n(&m->word, &expected, 1, 0,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    for (;;) {
        int old = __atomic_exchange_n(&m->word, 2, __ATOMIC_ACQUIRE);
        if (old == 0) return 0;
        ai_futex_wait(&m->word, 2);
    }
}
int pthread_mutex_unlock(pthread_mutex_t *m)
{
    if (!m) return EINVAL;
    int old = __atomic_exchange_n(&m->word, 0, __ATOMIC_RELEASE);
    if (old == 2) ai_futex_wake(&m->word, 1);
    return 0;
}
int pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }

int pthread_cond_init(pthread_cond_t *c, const void *a)
{ (void)a; if (!c) return EINVAL;
  __atomic_store_n(&c->seq, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&c->waiters, 0, __ATOMIC_RELEASE); return 0; }
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    if (!c || !m) return EINVAL;
    int seq = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE);
    __atomic_fetch_add(&c->waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_unlock(m);
    for (;;) {
        ai_futex_wait(&c->seq, (uint32_t)seq);
        if (__atomic_load_n(&c->seq, __ATOMIC_ACQUIRE) != seq) break;
    }
    __atomic_fetch_sub(&c->waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_lock(m);
    return 0;
}
int pthread_cond_signal(pthread_cond_t *c)
{
    if (!c) return EINVAL;
    __atomic_fetch_add(&c->seq, 1, __ATOMIC_RELEASE);
    ai_futex_wake(&c->seq, 1);
    return 0;
}
int pthread_cond_broadcast(pthread_cond_t *c)
{
    if (!c) return EINVAL;
    __atomic_fetch_add(&c->seq, 1, __ATOMIC_RELEASE);
    ai_futex_wake(&c->seq, AI_FUTEX_WAKE_ALL);
    return 0;
}
int pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }

int pthread_once(pthread_once_t *o, void (*fn)(void))
{
    if (!o) return EINVAL;
    int expected = 0;
    if (__atomic_compare_exchange_n(&o->done, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (fn) fn();
        __atomic_store_n(&o->done, 2, __ATOMIC_RELEASE);
        ai_futex_wake(&o->done, AI_FUTEX_WAKE_ALL);
        return 0;
    }
    while (__atomic_load_n(&o->done, __ATOMIC_ACQUIRE) != 2)
        ai_futex_wait(&o->done, 1);
    return 0;
}
int sched_setaffinity(int pid, size_t sz, const void *mask)
{ (void)pid; (void)sz; (void)mask; return 0; }
int sched_getaffinity(int pid, size_t sz, void *mask)
{ (void)pid; (void)sz; if (mask) *(unsigned char *)mask = 1; return 0; }
unsigned int hardware_concurrency_stub(void) { return 1; }

/* ---------------- 命令行解析 ---------------- */
char *optarg = 0;
int optind = 1, opterr = 1, optopt = 0;
int getopt(int argc, char *const argv[], const char *opts)
{
    static int pos = 1;
    if (optind >= argc || !argv[optind] || argv[optind][0] != '-') return -1;
    char c = argv[optind][pos];
    if (!c) { ++optind; pos = 1; return getopt(argc, argv, opts); }
    const char *q = opts;
    for (; *q; ++q) if (*q == c) break;
    if (!*q) { optopt = c; return '?'; }
    if (q[1] == ':') {
        if (argv[optind][pos + 1]) { optarg = (char *)&argv[optind][pos + 1]; ++optind; pos = 1; }
        else if (optind + 1 < argc) { optarg = (char *)argv[optind + 1]; optind += 2; pos = 1; }
        else { optopt = c; return '?'; }
    } else {
        optarg = 0;
        if (!argv[optind][pos + 1]) { ++optind; pos = 1; } else ++pos;
    }
    return c;
}
