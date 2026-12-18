#ifndef AI_FONT_H
#define AI_FONT_H

#include <stdint.h>

/* AI OS 内置点阵字库：ASCII 8x16，CJK 16x16，均为 1bpp 行主序
   （每行字节数 = 单元宽/8，最高位 = 最左像素）。
   字库由 tools/mkfont.py 生成，随内核镜像一起装载，不依赖文件系统。 */
#define AI_FONT_HEIGHT       16
#define AI_FONT_W_LATIN      8
#define AI_FONT_W_CJK       16

struct ai_font_glyph {
    uint32_t codepoint;
    uint8_t  bits[32];          /* 16 行 x 2 字节 */
};

extern const uint8_t ai_font_ascii[95][16];          /* 0x20..0x7E */
extern const struct ai_font_glyph ai_font_cjk[];     /* 按码点升序 */
extern const unsigned ai_font_cjk_count;

/* 返回字形位图；找不到时回退 '?'。cell_w 输出单元宽度（8 或 16）。 */
const uint8_t *ai_font_lookup(uint32_t cp, unsigned *cell_w);

#endif /* AI_FONT_H */
