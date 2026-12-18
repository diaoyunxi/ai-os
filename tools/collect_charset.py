#!/usr/bin/env python3
"""扫描源码里的中文字面量，合并进 assets/font_charset.txt。

保证内核新增中文输出时点阵字库不会缺字（显示为 '?'）。
用法：python3 tools/collect_charset.py && python3 tools/mkfont.py ...
"""
import glob
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHARSET = os.path.join(ROOT, 'assets', 'font_charset.txt')
SOURCES = (glob.glob(os.path.join(ROOT, 'kernel', '**', '*.c'), recursive=True) +
           glob.glob(os.path.join(ROOT, 'kernel', '**', '*.h'), recursive=True) +
           glob.glob(os.path.join(ROOT, 'user', '*.py')))


def is_glyph(c):
    cp = ord(c)
    return (0x3400 <= cp <= 0x9fff or      # CJK 统一表意扩展 A / 基本区
            0x3000 <= cp <= 0x303f or      # 中文标点
            0xff00 <= cp <= 0xffef)        # 全角字符


def main():
    with open(CHARSET, encoding='utf-8') as f:
        old = set(f.read())
    found = set()
    for path in SOURCES:
        with open(path, encoding='utf-8') as f:
            for c in f.read():
                if is_glyph(c) and c not in '\r\n\t':
                    found.add(c)
    new = sorted(found - old)
    if new:
        with open(CHARSET, 'a', encoding='utf-8') as f:
            f.write('\n' + ''.join(new) + '\n')
    print('charset: %d glyphs total, %d newly added%s' %
          (len(old | found), len(new), (': ' + ''.join(new)) if new else ''))


if __name__ == '__main__':
    main()
