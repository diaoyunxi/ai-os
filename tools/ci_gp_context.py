#!/usr/bin/env python3
"""输出 QEMU int/in_asm 日志中最后一次 #GP 前后的上下文与翻译块。"""
import re
import sys


def main(path):
    L = open(path, errors='replace').read().splitlines()
    idx = [i for i, l in enumerate(L) if re.match(r'\s*\d+: v=0d', l)]
    if not idx:
        print('::notice::GP-context: no #GP')
        return 0
    i = idx[-1]
    ctx = [x.strip() for x in L[max(0, i - 34):i + 4]]
    print('::notice::GP-context: ' + '|'.join(ctx)[:4000])
    blocks = [x.strip() for x in L[:i]
              if re.match(r'^0x[0-9a-f]+:', x) or x.startswith('OBJD-T:')]
    print('::notice::GP-asm: ' + '|'.join(blocks[-44:])[:4000])
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/qemu_int.log'))
