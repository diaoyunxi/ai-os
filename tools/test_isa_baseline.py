#!/usr/bin/env python3
"""校验编译产物只使用基线 x86-64 (qemu64 级别) 指令。

背景：CI 的 GCC 会在 -O2 下把变量移位优化成 BMI2 的 `shlx`（VEX 编码），
而 QEMU 默认 CPU 不支持 BMI2，引导程序执行到该指令即 #UD 卡死。
这类问题在源码层完全看不出来，必须在二进制产物上做回归检查。
"""
import re
import subprocess
import sys

# 超出基线 x86-64 的指令助记符（VEX/EVEX、BMI1/2、AVX、SSE 寄存器）
DENY = re.compile(
    r'\b(shlx|shrx|sarx|bextr|andn|blsi|blsmsk|blsr|bzhi|tzcnt|lzcnt|'
    r'popcnt|rorx|mulx|pdep|pext|adcx|adox|v[a-z0-9]+)\b', re.I)
DENY_SSE = re.compile(r'\b[a-z]*[ps][sd]*\s+[^#]*%[xy]mm[0-9]\b', re.I)
# P25：多版本函数族里只有 __attribute__((target("avx2"))) 标注的变体函数
# 允许出现 VEX/EVEX 指令。放行范围严格按 objdump 的函数符号标签界定，且
# 必须真的存在该符号（见下），否则 --allow-variants 会直接失败，避免静默放过。
VARIANT_SYM = re.compile(r'^ai_dot_avx2_impl(\.|$|<)')
FUNC_LABEL = re.compile(r'^\s*[0-9a-f]+\s+<([^>]+)>:')


def check(path, allow_sse=False, allow_variants=False):
    out = subprocess.run(['objdump', '-d', path], capture_output=True,
                         text=True, check=True).stdout
    bad = []
    cur_sym = ''
    for line in out.splitlines():
        lab = FUNC_LABEL.match(line)
        if lab:
            cur_sym = lab.group(1)
            continue
        if allow_variants and VARIANT_SYM.match(cur_sym):
            continue
        m = re.match(r'^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+\s*(.*)$', line)
        if not m:
            continue
        insn = m.group(1).split('#', 1)[0]
        insn = re.sub(r'<[^>]*>', '', insn)   # 去掉 <sym+0x..> 调用目标，避免误判
        if DENY.search(insn) or (not allow_sse and
                                 (DENY_SSE.search(insn) or
                                  re.search(r'%[xy]mm[0-9]', insn))):
            bad.append(line.strip())
    # 额外扫描裸字节：C4/C5 开头的 VEX 前缀（基线代码不应出现）
    cur_sym = ''
    for line in out.splitlines():
        lab = FUNC_LABEL.match(line)
        if lab:
            cur_sym = lab.group(1)
            continue
        if allow_variants and VARIANT_SYM.match(cur_sym):
            continue
        m = re.match(r'^\s*[0-9a-f]+:\s+((?:[0-9a-f]{2}\s+)+)(.*)$', line)
        if not m:
            continue
        # (bad) 是 objdump 把链入代码段的 .rodata 数据字节误当指令反汇编，
        # 例如 c5 45 12 00；它不是真实 VEX 指令，跳过避免误判。
        # 真实 VEX 指令 objdump 会解出 v* 助记符，已由上面 DENY 捕获。
        if not m.group(2).strip() or '(bad)' in m.group(2):
            continue
        bs = bytes.fromhex(m.group(1).strip())
        # 只检查指令首字节：C4/C5 作为 LDS/BOUND 在 64 位模式非法，
        # 出现在首字节即 VEX 前缀；中间字节可能是立即数（如 add $0x20,%rsp
        # 编码 48 83 c4 20），不能算。
        if bs and bs[0] in (0xc4, 0xc5):
            bad.append('VEX prefix C4/C5: ' + line.strip())
    return bad


def main(paths):
    allow_sse = '--allow-sse' in paths
    allow_variants = '--allow-variants' in paths
    paths = [p for p in paths if p not in ('--allow-sse', '--allow-variants')]
    total = 0
    variant_files = 0
    for p in paths:
        bad = check(p, allow_sse, allow_variants)
        if allow_variants:
            out = subprocess.run(['objdump', '-d', p], capture_output=True,
                                 text=True, check=True).stdout
            if any(VARIANT_SYM.match(m.group(1)) for m in
                   (FUNC_LABEL.match(l) for l in out.splitlines()) if m):
                variant_files += 1
        if bad:
            print('::error::ISA baseline offenders in %s: %s' %
                  (p, ' | '.join(bad[:12])))
        assert not bad, ('%s 含非基线 x86-64 指令:\n  %s'
                         % (p, '\n  '.join(bad[:12])))
        n = len(subprocess.run(['objdump', '-d', p], capture_output=True,
                               text=True, check=True).stdout.splitlines())
        print('ISA baseline OK: %s (%d disasm lines)' % (p, n))
        total += 1
    print('ISA baseline: %d/%d artifacts use only baseline x86-64' % (total, total))
    if allow_variants:
        assert variant_files > 0, '--allow-variants: no SIMD variant symbol found in any artifact'
        print('ISA baseline: SIMD variant symbols found in %d artifact(s)' % variant_files)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:] or ['build/BOOTX64.EFI', 'build/AIKERNEL.ELF']))
