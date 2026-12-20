#!/usr/bin/env python3
"""CI 诊断：从串口日志抽出 #PF 的 rip，解析成用户态 ELF 的最近符号，
并反汇编故障点附近指令。CI 的 artifact 会保留相对路径，故 elf 用 find 定位。"""
import glob
import os
import re
import subprocess
import sys

log = sys.argv[1] if len(sys.argv) > 1 else 'build/serial.log'
cands = glob.glob('build/**/gguf_infer.elf', recursive=True)
elf = sys.argv[2] if len(sys.argv) > 2 else ''
if not os.path.exists(elf):
    elf = cands[0] if cands else elf
data = open(log, 'rb').read().decode('utf-8', 'replace')
m = re.findall(r'rip=0x([0-9a-fA-F]+)', data)
if not elf or not os.path.exists(elf):
    print('elf not found: %r' % elf)
    sys.exit(0)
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
lines = []
if syms:
    v, name = syms[-1]
    lines.append('rip=0x%x -> %s+0x%x' % (a, name, a - v))
else:
    lines.append('rip=0x%x -> no symbol' % a)
near = [s for s in syms if a - s[0] < 0x800]
if near:
    lines.append('NEAR ' + ' '.join('%s@0x%x' % (s[1], s[0]) for s in near[-6:]))
lo, hi = max(0, a - 24), a + 24
out = subprocess.check_output(['objdump', '-d', '--start-address=%d' % lo,
                               '--stop-address=%d' % hi, elf], text=True)
lines.append('DISASM ' + ' ~ '.join(l.strip() for l in out.splitlines()
                                if re.match(r'\s*[0-9a-f]+:', l)).replace('\n', ' '))

print(' | '.join(lines))
