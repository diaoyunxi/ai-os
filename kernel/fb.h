#ifndef AI_KERNEL_FB_H
#define AI_KERNEL_FB_H

#include <stdint.h>
#include <ai/boot_info.h>

/* UEFI GOP 线性帧缓冲控制台：支持 UTF-8 中英文混排 */
int  fb_init(const struct ai_boot_info *bi);
int  fb_ready(void);
int  fb_set_scale(uint32_t s);
uint32_t fb_scale(void);
uint32_t fb_rows(void);
uint32_t fb_cols(void);
uint32_t fb_line(void);
void fb_move_to_line(uint32_t row);
void fb_clear_line(uint32_t row);
void fb_clear(void);
void fb_set_fg(uint32_t rgb);
void fb_set_bg(uint32_t rgb);
void fb_putc_utf8(uint32_t cp);
void fb_puts(const char *utf8);

#endif
