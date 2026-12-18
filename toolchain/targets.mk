# ==========================================================================
# AI OS —— 交叉编译配置中心
#
# host   : x86_64-linux-gnu (gcc + GNU binutils)
# target : x86_64-ai-none-elf   内核   SysV AMD64 ABI / ELF64 ET_EXEC
#          x86_64-ai-none-msabi 引导   MS x64 ABI / PE32+ EFI Application
#
# 两个目标都是 freestanding：无 libc、无 crt、无 hosted 启动文件。
# 编译器的作用仅是「生成目标机器的机器码」，链接格式由 ld / objcopy 决定，
# 因此不需要安装一套真正的 cross-gcc；需要独立交叉工具链时用
# `toolchain/x86_64-ai-elf.cmake` 指向 x86_64-ai-elf-gcc 亦可。
# ==========================================================================

AI_KERNEL_TRIPLE := x86_64-ai-none-elf
AI_EFI_TRIPLE    := x86_64-ai-none-msabi
AI_ARCH          := x86_64
AI_KERNEL_BASE   := 0x100000

CC       ?= gcc
LD       ?= ld
OBJCOPY  ?= objcopy
OBJDUMP  ?= objdump
READELF  ?= readelf
PYTHON   ?= python3

WARNINGS := -Wall -Wextra -Wshadow -Wno-unused-parameter

# 内核：低 2GiB 线性地址、无 red zone、无 SIMD（未初始化 XSAVE/FPU）
KERNEL_CFLAGS := -O2 -std=gnu11 -m64 \
	-ffreestanding -fno-builtin -fno-stack-protector -fno-stack-check \
	-fno-pic -fno-pie -mcmodel=kernel -mno-red-zone \
	-mno-sse -mno-sse2 -mno-sse3 -mno-mmx -mno-80387 \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fno-tree-loop-distribute-patterns -fno-omit-frame-pointer \
	$(WARNINGS)

# UEFI 应用：-fpic 生成位置无关 ELF，objcopy 再转成带 .reloc 的 PE32+
# -fshort-wchar 保证 CHAR16 字符串字面量是 16 位
EFI_CFLAGS := -O2 -std=gnu11 -m64 \
	-ffreestanding -fno-builtin -fno-stack-protector -fno-stack-check \
	-fshort-wchar -fpic -mno-red-zone \
	-mno-sse -mno-sse2 -mno-mmx -mno-80387 \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fno-tree-loop-distribute-patterns $(WARNINGS)

# -znocombreloc：保留离散重定位节，objcopy 才能生成 PE 基址重定位表
EFI_LDFLAGS := -shared -Bsymbolic -nostdlib -znocombreloc \
	-T linker/efi_x86_64.lds
KERNEL_LDFLAGS := -m elf_x86_64 -nostdlib -static \
	-z max-page-size=0x1000 -T linker/kernel.ld

EFI_OBJCOPY_SECTIONS := -j .text -j .sdata -j .data -j .dynamic \
	-j .dynsym -j .dynstr
