#!/usr/bin/env python3
"""从串口日志抽出 #PF 的 rip，解析为用户态 ELF 里最近的符号（CI 诊断用）。"""
import re
import subprocess
import sys

log = sys.argv[1] if len(sys.argv) > 1 else 'build/serial.log'
elf = sys.argv[2] if len(sys.argv) > 2 else 'build/user/gguf_infer.elf'
data = open(log, 'rb').read().decode('utf-8', 'replace')
m = re.findall(r'rip=0x([0-9a-fA-F]+)', data)
if not m:
    print('no fault rip in log')
    sys.exit(0)
a = int(m[-1], 16)
syms = []
for line in subprocess.check_output(['nm', '-n', elf], text=True).splitlines():
    q = line.split()
    if len(q) >= 3:
        try:
            v = int(q[0], 16)
        except ValueError:
            continue
        if v <= a:
            syms.append((v, q[2]))
if syms:
    v, name = syms[-1]
    print('rip=0x%x -> %s+0x%x' % (a, name, a - v))
else:
    print('rip=0x%x -> no symbol' % a)
