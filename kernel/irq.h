#ifndef AI_KERNEL_IRQ_H
#define AI_KERNEL_IRQ_H
#include <stdint.h>

#define IRQ_TIMER  0
#define IRQ_NET   11

typedef void (*irq_handler_t)(void);

void irq_init(void);                     /* IDT + 8259A PIC 重映射 */
void irq_register(uint8_t irq, irq_handler_t h);
void irq_enable(void);
void pit_init(uint32_t hz);              /* 8254 周期定时 */
uint64_t irq_ticks(void);                /* 自启动以来的 tick 数 */
void irq_tick_hook(void (*fn)(void));    /* 每 tick 回调（协议栈定时器） */

#endif
