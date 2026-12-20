/* AI 内核最小控制台：VGA 文本缓冲 + COM1 串口（QEMU -serial 可见） */
#include "console.h"

#define COM1        0x3f8
#define VGA_COLS    80
#define VGA_ROWS    25
#define VGA_ATTR    0x1f        /* 白字蓝底 */

static volatile uint16_t *const vga = (volatile uint16_t *)0xb8000;
static unsigned g_row, g_col;
static console_sink_t g_sink;

static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ volatile("outb %b0, %w1" : : "a"(val), "d"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(port));
    return v;
}

static void scroll(void)
{
    for (unsigned y = 1; y < VGA_ROWS; ++y)
        for (unsigned x = 0; x < VGA_COLS; ++x)
            vga[(y - 1) * VGA_COLS + x] = vga[y * VGA_COLS + x];
    for (unsigned x = 0; x < VGA_COLS; ++x)
        vga[(VGA_ROWS - 1) * VGA_COLS + x] = (uint16_t)(VGA_ATTR << 8 | ' ');
    g_row = VGA_ROWS - 1;
}

void console_init(void)
{
    outb(0x402, 'Y'); outb(0x402, '\r'); outb(0x402, '\n');
    outb(COM1 + 1, 0x00);      /* 关中断 */
    outb(COM1 + 3, 0x80);      /* DLAB */
    outb(COM1 + 0, 0x01);      /* 除数 1 -> 115200 */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);      /* 8N1 */
    outb(COM1 + 2, 0xc7);      /* FIFO + 清 */
    outb(COM1 + 4, 0x0b);
    for (unsigned i = 0; i < VGA_ROWS * VGA_COLS; ++i)
        vga[i] = (uint16_t)(VGA_ATTR << 8 | ' ');
    g_row = g_col = 0;
    outb(0x402, 'X'); outb(0x402, '\r'); outb(0x402, '\n');
}

void console_set_sink(console_sink_t fn) { g_sink = fn; }

static void console_putc_raw(char c)
{
    /* 无显示设备的 QEMU/CI 环境里 0x402 是 isa-debugcon 独立通道；
       镜像一份输出，headless 冒烟才能验收内核日志。实机上该端口通常未使用。 */
    outb(0x402, (uint8_t)c);

    /* 等 THRE 必须有界：某些固件/虚拟 UART 不会置位 THRE，
       无限等待会让内核在第一条输出处停摆。超时就跳过 0x3f8 这一路。 */
    uint32_t spin = 0;
    while (!(inb(COM1 + 5) & 0x20) && ++spin < 256)
        __asm__ volatile("pause");
    if (inb(COM1 + 5) & 0x20)
        outb(COM1, (uint8_t)c);

    if (c == '\r') { g_col = 0; return; }
    if (c == '\n') {
        g_col = 0;
        if (++g_row >= VGA_ROWS) scroll();
        return;
    }
    if (c == '\b') {
        if (g_col) --g_col;
        vga[g_row * VGA_COLS + g_col] = (uint16_t)(VGA_ATTR << 8 | ' ');
        return;
    }
    vga[g_row * VGA_COLS + g_col] = (uint16_t)(VGA_ATTR << 8 | (uint8_t)c);
    if (++g_col >= VGA_COLS) {
        g_col = 0;
        if (++g_row >= VGA_ROWS) scroll();
    }
}

void console_putc(char c)
{
    if (g_sink) g_sink(&c, 1);
    console_putc_raw(c);
}

void console_puts(const char *s)
{
    uint32_t n = 0;
    while (s[n]) ++n;
    if (g_sink && n) g_sink(s, n);
    for (uint32_t i = 0; i < n; ++i) console_putc_raw(s[i]);
}

void console_serial_write(const char *s, uint64_t n)
{
    for (uint64_t i = 0; i < n; ++i) {
        uint32_t spin = 0;
        /* 115200 波特下 16 字节 FIFO 排空约 1.4ms；256/8192 次 pause
           不够时 THRE 未置位就会主动跳过该字节，表现为随机丢一整行标记。
           放大到 65536 覆盖 FIFO 排空，仍保有上界避免固件无串口时死等。 */
        while (!(inb(COM1 + 5) & 0x20) && ++spin < 65536)
            __asm__ volatile("pause");
        if (inb(COM1 + 5) & 0x20)
            outb(COM1, (uint8_t)s[i]);
    }
}

void console_put_hex(uint64_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    console_puts("0x");
    for (int i = 60; i >= 0; i -= 4)
        console_putc(digits[(v >> i) & 0xf]);
}

void console_put_u64(uint64_t v)
{
    char buf[21];
    int n = 0;
    if (!v) buf[n++] = '0';
    while (v) { buf[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) console_putc(buf[--n]);
}
