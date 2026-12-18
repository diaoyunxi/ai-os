#!/usr/bin/env python3
"""AI OS 中英文点阵字库生成器。

把 TrueType/OpenType 字体栅格化为内核可直接使用的 1bpp 点阵：
  ASCII  0x20..0x7E : 8x16   (uint8[16]，每行 1 字节)
  CJK    UTF-8 字符集 : 16x16 (uint8[32]，每行 2 字节，大端顺序)

依赖 Pillow；字体来源可用 --latin / --cjk 指定。
生成结果 kernel/font_data.c 直接提交进仓库，内核无需任何字体文件/文件系统。

用法：
  python3 tools/mkfont.py \
      --latin /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf \
      --cjk   /usr/share/fonts/opentype/source-han-sans/SourceHanSansSC-Regular.otf \
      --charset assets/font_charset.txt --out kernel/font_data.c
"""
import argparse
import glob
import os

from PIL import Image, ImageDraw, ImageFont

# CI / 不同发行版上的常见中英文字体；传 --latin / --cjk 可显式覆盖
LATIN_CANDIDATES = [
    '/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf',
    '/usr/share/fonts/truetype/liberation2/LiberationMono-Regular.ttf',
    '/usr/share/fonts/**/*Mono-Regular.ttf',
    '/usr/share/fonts/**/*Mono*.ttf',
]
CJK_CANDIDATES = [
    '/usr/share/fonts/opentype/source-han-sans/SourceHanSansSC-Regular.otf',
    '/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc',
    '/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc',
    '/usr/share/fonts/truetype/wqy/wqy-microhei.ttc',
    '/usr/share/fonts/**/*CJK*Regular.ttc',
    '/usr/share/fonts/**/*CJK*.otf',
    '/usr/share/fonts/**/*wqy*.ttc',
]


def resolve_font(value, candidates):
    if value != 'auto':
        if not os.path.isfile(value):
            raise SystemExit('font not found: ' + value)
        return value
    for pattern in candidates:
        for p in sorted(glob.glob(pattern, recursive=True)):
            if os.path.isfile(p):
                return p
    raise SystemExit('no font found; pass --latin / --cjk explicitly')

CELL_W_LATIN = 8
CELL_W_CJK = 16
CELL_H = 16
THRESH = 100


def glyph_bits(font, ch, cell_w):
    """把单个字符栅格化为 cell_w x 16 的 1bpp 位图（逐行字节）。

    先按字形自身 bbox 精确绘制，再等比缩放到能放进单元的最大尺寸并居中，
    避免「先放大再缩小」造成的混叠；字符不会被拉伸变形。
    """
    x0, y0, x1, y1 = font.getbbox(ch)
    gw, gh = max(1, x1 - x0), max(1, y1 - y0)
    g = Image.new('L', (gw, gh), 0)
    ImageDraw.Draw(g).text((-x0, -y0), ch, font=font, fill=255)

    scale = min(cell_w / gw, CELL_H / gh)
    nw, nh = max(1, round(gw * scale)), max(1, round(gh * scale))
    g = g.resize((nw, nh), Image.LANCZOS)
    cell = Image.new('L', (cell_w, CELL_H), 0)
    cell.paste(g, ((cell_w - nw) // 2, (CELL_H - nh) // 2))
    px = cell.load()

    bytes_per_row = cell_w // 8
    out = []
    for y in range(CELL_H):
        row = []
        for b in range(bytes_per_row):
            v = 0
            for x in range(8):
                if px[b * 8 + x, y] >= THRESH:
                    v |= 0x80 >> x
            row.append(v)
        out.append(row)
    return out


def fmt_rows(rows, bytes_per_row, indent='    '):
    lines = []
    for r in rows:
        lines.append(indent + ', '.join('0x%02x' % v for v in r))
    return ',\n'.join(lines)


def main():
    ap = argparse.ArgumentParser(description='AI OS bitmap font generator')
    ap.add_argument('--latin', default='auto')
    ap.add_argument('--cjk', default='auto')
    ap.add_argument('--charset', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--latin-size', type=int, default=16)
    ap.add_argument('--cjk-size', type=int, default=16)
    ap.add_argument('--preview', default='', help='可选：输出点阵预览 PNG 用于人工检查')
    args = ap.parse_args()

    latin_path = resolve_font(args.latin, LATIN_CANDIDATES)
    cjk_path = resolve_font(args.cjk, CJK_CANDIDATES)
    print('fonts: latin=%s cjk=%s' % (latin_path, cjk_path))
    latin = ImageFont.truetype(latin_path, args.latin_size)
    cjk = ImageFont.truetype(cjk_path, args.cjk_size)

    with open(args.charset, encoding='utf-8') as f:
        text = f.read()
    cps = sorted({ord(c) for c in text if ord(c) > 0x7f and not c.isspace()})

    ascii_rows = {}
    for cp in range(0x20, 0x7f):
        ascii_rows[cp] = glyph_bits(latin, chr(cp), CELL_W_LATIN)
    cjk_rows = {cp: glyph_bits(cjk, chr(cp), CELL_W_CJK) for cp in cps}

    out = []
    out.append('/* 本文件由 tools/mkfont.py 生成，请勿手工编辑。 */')
    out.append('/* latin: %s | cjk: %s */' % (latin_path, cjk_path))
    out.append('#include <ai/font.h>\n')
    out.append('/* ASCII 0x20..0x7E，8x16，每行 1 字节，最高位为最左像素 */')
    out.append('const uint8_t ai_font_ascii[95][16] = {')
    for cp in range(0x20, 0x7f):
        out.append('    { /* 0x%02x %r */' % (cp, chr(cp)))
        out.append(fmt_rows(ascii_rows[cp], 1))
        out.append('    },')
    out.append('};\n')

    out.append('/* CJK 16x16，每行 2 字节（高字节在前）；按码点升序，内核二分查找 */')
    out.append('const struct ai_font_glyph ai_font_cjk[] = {')
    for cp in cps:
        rows = cjk_rows[cp]
        flat = ', '.join('0x%02x' % v for r in rows for v in r)
        out.append('    {0x%06x, {%s}}, /* U+%04X */' % (cp, flat, cp))
    out.append('};')
    out.append('const unsigned ai_font_cjk_count = %d;' % len(cps))
    with open(args.out, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    print('%s: 95 ASCII glyphs + %d CJK glyphs (%d bytes)' %
          (args.out, len(cps), len('\n'.join(out))))

    if args.preview:
        # 把生成结果重新画成图片，验证点阵确实可读
        img = Image.new('RGB', (8 * 16 + 16 * min(len(cps), 32), 16 * 2), (10, 20, 50))
        px = img.load()
        def draw(glyph_rows, x0, y0, cell_w, color):
            for y, row in enumerate(glyph_rows):
                for byte_i, v in enumerate(row):
                    for b in range(8):
                        if v & (0x80 >> b):
                            x = x0 + byte_i * 8 + b
                            if y0 + y < img.height and x < img.width:
                                px[x, y0 + y] = color
        for i, cp in enumerate(range(0x20, 0x30)):
            draw(ascii_rows[cp], i * 8, 0, 8, (240, 240, 240))
        for i, cp in enumerate(cps[:32]):
            draw(cjk_rows[cp], i * 16, 16, 16, (240, 240, 240))
        img.save(args.preview)
        print('preview:', args.preview)


if __name__ == '__main__':
    main()
