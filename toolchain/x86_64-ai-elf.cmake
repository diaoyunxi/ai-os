# AI OS 内核交叉工具链：cmake -DCMAKE_TOOLCHAIN_FILE=toolchain/x86_64-ai-elf.cmake
# 若已用 build-cross.sh 造出真正的交叉编译器，把 AI_CROSS_PREFIX 设为
# x86_64-ai-elf- 即可切换到独立交叉工具链。
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(AI_TARGET_TRIPLE x86_64-ai-none-elf)
set(AI_KERNEL_BASE 0x100000)

if(NOT DEFINED AI_CROSS_PREFIX)
  set(AI_CROSS_PREFIX "")
endif()
set(CMAKE_C_COMPILER   "${AI_CROSS_PREFIX}gcc")
set(CMAKE_ASM_COMPILER "${AI_CROSS_PREFIX}gcc")
set(CMAKE_C_COMPILER_WORKS 1 CACHE INTERNAL "")
set(CMAKE_ASM_COMPILER_WORKS 1 CACHE INTERNAL "")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(AI_KERNEL_CFLAGS
    "-O2 -std=gnu11 -m64 -ffreestanding -fno-builtin -fno-stack-protector"
    " -fno-pic -fno-pie -mcmodel=kernel -mno-red-zone"
    " -mno-sse -mno-sse2 -mno-mmx -mno-80387"
    " -fno-asynchronous-unwind-tables -fno-unwind-tables"
    " -fno-tree-loop-distribute-patterns")
string(REPLACE ";" "" AI_KERNEL_CFLAGS "${AI_KERNEL_CFLAGS}")
set(CMAKE_C_FLAGS_INIT   "${AI_KERNEL_CFLAGS}" CACHE STRING "" FORCE)
set(CMAKE_ASM_FLAGS_INIT "${AI_KERNEL_CFLAGS}" CACHE STRING "" FORCE)

# 不经过编译器驱动，直接交给 ld 生成 ET_EXEC，避免引入 host crt / libc
set(CMAKE_C_STANDARD_LIBRARIES "" CACHE STRING "" FORCE)
set(CMAKE_C_LINK_EXECUTABLE
    "ld -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -T ${CMAKE_CURRENT_LIST_DIR}/../linker/kernel.ld <OBJECTS> -o <TARGET>")
