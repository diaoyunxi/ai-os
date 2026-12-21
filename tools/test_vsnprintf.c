/* AI OS sysroot vsnprintf 格式回归：长度修饰符与 va_arg 消费顺序。
   与 libc.c 同一翻译单元编译，避免与宿主 glibc 同名符号混用。 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <ai/syscall.h>

uint64_t ai_host_syscall3(uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    if (n == AI_SYS_WRITE) {
        long r;
        __asm__ volatile("syscall" : "=a"(r)
                         : "a"(1L), "D"(a), "S"(b), "d"(c)
                         : "rcx", "r11", "memory");
        return (uint64_t)r;
    }
    (void)b; return (uint64_t)-1;
}

#include "toolchain/sysroot/src/libc.c"

static int pass, fail;
#define CHECK(c, msg) do { ++pass; if (!(c)) { ++fail; \
    printf("FAIL: %s\n", msg); } } while (0)

int main(void)
{
    char b[256];
    /* 核心回归：%zu 必须消费 64 位参数，后续 %d 不能错位 */
    snprintf(b, sizeof(b), "base quantize_chunk: %zu bytes, byte-diff=%d",
             (size_t)36, 0);
    CHECK(!strcmp(b, "base quantize_chunk: 36 bytes, byte-diff=0"),
          "%zu consumes size_t and does not shift %d");
    printf("fmt: %s\n", b);

    snprintf(b, sizeof(b), "%zu/%d/%zu", (size_t)4096, 7, (size_t)123456789);
    CHECK(!strcmp(b, "4096/7/123456789"), "multiple %zu with interleaved %d");

    snprintf(b, sizeof(b), "%llu %lld %lu %ld", 18446744073709551615ULL,
             -9223372036854775807LL, 4294967295UL, -42L);
    CHECK(!strcmp(b, "18446744073709551615 -9223372036854775807 4294967295 -42"),
          "ll/l length modifiers");

    snprintf(b, sizeof(b), "%jd %zu %td", (intmax_t)-9, (size_t)8,
             (ptrdiff_t)-3);
    CHECK(!strcmp(b, "-9 8 -3"), "j/z/t modifiers");

    snprintf(b, sizeof(b), "%hd %hhd %d", (int)-5, (int)-2, 11);
    CHECK(!strcmp(b, "-5 -2 11"), "h/hh ignored without shifting args");

    snprintf(b, sizeof(b), "%s:%x:%p:%%", "ok", 255, (void *)0xabc);
    CHECK(!strcmp(b, "ok:ff:0xabc:%"), "s/x/p/%% intact");

    /* P17：精度与 %f 必须真实渲染并消费 double，不输出字面量 "%.5f" */
    snprintf(b, sizeof(b), "x=%.5f w=%.5f", 0.5 * 0.644217687237691, 0.24455);
    CHECK(!strcmp(b, "x=0.32211 w=0.24455"), "%.5f renders and consumes double");
    printf("fmt: %s\n", b);

    snprintf(b, sizeof(b), "err=%.7f n=%d", 0.0000001, 24);
    CHECK(!strcmp(b, "err=0.0000001 n=24"), "%.7f precision, no arg shift");
    printf("fmt: %s\n", b);

    snprintf(b, sizeof(b), "%f/%.2f/%zu/%d", 1.25, -3.14159, (size_t)9, 7);
    CHECK(!strcmp(b, "1.250000/-3.14/9/7"), "default %f precision + mixed conversions");
    printf("fmt: %s\n", b);

    printf("vsnprintf formats: %s (%d checks, %d failures)\n",
           fail ? "FAIL" : "PASS", pass, fail);
    return fail ? 1 : 0;
}
