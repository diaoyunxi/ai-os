#ifndef AI_KERNEL_KBD_H
#define AI_KERNEL_KBD_H

/* PS/2 8042 键盘：IRQ1，扫描码集 1 -> ASCII，环形缓冲 */
void kbd_init(void);
int  kbd_getc(void);          /* -1 = 无输入 */
int  kbd_available(void);

#endif
