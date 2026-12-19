/* AI OS 中断入口：16 个 IRQ + 异常，统一保存寄存器后交给 irq_dispatch。
 * irq_dispatch 返回新进程保存好的中断帧 rsp（0 表示不切换），汇编据此换栈后
 * iretq 到另一个地址空间，实现抢占式进程切换。 */
    .code64
    .section .text

    .globl irq_stub_table
    .type irq_stub_table, @object

/* x86-64 有 10 个异常会由 CPU 自动压入错误码：
   8(#DF) 10(#TS) 11(#NP) 12(#SS) 13(#GP) 14(#PF) 17(#AC) 21(#CP) 29(#VC) 30(#SX)。
   其余向量压一个占位 0，使 irq_common 看到完全一致的帧布局：
       vector, errcode, rip, cs, rflags, rsp, ss
   否则 #PF 的错误码会被当成 cs，proc_on_exception 的 (f->cs & 3)
   判不出 ring3，异常被误当作内核态异常直接停机（实机引导实测）。 */
.macro STUB_NOERR n
    .align 8
stub_\n:
    pushq $0
    pushq $\n
    jmp irq_common
.endm

.macro STUB_ERR n
    .align 8
stub_\n:
    pushq $\n
    jmp irq_common
.endm

    .irp n, 0,1,2,3,4,5,6,7,9,15,16,18,19,20,22,23,24,25,26,27,28,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    STUB_NOERR \n
    .endr
    .irp n, 8,10,11,12,13,14,17,21,29,30
    STUB_ERR \n
    .endr

irq_common:
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %r11
    pushq %r10
    pushq %r9
    pushq %r8
    pushq %rbp
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %rcx
    pushq %rbx
    pushq %rax
    movq 120(%rsp), %rdi        /* 向量号（15 个 push 之后） */
    movq %rsp, %rsi             /* 当前中断帧 rsp（指向 rax 槽） */
    subq $8, %rsp               /* 保证 call 进入 C 时 rsp % 16 == 8 */
    cld
    call irq_dispatch
    addq $8, %rsp
    testq %rax, %rax            /* 非 0 = 调度器选出了新进程 */
    jz 1f
    movq %rax, %rsp
1:
    popq %rax
    popq %rbx
    popq %rcx
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rbp
    popq %r8
    popq %r9
    popq %r10
    popq %r11
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    addq $16, %rsp              /* 弹掉向量号 + 错误码（占位或 CPU 压入） */
    iretq

    .section .rodata
    .align 8
irq_stub_table:
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    .quad stub_\n
    .endr
