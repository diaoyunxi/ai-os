/* AI OS 用户态启动文件：由 x86_64-ai-elf-gcc 交叉编译，
   链接到 linker/user.ld 指定的 0x400000 基址。
   P16：上游 gguf.cpp 的全局 std::map（GGUF_TYPE_SIZE / GGUF_TYPE_NAME）
   靠 .init_array 里的 _GLOBAL__sub_I_* 构造。freestanding 目标没有 glibc
   csu，必须在进 main 前自己逐个调用，否则这些 map 是全零，上游加载器
   会把 KV size 算成 0、按错位偏移解析出巨型字符串触发越界写。 */
    .code64
    .text
    .globl _start
    .type _start, @function
_start:
    xorl    %ebp, %ebp
    cld
    leaq    __init_array_start(%rip), %rbx
    leaq    __init_array_end(%rip), %r12
.Linit_loop:
    cmpq    %r12, %rbx
    jae     .Linit_done
    movq    (%rbx), %rax
    testq   %rax, %rax
    je      .Linit_next
    /* rbx/r12 为 callee-saved，构造函数据 SysV ABI 会替我们保住 */
    call    *%rax
.Linit_next:
    addq    $8, %rbx
    jmp     .Linit_loop
.Linit_done:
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
