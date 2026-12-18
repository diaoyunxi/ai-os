/* AI OS 用户态启动文件：由 x86_64-ai-elf-gcc 交叉编译，
   链接到 linker/user.ld 指定的 0x400000 基址。 */
    .code64
    .text
    .globl _start
    .type _start, @function
_start:
    xorl    %ebp, %ebp
    cld
    /* AI OS 加载器当前不传 argc/argv；预留 SysV 参数位 */
    xorl    %edi, %edi
    xorl    %esi, %esi
    xorl    %edx, %edx
    call    main
    movl    %eax, %edi
    call    exit
1:
    hlt
    jmp     1b
    .size _start, .-_start
