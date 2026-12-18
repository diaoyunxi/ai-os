#ifndef AI_KERNEL_UART_RX_H
#define AI_KERNEL_UART_RX_H
/* COM1 IRQ4 输入，支持 UTF-8 字节流（中文可从串口直接输入） */
void uart_rx_init(void);
int  uart_rx_getc(void);
#endif
