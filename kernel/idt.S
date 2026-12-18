/* AI OS 中断入口：16 个 IRQ + 异常，统一保存寄存器后交给 irq_dispatch */
    .code64
    .section .text

    .globl irq_stub_table
    .type irq_stub_table, @object

.macro STUB n
    .align 8
stub_\n:
    pushq $\n
    jmp irq_common
.endm

    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    STUB \n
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
    subq $8, %rsp               /* 保证 call 进入 C 时 rsp % 16 == 8 */
    cld
    call irq_dispatch
    addq $8, %rsp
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
    addq $8, %rsp               /* 弹掉向量号 */
    iretq

    .section .rodata
    .align 8
irq_stub_table:
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    .quad stub_\n
    .endr
