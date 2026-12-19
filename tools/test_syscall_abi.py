#!/usr/bin/env python3
"""校验 ai_syscall_entry 遵守 syscall ABI：除 rax/rcx/r11 外寄存器全部保留。

内核入口为了把 r10 搬到 r8 凑 C 函数第 5 参数，必须先把 r8/r9/r10
压栈保存并在 sysretq 前按逆序恢复。否则用户态编译器跨 syscall 保存在
r8/r9/r10 的值会被改坏（实机引导中 fseek 的 FILE* 变成内核地址而 #PF）。
"""
import re
import sys


def main(kernel='build/AIKERNEL.ELF'):
    import subprocess
    out = subprocess.run(['objdump', '-d', kernel], capture_output=True,
                         text=True, check=True).stdout
    m = re.search(r'<ai_syscall_entry>:\n(.*?)(?=\n\s*[0-9a-f]+ <|\Z)', out, re.S)
    assert m, 'ai_syscall_entry 未找到'
    body = m.group(1)
    insns = [l.strip() for l in body.splitlines() if re.match(r'\s*[0-9a-f]+:', l)]

    # 去掉地址与机器码，只留助记符
    ops = []
    for l in insns:
        ops.append(re.sub(r'^\s*[0-9a-f]+:\s+(?:[0-9a-f]{2}\s+)+\s*', '', l).strip())

    pushes = [x for x in ops if x.startswith('push')]
    pops = [x for x in ops if x.startswith('pop')]
    assert 'push   %r8' in pushes and 'push   %r9' in pushes \
        and 'push   %r10' in pushes, '入口必须压栈保存 r8/r9/r10'
    assert 'pop    %r8' in pops and 'pop    %r9' in pops \
        and 'pop    %r10' in pops, '返回前必须恢复 r8/r9/r10'
    assert pushes.count('push   %rcx') == 1 and pops.count('pop    %rcx') == 1
    assert pushes.count('push   %r11') == 1 and pops.count('pop    %r11') == 1
    assert 'sysretq' in ops[-8:], 'sysretq 应在收尾处（后面仅剩对齐填充）'

    # 恢复顺序必须严格与压栈顺序相反
    first_pop = min(i for i, x in enumerate(ops) if x.startswith('pop'))
    tail = [x for x in ops[first_pop:] if x.startswith('pop')]
    expect = ['pop    %r8', 'pop    %r9', 'pop    %r10',
              'pop    %rcx', 'pop    %r11']
    assert tail == expect, 'pop 顺序错误，got %s' % tail

    # 调用号不能靠 pop 拿出（会破坏 16B 对齐与保存槽顺序）
    assert 'pop    %rdi' not in ops, 'num 应从栈上读取而非 pop'
    assert any('(%rsp),%rdi' in x for x in ops), 'num 应从 (%rsp) 读入 rdi'

    print('syscall ABI: r8/r9/r10 saved and restored; rcx/r11 kept; '
          'num read from stack')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else 'build/AIKERNEL.ELF'))
