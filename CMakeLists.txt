cmake_minimum_required(VERSION 3.16)
project(AI_Kernel C ASM)

# 可选入口：cmake -DCMAKE_TOOLCHAIN_FILE=toolchain/x86_64-ai-elf.cmake -B build-cmake
# 主构建与镜像打包请用 Makefile（UEFI 应用需要 ELF->PE32+ 的 objcopy 步骤）。
add_executable(AIKERNEL.ELF
    kernel/entry.S
    kernel/kmain.c
    kernel/console.c
    kernel/fb.c
    kernel/font.c
    kernel/font_data.c
    kernel/syscall.c
    kernel/idt.S
    kernel/irq.c
    kernel/pmm.c
    kernel/net/checksum.c
    kernel/net/pci.c
    kernel/net/rtl8139.c
    kernel/net/ethernet.c
    kernel/net/arp.c
    kernel/net/ipv4.c
    kernel/net/icmp.c
    kernel/net/udp.c
    kernel/net/tcp.c
    kernel/net/dns.c
    kernel/net/dhcp.c
    kernel/net/net_core.c
    kernel/kbd.c
    kernel/uart_rx.c
    kernel/pinyin.c
    kernel/settings.c
    kernel/cli.c
    kernel/net/crypto.c
    kernel/net/ieee80211.c
    kernel/net/wifi_sim.c
    kernel/net/wifi_core.c
    kernel/fs/blkdev.c
    kernel/fs/blkdev_hw.c
    kernel/fs/vfs.c
    kernel/fs/fat.c
    kernel/fs/ext.c
    kernel/fs/ntfs.c
    kernel/persist.c
    kernel/shell.c
    kernel/vm.c
    kernel/proc.c
    kernel/proc_hw.c
    kernel/usercall.c
    user/aish_core.c)
target_include_directories(AIKERNEL.ELF PRIVATE include)
set_target_properties(AIKERNEL.ELF PROPERTIES SUFFIX "" LINKER_LANGUAGE C)
