/* AI OS COM1 接收中断：IRQ4，UART 16550，供串口终端输入中英文 */
#include <stdint.h>
#include "uart_rx.h"
#include "irq.h"

#define COM1 0x3f8
#define RING 512
static volatile uint8_t ring[RING];
static volatile unsigned head, tail;

static inline void outb(uint16_t p, uint8_t v)
{ __asm__ volatile("outb %b0, %w1" : : "a"(v), "d"(p)); }
static inline uint8_t inb(uint16_t p)
{ uint8_t v; __asm__ volatile("inb %w1, %b0" : "=a"(v) : "d"(p)); return v; }

static void uart_isr(void)
{
    while (inb(COM1 + 2) & 0x01) { }       /* 确认中断挂起 */
    for (int i = 0; i < 16 && (inb(COM1 + 5) & 1); ++i) {
        uint8_t c = inb(COM1);
        unsigned n = (head + 1) % RING;
        if (n != tail) { ring[head] = c; head = n; }
    }
}

void uart_rx_init(void)
{
    outb(COM1 + 1, 0x01);        /* IER: RX available interrupt */
    irq_register(4, uart_isr);
}

int uart_rx_getc(void)
{
    if (head == tail) return -1;
    uint8_t c = ring[tail];
    tail = (tail + 1) % RING;
    return c;
}
