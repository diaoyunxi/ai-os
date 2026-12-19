#!/usr/bin/env python3
"""从 QEMU -d int,in_asm 日志里提取最后一次 #PF 的寄存器上下文与
之前的翻译块（OBJD-T），用于在无本地 QEMU 的环境里定位 ring3 崩溃点。
输出为 GitHub Actions 的 ::notice:: 注解。
"""
import re
import sys


def main(path):
    lines = open(path, errors='replace').read().splitlines()
    idx = [i for i, l in enumerate(lines) if re.match(r'\s*\d+: v=[0-9a-f]+', l)]
    if not idx:
        print('::notice::last-PF: none')
        return 0
    i = idx[-1]
    ctx = [l.strip() for l in lines[max(0, i - 22):i + 3]]
    print('::notice::last-PF-ctx: ' + '|'.join(ctx)[:3500])
    asm = [l.strip() for l in lines[:i]
           if re.match(r'^0x[0-9a-f]+:', l) or l.startswith('OBJD-T:')]
    print('::notice::last-PF-asm: ' + '|'.join(asm[-30:])[:3500])
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/qemu_int.log'))
