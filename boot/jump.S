/* AI OS：UEFI(MS x64 ABI) -> 内核(SysV AMD64 ABI) 的最后一次跳转
 * SysV 参数: rdi = 内核入口, rsi = 内核栈顶(16B 对齐), rdx = boot_info*
 * 由 uefi.c 以 sysv_abi 属性声明并调用，编译器负责 MS->SysV 的参数寄存器转换。
 */
    .code64
    .text
    .globl ai_enter_kernel
    .type ai_enter_kernel, @function
ai_enter_kernel:
    movq    %rdi, %rax              /* 内核入口 */
    movq    %rdx, %rdi              /* boot_info* -> SysV 第 1 参数 */
    movq    %rsi, %rsp              /* 切换到内核栈 */
    xorl    %ebp, %ebp
    cld
    call    *%rax                   /* 入口处 rsp+8 为 16 的倍数，符合 SysV ABI */
1:
    hlt
    jmp     1b
    .size ai_enter_kernel, .-ai_enter_kernel
