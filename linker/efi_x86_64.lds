/* UEFI 应用先链接为 ELF64 共享对象，再由 objcopy 转成 PE32+ EFI Application。
   节布局参照 PE/COFF：所有节 4 KiB 对齐，保留动态/重定位信息供 objcopy 生成 .reloc。 */
OUTPUT_FORMAT("elf64-x86-64", "elf64-x86-64", "elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)
ENTRY(efi_main)

SECTIONS
{
    . = 0;
    ImageBase = .;

    .hash : { *(.hash) }
    /* 固定 .text 起点：部分 ld 版本会从 0 开始排 .text，objcopy 照抄后
       PE 首节 VMA=0 < SizeOfHeaders，EDK2 直接判 EFI_UNSUPPORTED。
       后续用 ALIGN(0x2000) 拉开间距，避免 .text 超过一页时与下一节重叠。 */
    . = 0x1000;
    .text : { *(.text .text.* .gnu.linkonce.t.*) }
    . = ALIGN(0x2000);
    .sdata : { *(.sdata .sdata.*) }
    . = ALIGN(0x1000);
    .data : {
        *(.data .data.* .gnu.linkonce.d.*)
        *(.rodata .rodata.*)
        *(.got .got.* .got.plt)
        *(COMMON)
        *(.bss .bss.*)
    }
    . = ALIGN(0x1000);
    .rela.dyn : { *(.rela.dyn) }
    .rela.plt : { *(.rela.plt) }
    .rela.got : { *(.rela.got) }
    .rela.data : { *(.rela.data .rela.data.*) }
    .rel.dyn : { *(.rel.dyn) }
    .rel.plt : { *(.rel.plt) }
    .rel.data : { *(.rel.data .rel.data.*) }
    . = ALIGN(0x1000);
    .dynamic : { *(.dynamic) }
    . = ALIGN(0x1000);
    .dynsym : { *(.dynsym) }
    . = ALIGN(0x1000);
    .dynstr : { *(.dynstr) }
    . = ALIGN(0x1000);
    .reloc : { *(.reloc) }

    /DISCARD/ : { *(.eh_frame) *(.note .note.*) *(.comment) *(.interp) }
}
