#!/usr/bin/env python3
"""校验 IDT stub 的中断帧布局与 trap_frame 结构一致。

x86-64 有 10 个异常由 CPU 自动压入错误码。若 stub 不区分这类向量，
#PF 的错误码会被 struct trap_frame 当作 cs，proc_on_exception 的
(f->cs & 3) 判断失效，用户态异常被误判为内核态异常而整机停机。
"""
import re
import subprocess
import sys

# x86-64 中由 CPU 自动压入错误码的向量
ERRCODE_VECTORS = {8, 10, 11, 12, 13, 14, 17, 21, 29, 30}


def stub_pushes(kernel):
    out = subprocess.run(['objdump', '-d', kernel], capture_output=True,
                         text=True, check=True).stdout
    blocks = re.split(r'^\s*[0-9a-f]+ <(stub_\d+)>:\s*$', out, flags=re.M)
    stubs = {}
    for i in range(1, len(blocks), 2):
        name, body = blocks[i], blocks[i + 1]
        # 最后一个 stub 后面没有下一个 <stub_N> 分隔，取到 jmp irq_common 为止
        lines = []
        for line in body.splitlines():
            lines.append(line)
            if 'jmp' in line:
                break
        body = '\n'.join(lines)
        pushes = [int(x, 16) for x in
                  re.findall(r'push\s+\$0x([0-9a-f]+)', body)]
        stubs[int(name.split('_')[1])] = pushes
    return stubs, out


def main(kernel):
    stubs, disasm = stub_pushes(kernel)
    for n in range(48):
        assert n in stubs, 'stub_%d 缺失' % n
        got = stubs[n]
        if n in ERRCODE_VECTORS:
            assert got == [n], (
                'stub_%d 由 CPU 压错误码，不应再压占位 0，got %s' % (n, got))
        else:
            assert got == [0, n], (
                'stub_%d 应先压占位 0 再压向量号，got %s' % (n, got))

    m = re.search(r'<irq_common>:', disasm)
    assert m, 'irq_common 未找到'
    head = disasm[m.end():]
    pre, _, tail = head.partition('call')
    regs = len(re.findall(r'push\s+%r', pre))
    assert regs == 15, 'irq_common 应保存 15 个通用寄存器，got %d' % regs
    assert re.search(r'mov\s+0x78\(%rsp\),%rdi', pre), \
        '向量号必须取 120(%rsp)，即 15 个寄存器之后'
    assert re.search(r'add\s+\$0x10,%rsp', tail[:2000]), \
        'iretq 前须弹出 vector+errcode 共 16 字节'
    print('IDT frame layout: 48 stubs OK (10 with CPU errcode), '
          '15 regs saved, 16-byte pop before iretq')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/AIKERNEL.ELF'))
