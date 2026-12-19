#!/usr/bin/env python3
"""校验 syscall 的「不返回」路径会显式复原 GS，避免内核栈指针被清零。

ai_syscall_entry 进入时 swapgs，正常返回由 sysretq 前的 swapgs 复原。
EXIT/YIELD 直接停机并等调度器 iretq 到另一个用户进程，收尾永不执行；
若这些路径不先 swapgs，下一个 syscall 会把 GS.base 换成用户值，
`movq %gs:8, %rsp` 读到 0，push 触发 #PF->#DF->Triple fault。
"""
import re
import sys


def main(root='.'):
    sc = open(root + '/kernel/syscall.c', encoding='utf-8').read()
    pc = open(root + '/kernel/proc_hw.c', encoding='utf-8').read()
    proc = open(root + '/kernel/proc.c', encoding='utf-8').read()

    assert not re.search(r'(?<!from_)\bproc_hw_idle_wait\s*\(\s*\)', sc), \
        'syscall.c 的不返回路径必须用 proc_hw_idle_wait_from_syscall'
    assert re.search(r'case\s+AI_SYS_EXIT\s*:.*?proc_hw_idle_wait_from_syscall',
                     sc, re.S), 'EXIT 分支必须走 GS 复原路径'
    assert 'proc_hw_idle_wait_from_syscall' in proc, \
        'proc_yield 属于 syscall 上下文，也要用 GS 复原路径'

    m = re.search(r'void\s+proc_hw_idle_wait_from_syscall\s*\(void\)\s*\{(.*?)\n\}',
                  pc, re.S)
    assert m, 'proc_hw.c 缺少 proc_hw_idle_wait_from_syscall 实现'
    assert 'swapgs' in m.group(1), '不返回路径必须 swapgs 复原 GS 状态'
    assert 'sti' in m.group(1), '不返回路径必须开中断等 IRQ0 调度'

    m2 = re.search(r'void\s+proc_hw_idle_wait\s*\(void\)\s*\{(.*?)\n\}', pc, re.S)
    assert m2 and 'swapgs' not in m2.group(1), \
        'proc_kill 等内核上下文的停机不应额外 swapgs'

    print('syscall GS balance: EXIT/YIELD paths restore GS before idle-wait')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else '.'))
