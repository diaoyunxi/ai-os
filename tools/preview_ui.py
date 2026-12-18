#!/usr/bin/env python3
"""从 fb_puts() 字面量渲染 AI OS 图形控制台预览，并检查点阵字库缺字。

用法：python3 tools/preview_ui.py [--out assets/fb_preview.png]
"""
import argparse
import glob
import os
import re
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W, H = 1024, 600
BG = (16, 24, 48)


def load_font():
    src = open(os.path.join(ROOT, 'kernel/font_data.c'), encoding='utf-8').read()
    part = src[src.index('ai_font_ascii[95][16]'):src.index('ai_font_cjk[]')]
    blocks = re.findall(r'\{ /\* 0x[0-9a-f]{2} .*?\*/(.*?)\},', part, re.S)
    ascii_bits = [[int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', b)][:16]
                  for b in blocks]
    cjk = {int(cp, 16): [int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', d)]
           for cp, d in re.findall(r'\{0x([0-9a-f]{6}), \{([^}]*)\}\}',
                                   src[src.index('ai_font_cjk[]'):])}
    assert len(ascii_bits) == 95 and all(len(b) == 16 for b in ascii_bits)
    assert all(len(v) == 32 for v in cjk.values())
    return ascii_bits, cjk


def collect_lines():
    lines = []
    for p in sorted(glob.glob(os.path.join(ROOT, 'kernel', '**', '*.c'),
                              recursive=True)):
        text = open(p, encoding='utf-8').read()
        for pattern in (r'fb_puts\("([^"]*)"\)', r'cli_print\("([^"]*)"\)'):
            for s in re.findall(pattern, text):
                for line in s.replace('\\n', '\n').split('\n'):
                    lines.append(line)
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(ROOT, 'assets/fb_preview.png'))
    args = ap.parse_args()
    A, C = load_font()
    lines = collect_lines()
    img = Image.new('RGB', (W, H), BG)
    px = img.load()
    missing = set()
    y = 0
    for line in lines:
        x = 0
        fg = (240, 240, 240)
        if 'AI OS v0.1' in line or '网络协议栈 :' in line:
            fg = (160, 232, 255)
        elif line.startswith('---') or ' : ' not in line:
            fg = (128, 255, 128) if line and not line.startswith('-') else (80, 80, 112)
        for ch in line:
            cp = ord(ch)
            if 0x20 <= cp <= 0x7e:
                bits, cw = A[cp - 0x20], 8
            elif cp in C:
                bits, cw = C[cp], 16
            else:
                missing.add(ch)
                bits, cw = A[ord('?') - 0x20], 8
                fg = (255, 0, 0)
            for row in range(16):
                for b in range(cw // 8):
                    v = bits[row * (cw // 8) + b]
                    for bit in range(8):
                        xx = x + b * 8 + bit
                        if xx < W and y + row < H:
                            px[xx, y + row] = fg if v & (0x80 >> bit) else BG
            x += cw
        y += 16
        if y >= H:
            break
    img.save(args.out)
    print('%s: %d ASCII + %d CJK glyphs, %d preview lines, missing=%s' %
          (args.out, len(A), len(C), len(lines),
           ''.join(sorted(missing)) or 'NONE'))
    assert not missing, 'font is missing glyphs: ' + ''.join(sorted(missing))


if __name__ == '__main__':
    main()
