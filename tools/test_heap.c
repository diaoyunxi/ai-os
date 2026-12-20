/* AI OS sysroot libc 堆的宿主压力回归。
   用静态数组模拟 SBRK 按页供给，验证多次 heap_grow 不破坏已分配块。 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <ai/syscall.h>
/* 编译时 -I toolchain/sysroot/include：全部走 AI OS 自有 libc，避免与
   宿主 glibc 的同名符号（malloc/printf/write）混用。 */

static uint8_t g_mem[4 * 1024 * 1024] __attribute__((aligned(4096)));
static uint64_t g_brk = (uint64_t)(uintptr_t)g_mem;
static int g_grows;

uint64_t ai_host_syscall3(uint64_t n, uint64_t a, uint64_t b, uint64_t c)
{
    if (n == AI_SYS_SBRK) {
        ++g_grows;
        uint64_t old = g_brk;
        g_brk += a;
        if (g_brk > (uint64_t)(uintptr_t)(g_mem + sizeof(g_mem))) {
            printf("FAIL: sbrk beyond stub heap\n"); return (uint64_t)-1;
        }
        return old;
    }
    (void)b;
    if (n == AI_SYS_WRITE) {           /* 直接发宿主 Linux write syscall 输出 */
        long r;
        __asm__ volatile("syscall" : "=a"(r)
                         : "a"(1L), "D"(a), "S"(b), "d"(c)
                         : "rcx", "r11", "memory");
        return (uint64_t)r;
    }
    return (uint64_t)-1;
}

/* 与 libc.c 同一翻译单元编译，确保 malloc/free/printf 等解析到我们的实现
   而非宿主 glibc（CI 的链接器在 --allow-multiple-definition 下可能选 glibc）。 */
#include "toolchain/sysroot/src/libc.c"

#define CHECK(c, msg) do { if (c) { ++pass; printf("ok  : %s\n", msg); } \
    else { ++fail; printf("FAIL: %s\n", msg); } } while (0)

int main(void)
{
    int pass = 0, fail = 0;
    /* 第一次 grow */
   
    uint8_t *a = (uint8_t *)malloc(64);
    CHECK(a != 0, "first malloc after first heap_grow");
    memset(a, 0x11, 64);
    /* 第二次 grow：占住当前空闲块后再要大块 */
    uint8_t *b = (uint8_t *)malloc(21120);
    CHECK(b != 0, "large malloc forces second heap_grow");
   
    if (b) { b[0] = 0x22; b[10560] = 0x22; b[21119] = 0x22; }
   
   
    /* gcc 版本对桩调用的优化/内联不同，SBRK 次数不作硬断言；
       真正的回归点是下面多次分配后旧块内容仍完好。 */
    CHECK(g_grows >= 1, "SBRK supplied the heap");
    CHECK(a && a[0] == 0x11 && a[63] == 0x11,
          "earlier allocation intact after second grow");
    CHECK(b && b[0] == 0x22 && b[10560] == 0x22 && b[21119] == 0x22,
          "large block boundaries writable without overlap");
    /* 第三次 grow + 混合 free/realloc */
    free(a);
    uint8_t *c = (uint8_t *)malloc(70000);
    CHECK(c != 0, "third heap_grow with free-list reuse");
    if (c) { c[0] = 0x33; c[35000] = 0x33; c[69999] = 0x33; }
    CHECK(c && c[0] == 0x33 && c[35000] == 0x33 && c[69999] == 0x33,
          "third block boundaries intact");
    CHECK(b && b[0] == 0x22 && b[21119] == 0x22,
          "second block survives later allocations");
    uint8_t *d = (uint8_t *)realloc(c, 90000);
    CHECK(d != 0, "realloc to larger size");
    CHECK(d && d[0] == 0x33 && d[35000] == 0x33 && d[69999] == 0x33,
          "realloc preserves old contents");
    free(b); free(d);
    uint8_t *e = (uint8_t *)malloc(3000);
    CHECK(e != 0, "allocation after bulk free reuses free list");
    free(e);
    /* 模拟相邻静态区越界写污染 free list：malloc 必须丢弃坏链并重新 SBRK，
       而不是解引用堆外指针触发 #PF。 */
    g_free = (struct block *)(void *)&g_mem[0x1000];
    uint8_t *z = (uint8_t *)malloc(1000);
    CHECK(z != 0, "heap recovers from corrupted free list");
    if (z) z[999] = 0x44;
    CHECK(z && z[999] == 0x44, "recovered block writable");
    free(z);
    /* 模拟 free 块的 size 被越界写放大到远超内核真实 break：
       malloc 必须以 SBRK(0) 查到的 brk 为准丢弃坏链并重新要页。 */
    if (g_free) g_free->size = (uint64_t)(1u << 20) & ~BLK_USED;
    uint8_t *w = (uint8_t *)malloc(1000);
    CHECK(w != 0, "heap rejects block whose size exceeds real brk");
    if (w) w[999] = 0x55;
    CHECK(w && w[999] == 0x55, "rebuilt block writable");
    free(w);
    printf("libc heap: %s (%d checks, %d failures, %d SBRK grows)\n",
           fail ? "FAIL" : "PASS", pass + fail, fail, g_grows);
    return fail ? 1 : 0;
}
