/* 点阵字库查找：ASCII 直接索引，CJK 稀疏表二分查找 */
#include <ai/font.h>

const uint8_t *ai_font_lookup(uint32_t cp, unsigned *cell_w)
{
    if (cp >= 0x20 && cp <= 0x7e) {
        *cell_w = AI_FONT_W_LATIN;
        return ai_font_ascii[cp - 0x20];
    }
    unsigned lo = 0, hi = ai_font_cjk_count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        uint32_t v = ai_font_cjk[mid].codepoint;
        if (v == cp) {
            *cell_w = AI_FONT_W_CJK;
            return ai_font_cjk[mid].bits;
        }
        if (v < cp) lo = mid + 1;
        else        hi = mid;
    }
    *cell_w = AI_FONT_W_LATIN;
    return ai_font_ascii['?' - 0x20];
}
