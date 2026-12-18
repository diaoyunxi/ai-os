/* AI OS PS/2 8042 键盘驱动（QEMU -device 默认提供 i8042 + AT 键盘） */
#include <stdint.h>
#include "kbd.h"
#include "irq.h"

#define KBD_DATA 0x60
#define KBD_STATUS 0x64
#define RING 256

static volatile uint8_t ring[RING];
static volatile unsigned head, tail;
static int shift, caps, ctrl;

static inline uint8_t inb(uint16_t p)
{ uint8_t v; __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(p)); return v; }

static const char scancode[128] = {
    0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t', 'q',
    'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0, 'a', 's', 'd',
    'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v', 'b',
    'n', 'm', ',', '.', '/', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

};
static const char scancode_shift[128] = {
    0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t', 'Q',
    'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0, 'A', 'S', 'D',
    'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V', 'B',
    'N', 'M', '<', '>', '?', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

};

static void push(uint8_t c)
{
    unsigned n = (head + 1) % RING;
    if (n != tail) { ring[head] = c; head = n; }
}

static void kbd_isr(void)
{
    uint8_t st = inb(KBD_STATUS);
    if (!(st & 1)) return;
    uint8_t sc = inb(KBD_DATA);
    if (sc & 0x80) {                 /* break */
        sc &= 0x7f;
        if (sc == 0x2a || sc == 0x36) shift = 0;
        if (sc == 0x1d) ctrl = 0;
        return;
    }
    if (sc == 0x2a || sc == 0x36) { shift = 1; return; }
    if (sc == 0x1d) { ctrl = 1; return; }
    if (sc == 0x3a) { caps ^= 1; return; }
    char c = shift ? scancode_shift[sc] : scancode[sc];
    if (c >= 'A' && c <= 'Z' && caps && !shift) c += 32;
    if (c >= 'a' && c <= 'z' && caps && shift) c -= 32;
    int ctrl_space = 0;
    if (ctrl && c == ' ') { c = 0; ctrl_space = 1; }   /* Ctrl+Space 切中英文 */
    else if (ctrl && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);  /* Ctrl+A..Z */
    if (c || ctrl_space) push((uint8_t)c);
}

void kbd_init(void) { irq_register(1, kbd_isr); }

int kbd_getc(void)
{
    if (head == tail) return -1;
    uint8_t c = ring[tail];
    tail = (tail + 1) % RING;
    return c;
}

int kbd_available(void) { return head != tail; }
