/* AI 内核：ELF64 ET_EXEC，物理/线性恒等映射，加载基址 1 MiB */
OUTPUT_FORMAT("elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

SECTIONS
{
    . = 0x100000;
    _kernel_phys_start = .;

    . = ALIGN(0x1000);
    .text : { *(.text .text.*) }
    . = ALIGN(0x1000);
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) }
    . = ALIGN(0x1000);
    .bss : { *(.bss .bss.*) *(COMMON) }

    . = ALIGN(0x1000);
    _kernel_phys_end = .;

    /DISCARD/ : { *(.eh_frame) *(.note .note.*) *(.comment) *(.interp) }
}
