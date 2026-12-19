/* AI 内核入口：rdi = struct ai_boot_info*（SysV ABI）
 * 栈由 UEFI 引导程序提供；页表沿用 UEFI 的恒等映射，GDT/IDT 由 kmain 接管。 */
    .code64
    .section .text
    .globl _start
    .type _start, @function
_start:
    cli
    cld
    /* 最早探针：直接写 QEMU isa-debugcon，不依赖 console_init/固件协议。
       'Z' 出现即证明 UEFI 引导程序已成功跳入内核入口。 */
    movb    $0x5a, %al              /* 'Z' */
    movw    $0x402, %dx
    outb    %al, %dx
    movb    $0x0d, %al
    outb    %al, %dx
    movb    $0x0a, %al
    outb    %al, %dx
    subq    $8, %rsp                /* 修正栈对齐后再 call C 函数 */
    call    kmain
1:
    hlt
    jmp     1b
    .size _start, .-_start
