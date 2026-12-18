/* ==========================================================================
 * AI OS 图形控制台：在 UEFI GOP 线性帧缓冲上绘制点阵字体。
 * 支持 UTF-8 中英文混排、1~4 倍字体缩放、自动换行、整屏滚动与单行重绘
 * （CLI 行编辑器依赖 fb_clear_line / fb_move_to_line）。
 * 内核沿用 UEFI 恒等映射，fb_base 可直接当内存访问；bpp=32 时按 uint32 写。
 * ========================================================================== */
#include <ai/font.h>
#include "fb.h"

#define FB_DEFAULT_BG 0x00101830u      /* 深蓝底（低 24 位为 RGB） */
#define FB_DEFAULT_FG 0x00f0f0f0u

static volatile uint32_t *fb;
static uint32_t g_width, g_height, g_pitch;
static uint32_t g_fg = FB_DEFAULT_FG, g_bg = FB_DEFAULT_BG;
static uint32_t g_x, g_y;             /* g_x 像素，g_y 字符行 */
static uint32_t g_scale = 1;

static inline uint32_t cell_h(void) { return AI_FONT_HEIGHT * g_scale; }
static inline uint32_t rows_total(void) { return g_height / cell_h(); }

int fb_init(const struct ai_boot_info *bi)
{
    if (!bi || !bi->fb_base || bi->fb_bpp != 32 || !bi->fb_width ||
        !bi->fb_height || !bi->fb_pitch)
        return -1;
    fb = (volatile uint32_t *)(uintptr_t)bi->fb_base;
    g_width = bi->fb_width;
    g_height = bi->fb_height;
    g_pitch = bi->fb_pitch;
    g_x = g_y = 0;
    g_scale = 1;
    g_fg = FB_DEFAULT_FG;
    g_bg = FB_DEFAULT_BG;
    fb_clear();
    return 0;
}

void fb_clear(void)
{
    if (!fb) return;
    for (uint32_t y = 0; y < g_height; ++y)
        for (uint32_t x = 0; x < g_width; ++x)
            fb[y * g_pitch + x] = g_bg;
    g_x = g_y = 0;
}

void fb_set_fg(uint32_t rgb) { g_fg = rgb & 0x00ffffffu; }
void fb_set_bg(uint32_t rgb) { g_bg = rgb & 0x00ffffffu; }
int  fb_ready(void) { return fb != (volatile uint32_t *)0; }
uint32_t fb_scale(void) { return g_scale; }
uint32_t fb_rows(void) { return rows_total(); }
uint32_t fb_cols(void) { return g_width / (AI_FONT_W_LATIN * g_scale); }
uint32_t fb_line(void) { return g_y; }

int fb_set_scale(uint32_t s)
{
    if (s < 1 || s > 4) return -1;
    g_scale = s;
    fb_clear();
    return 0;
}

/* 把光标移到指定字符行行首（CLI 重绘输入行用） */
void fb_move_to_line(uint32_t row)
{
    uint32_t r = rows_total();
    g_y = row >= r ? r - 1 : row;
    g_x = 0;
}

void fb_clear_line(uint32_t row)
{
    if (!fb || row >= rows_total()) return;
    uint32_t y0 = row * cell_h();
    for (uint32_t y = y0; y < y0 + cell_h() && y < g_height; ++y)
        for (uint32_t x = 0; x < g_width; ++x)
            fb[y * g_pitch + x] = g_bg;
}

static void fb_scroll(void)
{
    uint32_t rows = rows_total();
    uint32_t h = cell_h();
    if (rows < 2) return;
    for (uint32_t y = h; y < rows * h; ++y)
        for (uint32_t x = 0; x < g_width; ++x)
            fb[(y - h) * g_pitch + x] = fb[y * g_pitch + x];
    for (uint32_t y = (rows - 1) * h; y < rows * h; ++y)
        for (uint32_t x = 0; x < g_width; ++x)
            fb[y * g_pitch + x] = g_bg;
    g_y = rows - 1;
}

static void newline(void)
{
    g_x = 0;
    if ((g_y + 1) * cell_h() >= g_height) fb_scroll();
    else ++g_y;
}

static void draw_cell(uint32_t cp, uint32_t ox, uint32_t oy);

void fb_putc_utf8(uint32_t cp)
{
    if (!fb) return;
    if (cp == '\r') { g_x = 0; return; }
    if (cp == '\n') { newline(); return; }
    unsigned font_w;
    ai_font_lookup(cp, &font_w);
    uint32_t cell_w = font_w * g_scale;
    if (g_x + cell_w > g_width) newline();
    uint32_t ox = g_x, oy = g_y * cell_h();
    draw_cell(cp, ox, oy);
    g_x += cell_w;
}

/* 统一重画整个字符单元（背景 + 前景） */
static void draw_cell(uint32_t cp, uint32_t ox, uint32_t oy)
{
    unsigned font_w;
    const uint8_t *bits = ai_font_lookup(cp, &font_w);
    uint32_t cell_w = font_w * g_scale;
    unsigned bpr = font_w / 8;
    for (uint32_t sy = 0; sy < cell_h(); ++sy) {
        uint32_t py = oy + sy;
        if (py >= g_height) break;
        for (uint32_t sx = 0; sx < cell_w; ++sx) {
            uint32_t px = ox + sx;
            if (px >= g_width) break;
            uint8_t v = bits[(sy / g_scale) * bpr + (sx / g_scale) / 8];
            int on = v & (0x80u >> ((sx / g_scale) & 7));
            fb[py * g_pitch + px] = on ? g_fg : g_bg;
        }
    }
}

/* UTF-8 解码：1~4 字节；非法序列回退 U+FFFD（字库中显示为 '?'） */
void fb_puts(const char *s)
{
    if (!fb) return;
    while (*s) {
        uint32_t cp;
        uint8_t c = (uint8_t)*s++;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xe0) == 0xc0) {
            if ((uint8_t)*s < 0x80 || ((uint8_t)*s & 0xc0) != 0x80) { cp = 0xfffd; }
            else {
                cp = ((uint32_t)(c & 0x1f) << 6) | ((uint8_t)*s++ & 0x3f);
                if (cp < 0x80) cp = 0xfffd;
            }
        } else if ((c & 0xf0) == 0xe0) {
            uint8_t c1 = (uint8_t)(s[0] ? s[0] : 0);
            uint8_t c2 = (uint8_t)(s[0] && s[1] ? s[1] : 0);
            if ((c1 & 0xc0) != 0x80 || (c2 & 0xc0) != 0x80) { cp = 0xfffd; }
            else {
                s += 2;
                cp = ((uint32_t)(c & 0x0f) << 12) |
                     ((uint32_t)(c1 & 0x3f) << 6) | (c2 & 0x3f);
                if (cp < 0x800) cp = 0xfffd;
            }
        } else if ((c & 0xf8) == 0xf0) {
            uint8_t c1 = (uint8_t)(s[0] ? s[0] : 0);
            uint8_t c2 = (uint8_t)(s[0] && s[1] ? s[1] : 0);
            uint8_t c3 = (uint8_t)(s[0] && s[1] && s[2] ? s[2] : 0);
            if ((c1 & 0xc0) != 0x80 || (c2 & 0xc0) != 0x80 ||
                (c3 & 0xc0) != 0x80) { cp = 0xfffd; }
            else {
                s += 3;
                cp = ((uint32_t)(c & 7) << 18) | ((uint32_t)(c1 & 0x3f) << 12) |
                     ((uint32_t)(c2 & 0x3f) << 6) | (c3 & 0x3f);
                if (cp < 0x10000 || cp > 0x10ffff) cp = 0xfffd;
            }
        } else {
            cp = 0xfffd;
        }
        if (cp == '\r') { g_x = 0; continue; }
        if (cp == '\n') { newline(); continue; }

        unsigned font_w;
        ai_font_lookup(cp, &font_w);
        uint32_t cell_w = font_w * g_scale;
        if (g_x + cell_w > g_width) newline();
        uint32_t ox = g_x, oy = g_y * cell_h();
        draw_cell(cp, ox, oy);
        g_x += cell_w;
    }
}
