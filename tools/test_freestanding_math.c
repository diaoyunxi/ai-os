/* 回归：sysroot 的 double exp/log/pow/fmod 在 -fno-builtin 下不得自递归。
   用与交叉编译相同的 -fno-builtin 编译真实 sysroot libc.c / libm.c，
   与 Python 预算的参考值比对；若退化成 `jmp self`，首次调用即栈溢出崩溃。 */
#include <stdio.h>
#include <math.h>

/* 绕过 sysroot printf/write 的符号覆盖，直接做宿主 write 系统调用，
   这样回归结果在 host 上可见。 */
static long host_write(void *p, unsigned long n)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r)
                     : "a"(1L), "D"(1L), "S"(p), "d"(n)
                     : "rcx", "r11", "memory");
    return r;
}
uint64_t ai_host_syscall3(uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    if (n == 0) return (uint64_t)host_write((void *)(uintptr_t)b, (unsigned long)c);
    (void)a; return 0;
}

struct ref { double (*fn)(double); double x; double want; const char *name; };
static double p2(double x) { return x; }

int main(void)
{
    static const struct { const char *name; double x, want; } exp_r[] = {
        {"exp(0)", 0.0, 1.0}, {"exp(1)", 1.0, 2.718281828459045},
        {"exp(-1)", -1.0, 0.3678794411714423},
        {"exp(0.5)", 0.5, 1.6487212707001282},
        {"exp(3.7)", 3.7, 40.44730461006725},
        {"exp(10)", 10.0, 22026.465794806718},
    };
    static const struct { const char *name; double x, want; } log_r[] = {
        {"log(1)", 1.0, 0.0}, {"log(2)", 2.0, 0.6931471805599453},
        {"log(10)", 10.0, 2.302585092994046},
        {"log(0.5)", 0.5, -0.6931471805599453},
    };
    int fail = 0, total = 0;
#define CK(expr, want, name) do { \
        double g = (expr), w = (want); \
        double e = g - w; if (e < 0) e = -e; \
        double tol = 2e-5 * (1.0 + (w < 0 ? -w : w)); \
        ++total; if (!(e <= tol)) { ++fail; \
            printf("FAIL %-12s got=%.9f want=%.9f\n", name, g, w); } \
    } while (0)
    for (unsigned i = 0; i < sizeof(exp_r)/sizeof(exp_r[0]); ++i)
        CK(exp(exp_r[i].x), exp_r[i].want, exp_r[i].name);
    for (unsigned i = 0; i < sizeof(log_r)/sizeof(log_r[0]); ++i)
        CK(log(log_r[i].x), log_r[i].want, log_r[i].name);
    CK(pow(2.0, 10.0), 1024.0, "pow(2,10)");
    CK(pow(1.5, 3.0), 3.375, "pow(1.5,3)");
    CK(pow(3.0, 2.5), 15.588457268119896, "pow(3,2.5)");
    CK(fmod(5.5, 2.0), 1.5, "fmod(5.5,2)");
    CK(fmod(10.0, 3.0), 1.0, "fmod(10,3)");
    CK(sqrt(2.0), 1.4142135623730951, "sqrt(2)");
    printf("freestanding double math: %s (%d checks, %d failures)\n",
           fail ? "FAIL" : "PASS", total, fail);
    (void)p2;
    return fail ? 1 : 0;
}
