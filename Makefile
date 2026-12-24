# AI OS 构建入口：make / make inspect / make clean
# 交叉目标与 flags 全部集中在 toolchain/targets.mk
include toolchain/targets.mk

GIT ?= git -c safe.directory=$(CURDIR)

BUILD ?= build

KERNEL_OBJS := $(BUILD)/kernel/entry.o $(BUILD)/kernel/kmain.o \
               $(BUILD)/kernel/console.o $(BUILD)/kernel/fb.o \
               $(BUILD)/kernel/font.o $(BUILD)/kernel/font_data.o \
               $(BUILD)/kernel/syscall.o $(BUILD)/kernel/idt.o \
               $(BUILD)/kernel/irq.o $(BUILD)/kernel/pmm.o \
               $(BUILD)/kernel/kbd.o $(BUILD)/kernel/uart_rx.o \
               $(BUILD)/kernel/pinyin.o $(BUILD)/kernel/settings.o \
               $(BUILD)/kernel/cli.o \
               $(addprefix $(BUILD)/kernel/net/, \
                 checksum.o pci.o rtl8139.o ethernet.o arp.o ipv4.o \
                 icmp.o udp.o tcp.o dns.o dhcp.o net_core.o \
                 crypto.o ieee80211.o wifi_sim.o wifi_core.o) \
               $(addprefix $(BUILD)/kernel/fs/, \
                 blkdev.o blkdev_hw.o vfs.o fat.o ext.o ntfs.o) \
               $(BUILD)/kernel/persist.o $(BUILD)/kernel/shell.o \
               $(BUILD)/kernel/vm.o $(BUILD)/kernel/proc.o \
               $(BUILD)/kernel/proc_hw.o $(BUILD)/kernel/usercall.o \
               $(BUILD)/kernel/aish_core.o
EFI_OBJS    := $(BUILD)/boot/uefi.o $(BUILD)/boot/jump.o

LATIN_FONT  ?= auto
CJK_FONT    ?= auto

CROSS_BUILD   ?= build/cross
CROSS_PREFIX  := $(CROSS_BUILD)/prefix/bin/x86_64-ai-elf-
CROSS_SYSROOT := $(CROSS_BUILD)/sysroot
USER_CFLAGS   := -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie \
                 -static -nostartfiles -nodefaultlibs -T toolchain/linker/user.ld \
                 -Wl,--build-id=none -fno-stack-protector -mno-red-zone \
                 -I$(CROSS_SYSROOT)/usr/include -L$(CROSS_SYSROOT)/usr/lib
USER_CXXFLAGS := -std=c++17 -fno-exceptions -fno-rtti -nostdinc++ \
                 -I$(CROSS_SYSROOT)/usr/include/cxx

.PHONY: all clean test-libm test-ggml-scalar test-ggml-upstream inspect cmake-kernel font cross-user test-net test-wifi test-wifi-flow test-fs test-shell test-persist test-proc test-thread test-pagecache test-simd-variants test-llama-cli test-mini-random test-mini-regex test-upstream-sampler-syntax test-upstream-sampler test-usercall test-gguf test-ggml-vecdot test-heap test-quant-infer

all: $(BUILD)/ai-os.img

$(BUILD) $(BUILD)/kernel $(BUILD)/kernel/net $(BUILD)/kernel/fs $(BUILD)/boot:
	mkdir -p $@

$(BUILD)/kernel/net/%.o: kernel/net/%.c | $(BUILD)/kernel/net
	$(CC) $(KERNEL_CFLAGS) -Iinclude -Ikernel/net -c $< -o $@

$(BUILD)/kernel/fs/%.o: kernel/fs/%.c | $(BUILD)/kernel/fs
	$(CC) $(KERNEL_CFLAGS) -Iinclude -Ikernel/fs -c $< -o $@

# shell 核心与内核内嵌 shell 共用一份源码（也可由交叉编译器编成用户态 ELF）
$(BUILD)/kernel/aish_core.o: user/aish_core.c | $(BUILD)/kernel
	$(CC) $(KERNEL_CFLAGS) -Iinclude -Iuser -c $< -o $@

$(BUILD)/kernel/%.o: kernel/%.c | $(BUILD)/kernel
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD)/kernel/%.o: kernel/%.S | $(BUILD)/kernel
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD)/boot/%.o: boot/%.c | $(BUILD)/boot
	$(CC) $(EFI_CFLAGS) -Iinclude -c $< -o $@

$(BUILD)/boot/jump.o: boot/jump.S | $(BUILD)/boot
	$(CC) $(EFI_CFLAGS) -Iinclude -c $< -o $@

# 内核：ELF64 ET_EXEC，交给 UEFI 引导程序按 PT_LOAD 装载
$(BUILD)/AIKERNEL.ELF: $(KERNEL_OBJS) linker/kernel.ld
	$(LD) $(KERNEL_LDFLAGS) $(KERNEL_OBJS) -o $@

# 引导：ELF64 shared -> objcopy 转 PE32+ EFI Application
$(BUILD)/bootx64.so: $(EFI_OBJS) linker/efi_x86_64.lds
	$(LD) $(EFI_LDFLAGS) $(EFI_OBJS) -o $@

$(BUILD)/BOOTX64.EFI: $(BUILD)/bootx64.so tools/pe_reloc.py
	$(OBJCOPY) $(EFI_OBJCOPY_SECTIONS) -O efi-app-x86_64 $< $@
	$(PYTHON) tools/pe_reloc.py $@ $(BUILD)/bootx64.so

# 可启动 FAT32 ESP 镜像（EFI/BOOT/BOOTX64.EFI 是 removable media 默认入口）
$(BUILD)/ai-os.img: $(BUILD)/BOOTX64.EFI $(BUILD)/AIKERNEL.ELF tools/mkimage.py
	$(PYTHON) tools/mkimage.py $@ \
		--file /EFI/BOOT/BOOTX64.EFI $(BUILD)/BOOTX64.EFI \
		--file /AIKERNEL.ELF $(BUILD)/AIKERNEL.ELF \
		--data /STARTUP.NSH '\EFI\BOOT\BOOTX64.EFI\r\n'

# 从系统 TTF/OTF 重建中英文点阵字库（CI 里作为独立步骤执行）
font:
	$(PYTHON) tools/mkfont.py --latin "$(LATIN_FONT)" --cjk "$(CJK_FONT)" \
		--charset assets/font_charset.txt --out kernel/font_data.c

inspect: all
	@echo "== BOOTX64.EFI (PE32+ EFI Application) =="
	$(OBJDUMP) -f $(BUILD)/BOOTX64.EFI
	$(OBJDUMP) -p $(BUILD)/BOOTX64.EFI | grep -E '^Subsystem|Base Relocation Directory'
	$(OBJDUMP) -p $(BUILD)/BOOTX64.EFI | grep -i 'DIR64' | head -4
	@echo "== AIKERNEL.ELF (ELF64 ET_EXEC) =="
	$(READELF) -h $(BUILD)/AIKERNEL.ELF | grep -E 'Type:|Machine:|Entry point'
	$(READELF) -l $(BUILD)/AIKERNEL.ELF | grep -E 'LOAD|Entry'
	@echo "== ai-os.img =="
	file $(BUILD)/ai-os.img
	ls -lh $(BUILD)/BOOTX64.EFI $(BUILD)/AIKERNEL.ELF $(BUILD)/ai-os.img

# 按 EDK2 PeCoff 规则离线模拟 UEFI 固件装载 BOOTX64.EFI
test-efi: $(BUILD)/BOOTX64.EFI
	$(PYTHON) tools/test_efi_guids.py include/ai/uefi.h
	$(PYTHON) tools/test_idt_frame.py $(BUILD)/AIKERNEL.ELF
	$(PYTHON) tools/test_syscall_abi.py $(BUILD)/AIKERNEL.ELF
	$(PYTHON) tools/test_isa_baseline.py $(BUILD)/BOOTX64.EFI $(BUILD)/AIKERNEL.ELF
	@if ls $(BUILD)/user/*.elf >/dev/null 2>&1; then \
		$(PYTHON) tools/test_isa_baseline.py --allow-sse --allow-variants $(BUILD)/user/*.elf; \
	fi
	$(PYTHON) tools/test_efi_loader.py $(BUILD)/BOOTX64.EFI

# host 侧协议栈单元测试
test-net:
	$(CC) -O2 -std=gnu11 -Wall -Wextra -Wno-unused-function \
		tools/test_net.c -o $(BUILD)/test_net
	$(BUILD)/test_net

# host 侧 WiFi 密码学单元测试（标准向量 + CCMP 往返）
test-wifi:
	$(CC) -O2 -std=gnu11 -Wall -Wextra -Wno-unused-function \
		tools/test_wifi.c -o $(BUILD)/test_wifi
	$(BUILD)/test_wifi

# host 侧 WiFi 状态机集成测试：编译真实内核协议代码跑完整握手
test-wifi-flow:
	$(CC) -O2 -std=gnu11 -Wall -Wextra -Wno-unused-function \
		-Wno-unused-parameter -I include -I kernel/net \
		tools/test_wifi_flow.c kernel/net/crypto.c kernel/net/ieee80211.c \
		kernel/net/wifi_sim.c kernel/net/wifi_core.c \
		-o $(BUILD)/test_wifi_flow
	$(BUILD)/test_wifi_flow

# 磁盘/分区/文件系统集成测试：标准工具生成镜像 -> 真实内核驱动读写 -> 外部交叉验证
test-fs:
	python3 tools/make_test_fs.py
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I include -I kernel -I kernel/fs \
		tools/test_fs.c kernel/fs/blkdev.c kernel/fs/vfs.c \
		kernel/fs/fat.c kernel/fs/ext.c kernel/fs/ntfs.c \
		-o $(BUILD)/test_fs
	$(BUILD)/test_fs $(BUILD)/fsimg
	python3 tools/check_test_fs.py

# shell 核心 host 语义测试（历史/变量/别名/管道/重定向/补全/glob）
# P16：fat_pread 连续簇快路径 + FAT 扇区缓存的宿主回归
test-fat-pread:
	$(PYTHON) tools/make_fat_pread_img.py
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I include -I kernel -I kernel/fs \
		tools/test_fat_pread.c kernel/fs/blkdev.c kernel/fs/vfs.c \
		kernel/fs/fat.c kernel/fs/ext.c kernel/fs/ntfs.c \
		-o $(BUILD)/test_fat_pread
	$(BUILD)/test_fat_pread $(BUILD)/fatpread.img $(BUILD)/fatpread.bin

test-shell:
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I user tools/test_shell.c user/aish_core.c -o $(BUILD)/test_shell
	$(BUILD)/test_shell

# 持久化集成测试：真实内核 persist.c + 回环镜像，覆盖固定盘/ISO/只读降级
test-persist:
	python3 tools/make_test_fs.py
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I include -I kernel -I kernel/fs \
		tools/test_persist.c kernel/persist.c kernel/fs/blkdev.c \
		kernel/fs/vfs.c kernel/fs/fat.c kernel/fs/ext.c kernel/fs/ntfs.c \
		kernel/settings.c -o $(BUILD)/test_persist
	$(BUILD)/test_persist $(BUILD)/fsimg

# PMM 低位物理页保留回归（真实 kernel/pmm.c）
test-pmm:
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I include -I kernel tools/test_pmm_low.c \
		kernel/pmm.c -o $(BUILD)/test_pmm_low
	$(BUILD)/test_pmm_low

# 无 1GiB 大页时 2MiB 展开的 vm_init 回归（真实 kernel/vm.c）
test-vm-fallback:
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I include -I kernel tools/test_vm_fallback.c \
		kernel/vm.c -o $(BUILD)/test_vm_fallback
	$(BUILD)/test_vm_fallback

# FAT 长文件名回归（真实内核 FS 驱动 + mkimage.py 生成的 LFN 目录项）
test-lfn:
	$(PYTHON) tools/mkimage.py $(BUILD)/lfn.img --size 64 --no-gpt \
		--data /TINY.GGUF "tiny-gguf-placeholder" \
		--data /LONG_NAME_TEST.TXT "hello from LFN test"
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-I include -I kernel -I kernel/fs \
		tools/test_lfn.c kernel/fs/blkdev.c kernel/fs/vfs.c \
		kernel/fs/fat.c kernel/fs/ext.c kernel/fs/ntfs.c \
		-o $(BUILD)/test_lfn
	$(BUILD)/test_lfn $(BUILD)/lfn.img

# ggml 上游量化层：AI OS libm 子集 + 宿主 libc 跑 10 种真实量化，比对参考
# （vendor 文件用 sysroot 头编译，使其数学调用落到我们的 libm.o 而非宿主 libm；
#   printf/malloc/qsort 等仍解析到宿主 libc，便于在构建机上直接跑数值比对）
UPSTREAM_INC := -I include -I user -I third_party/ggml/include \
	-I third_party/ggml/src -I third_party/ggml/src/ggml-cpu
test-ggml-upstream:
	$(PYTHON) tools/make_ggml_upstream_ref.py > $(BUILD)/upstream_ref.log
	$(CC) -O2 -std=gnu11 -I toolchain/sysroot/include \
		-c toolchain/sysroot/src/libm.c -o $(BUILD)/libm_up.o
	$(CC) -O2 -std=gnu11 -I toolchain/sysroot/include $(UPSTREAM_INC) \
		-c third_party/ggml/src/ggml-quants.c -o $(BUILD)/ggml_quants_up.o
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		-c user/ggml_upstream_glue.c -o $(BUILD)/ggml_glue_up.o
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		-c user/ggml_upstream_test.c -o $(BUILD)/ggml_uptest_up.o
	$(CC) -O2 -std=gnu11 tools/test_ggml_upstream_host.c \
		$(BUILD)/ggml_uptest_up.o $(BUILD)/ggml_quants_up.o \
		$(BUILD)/ggml_glue_up.o $(BUILD)/libm_up.o \
		-o $(BUILD)/test_ggml_upstream
	$(BUILD)/test_ggml_upstream
	$(GIT) diff --exit-code -- user/ggml_upstream_ref.h

# sysroot libc 堆：宿主压力回归（模拟 SBRK，验证多次 heap_grow 不破坏已用块）
test-heap:
	$(CC) -O2 -std=gnu11 -DAI_HOST_SYSCALL_STUB -I . -I toolchain/sysroot/include -I include \
		tools/test_heap.c -Wl,--allow-multiple-definition -o $(BUILD)/test_heap
	$(BUILD)/test_heap

# P6：上游 Q6_K x Q8_K 点积驱动的完整 GGUF 推理（宿主数值回归）
# 权重由上游 quantize_row_q6_K_ref 生成，期望 logits 由独立 Python double 参考给出
test-quant-infer:
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		tools/make_quant_blobs.c third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c toolchain/sysroot/src/libm.c \
		-o $(BUILD)/make_quant_blobs -lm
	$(BUILD)/make_quant_blobs $(BUILD)/q6_blobs.bin 16 256 12345
	$(PYTHON) tools/make_tiny_gguf_q6k.py
	$(CC) -O2 -std=gnu11 -DGGML_CPU_GENERIC $(UPSTREAM_INC) \
		tools/test_quant_infer_host.c user/quant_infer.c \
		third_party/ggml/src/ggml-cpu/quants.c \
		third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c user/ggml_vecdot_tables.c \
		toolchain/sysroot/src/libm.c -o $(BUILD)/test_quant_infer -lm
	$(BUILD)/test_quant_infer $(BUILD)/tiny_q6.gguf
	$(GIT) diff --exit-code -- user/quant_ref.h

# P7：多步自回归逐 token 解码（greedy 采样器 + EOS 停止），独立 Python 参考序列
test-step-infer:
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		tools/make_steps_blobs.c third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c toolchain/sysroot/src/libm.c \
		-o $(BUILD)/make_steps_blobs -lm
	$(PYTHON) tools/make_steps_gguf.py --emit-w
	$(BUILD)/make_steps_blobs $(BUILD)/steps_w.f32 $(BUILD)/steps_blobs.bin 16 256
	$(PYTHON) tools/make_steps_gguf.py --emit-gguf
	$(CC) -O2 -std=gnu11 -DGGML_CPU_GENERIC $(UPSTREAM_INC) \
		tools/test_step_infer_host.c user/step_infer.c \
		third_party/ggml/src/ggml-cpu/quants.c \
		third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c user/ggml_vecdot_tables.c \
		toolchain/sysroot/src/libm.c -o $(BUILD)/test_step_infer -lm
	$(BUILD)/test_step_infer $(BUILD)/tiny_q6_steps.gguf
	$(GIT) diff --exit-code -- user/step_ref.h

# 回归：sysroot double 数学函数在 -fno-builtin（交叉参数）下不得自递归
test-freestanding-math:
	$(CC) -O2 -std=gnu11 -fno-builtin -DAI_HOST_SYSCALL_STUB \
		-I toolchain/sysroot/include -I include \
		-c toolchain/sysroot/src/libc.c -o $(BUILD)/fs_libc.o
	$(CC) -O2 -std=gnu11 -fno-builtin -DAI_HOST_SYSCALL_STUB \
		-I toolchain/sysroot/include -I include \
		-c toolchain/sysroot/src/libm.c -o $(BUILD)/fs_libm.o
	$(CC) -O2 -std=gnu11 -fno-builtin -DAI_HOST_SYSCALL_STUB \
		-I toolchain/sysroot/include -I include \
		tools/test_freestanding_math.c $(BUILD)/fs_libc.o $(BUILD)/fs_libm.o \
		-Wl,--allow-multiple-definition -o $(BUILD)/test_freestanding_math
	$(BUILD)/test_freestanding_math

# P14：上游 ggml-base 本体（ggml.c/ggml-alloc.c/ggml-backend.cpp）交叉编译与真实 cgraph 测试
test-vsnprintf:
	$(CC) -O2 -std=gnu11 -DAI_HOST_SYSCALL_STUB -I . -I toolchain/sysroot/include -I include \
		tools/test_vsnprintf.c -Wl,--allow-multiple-definition -o $(BUILD)/test_vsnprintf
	$(BUILD)/test_vsnprintf

# P15：上游 ggml-cpu 后端本体真正执行一张计算图（7 节点 / 24 值）
# P16：上游 gguf.cpp 加载器（gguf_init_from_buffer / gguf_init_from_file）
test-gguf-upstream:
	$(PYTHON) tools/make_gguf_upstream_ref.py
	mkdir -p $(BUILD)/gguf_upstream_objs
	rm -f $(BUILD)/gguf_upstream_objs/*.o
	@for f in tools/test_gguf_upstream_host.c user/gguf_upstream_test.c \
		third_party/ggml/src/ggml.c third_party/ggml/src/ggml-alloc.c \
		third_party/ggml/src/ggml-quants.c \
		third_party/ggml/src/ggml-cpu/quants.c \
		third_party/ggml/src/ggml-cpu/ggml-cpu.c \
		user/ggml_base_meta_stub.c; do \
		$(CC) -O2 -std=gnu11 -D_GNU_SOURCE $(UPSTREAM_INC) -DGGML_CPU_GENERIC \
			-DAI_GGML_BASE_PRESENT -c $$f \
			-o $(BUILD)/gguf_upstream_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	@for f in third_party/ggml/src/ggml-backend.cpp \
		third_party/ggml/src/ggml-threading.cpp \
		third_party/ggml/src/ggml-cpu/ggml-cpu.cpp \
		third_party/ggml/src/ggml-cpu/ops.cpp \
		third_party/ggml/src/ggml-cpu/traits.cpp \
		third_party/ggml/src/ggml-cpu/binary-ops.cpp \
		third_party/ggml/src/ggml-cpu/unary-ops.cpp \
		third_party/ggml/src/ggml-cpu/vec.cpp \
		third_party/ggml/src/ggml-cpu/hbm.cpp \
		third_party/ggml/src/ggml-cpu/amx/amx.cpp \
		third_party/ggml/src/ggml-cpu/amx/mmq.cpp \
		third_party/ggml/src/ggml-cpu/tiled/tiled.cpp \
		third_party/ggml/src/ggml-cpu/tiled/tiled-kernel.cpp; do \
		g++ -O2 -std=c++17 $(UPSTREAM_INC) -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT \
			-c $$f -o $(BUILD)/gguf_upstream_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	@# gguf.cpp 是唯一用 -fexceptions 编译的上游单元（写盘路径有 throw）。
	@# 宿主回归直接由 libstdc++ 提供完整异常 ABI 与 typeinfo vtable；
	@# 目标 ABI 编译才用 cxxabi.cpp 的最小降级桩（见 ci-cross-check.sh）。
	@# 这里不能链 mini-std 版 cxxabi.o：它的 weak typeinfo vtable 空数组
	@# 会在部分宿主链接器下覆盖 libstdc++ 的强定义，虚调用走到 NULL 段错误。
	g++ -O2 -std=c++17 -fexceptions $(UPSTREAM_INC) -D_GNU_SOURCE \
		-DAI_GGML_BASE_PRESENT -c third_party/ggml/src/gguf.cpp \
		-o $(BUILD)/gguf_upstream_objs/third_party_ggml_src_gguf.cpp.o
	g++ -O2 $(BUILD)/gguf_upstream_objs/*.o -o $(BUILD)/test_gguf_upstream -lm -lpthread
	$(BUILD)/test_gguf_upstream $(BUILD)/tiny_llama_a.gguf
	$(GIT) diff --exit-code -- user/gguf_upstream_ref.h || \
	  { echo "gguf upstream ref drift:"; $(GIT) diff -- user/gguf_upstream_ref.h | head -40; exit 1; }

# P17：上游 gguf.cpp 加载器 -> 上游 ggml-cpu 计算图端到端
# 复用 test-gguf-upstream 编好的上游全套 .o，只补两个测试 .o。
# P18：上游 llama.cpp 的 llama-hparams.cpp（未修改）逐方法回归
# 复用 test-gguf-upstream 编好的上游 ggml / gguf .o 提供 ggml_abort 等符号。
# P19：上游 llama.cpp 的 llama-arch.cpp（未修改）4 张表 + 8 个分类器回归
# mini-std::map 的 find/end 语义（P19 实机 #PF 防复发）
test-mini-map:
	g++ -O2 -std=c++17 -nostdinc++ -I toolchain/sysroot/include/cxx \
		-I toolchain/sysroot/include tools/test_mini_map.cpp \
		-o $(BUILD)/test_mini_map
	$(BUILD)/test_mini_map

# P20：上游 llama.cpp llama-chat.cpp（未修改）chat template 层
# 宿主用 libstdc++ 编译同一份上游源码产出 golden，目标侧用 mini-std 比对。
# P21：上游 chatml 模板 -> P12 BPE tokenizer 端到端（宿主只跑渲染）
test-chat-bpe-e2e:
	$(PYTHON) tools/make_chat_bpe_ref.py
	@LLINC="-I third_party/llama.cpp/include -I third_party/llama.cpp/src $(UPSTREAM_INC)"; \
	CXXF="-std=c++17 -fexceptions -fno-rtti -nostdinc++ -I toolchain/sysroot/include/cxx \
		-O2 -DAI_MINI_STD_NO_THROW -D_GNU_SOURCE -DAI_P21_HOST"; \
	g++ $$CXXF $$LLINC -I include -I user \
		-c third_party/llama.cpp/src/llama-chat.cpp -o $(BUILD)/chat_bpe_chat.o && \
	g++ $$CXXF $$LLINC -I include -I user -include type_traits \
		-c user/chat_bpe_e2e.cpp -o $(BUILD)/chat_bpe_e2e.o && \
	g++ $$CXXF $$LLINC -I include -I user \
		-c tools/test_chat_bpe_host.cpp -o $(BUILD)/chat_bpe_host_main.o && \
	g++ $$CXXF -I toolchain/sysroot/include -c toolchain/sysroot/src/cxxabi.cpp \
		-o $(BUILD)/chat_bpe_cxxabi.o && \
	g++ $(BUILD)/chat_bpe_chat.o $(BUILD)/chat_bpe_e2e.o \
		$(BUILD)/chat_bpe_host_main.o $(BUILD)/chat_bpe_cxxabi.o \
		-o $(BUILD)/test_chat_bpe_e2e
	$(BUILD)/test_chat_bpe_e2e
	$(GIT) diff --exit-code -- user/chat_bpe_ref.h

test-llama-chat:
	@LLINC="-I third_party/llama.cpp/include -I third_party/llama.cpp/src $(UPSTREAM_INC)"; \
	g++ -O2 -std=c++17 -fexceptions $$LLINC -I include -I user \
		-c third_party/llama.cpp/src/llama-chat.cpp \
		-o $(BUILD)/llama_chat_host.o && \
	g++ -O2 -std=c++17 -fexceptions $$LLINC -I include -I user \
		-c user/llama_chat_test.cpp -o $(BUILD)/llama_chat_test_host.o && \
	g++ -O2 -std=c++17 -fexceptions $$LLINC -I include -I user \
		-c tools/test_llama_chat_emit.cpp -o $(BUILD)/test_llama_chat_emit_main.o && \
	g++ -O2 $(BUILD)/llama_chat_host.o $(BUILD)/llama_chat_test_host.o \
		$(BUILD)/test_llama_chat_emit_main.o -o $(BUILD)/test_llama_chat_emit
	$(PYTHON) tools/make_llama_chat_ref.py
	$(GIT) diff --exit-code -- user/llama_chat_ref.h

test-llama-arch:
	$(PYTHON) tools/make_llama_arch_ref.py
	$(MAKE) test-gguf-upstream > /dev/null
	@LLINC="-I third_party/llama.cpp/include -I third_party/llama.cpp/src"; \
	for f in third_party/llama.cpp/src/llama-arch.cpp user/llama_arch_compat.cpp \
		user/llama_arch_test.cpp tools/test_llama_arch_host.cpp; do \
		g++ -O2 -std=c++17 $(UPSTREAM_INC) $$LLINC -D_GNU_SOURCE \
			-DAI_GGML_BASE_PRESENT -include type_traits \
			-c $$f -o $(BUILD)/gguf_upstream_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	@# 只留本阶段的 main
	rm -f $(BUILD)/gguf_upstream_objs/tools_test_gguf_upstream_host.c.o
	g++ -O2 $(BUILD)/gguf_upstream_objs/*.o -o $(BUILD)/test_llama_arch -lm -lpthread
	$(BUILD)/test_llama_arch
	$(GIT) diff --exit-code -- user/llama_arch_ref.h

test-llama-hparams:
	$(PYTHON) tools/make_llama_hparams_ref.py
	$(MAKE) test-gguf-upstream > /dev/null
	@LLINC="-I third_party/llama.cpp/include -I third_party/llama.cpp/src"; \
	g++ -O2 -std=c++17 $(UPSTREAM_INC) $$LLINC -D_GNU_SOURCE \
		-DAI_GGML_BASE_PRESENT -include type_traits \
		-c third_party/llama.cpp/src/llama-hparams.cpp \
		-o $(BUILD)/gguf_upstream_objs/llama_hparams_upstream.cpp.o && \
	g++ -O2 -std=c++17 $(UPSTREAM_INC) $$LLINC -D_GNU_SOURCE \
		-DAI_GGML_BASE_PRESENT -include type_traits \
		-c user/llama_hparams_test.cpp \
		-o $(BUILD)/gguf_upstream_objs/user_llama_hparams_test.cpp.o && \
	g++ -O2 -std=c++17 $(UPSTREAM_INC) $$LLINC -D_GNU_SOURCE \
		-c tools/test_llama_hparams_host.cpp \
		-o $(BUILD)/gguf_upstream_objs/tools_test_llama_hparams_host.cpp.o
	@# 只留本阶段的 main
	rm -f $(BUILD)/gguf_upstream_objs/tools_test_gguf_upstream_host.c.o \
		$(BUILD)/gguf_upstream_objs/tools_test_upstream_graph_host.c.o \
		$(BUILD)/gguf_upstream_objs/user_upstream_graph_test.c.o
	g++ -O2 $(BUILD)/gguf_upstream_objs/*.o -o $(BUILD)/test_llama_hparams -lm -lpthread
	$(BUILD)/test_llama_hparams
	$(GIT) diff --exit-code -- user/llama_hparams_ref.h

test-upstream-graph:
	$(PYTHON) tools/make_upstream_graph.py
	$(MAKE) test-gguf-upstream > /dev/null
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT \
		-c tools/test_upstream_graph_host.c \
		-o $(BUILD)/gguf_upstream_objs/tools_test_upstream_graph_host.c.o
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT \
		-c user/upstream_graph_test.c \
		-o $(BUILD)/gguf_upstream_objs/user_upstream_graph_test.c.o
	@# 去掉 P16 的宿主 main，避免两个 main 冲突
	rm -f $(BUILD)/gguf_upstream_objs/tools_test_gguf_upstream_host.c.o
	g++ -O2 $(BUILD)/gguf_upstream_objs/*.o -o $(BUILD)/test_upstream_graph -lm -lpthread
	$(BUILD)/test_upstream_graph $(BUILD)/upstream_graph.gguf
	$(GIT) diff --exit-code -- user/upstream_graph_ref.h

test-ggml-cpu:
	$(PYTHON) tools/make_ggml_cpu_ref.py
	mkdir -p $(BUILD)/ggml_cpu_objs
	rm -f $(BUILD)/ggml_cpu_objs/*.o
	@for f in tools/test_ggml_cpu_host.c user/ggml_cpu_test.c \
		third_party/ggml/src/ggml.c third_party/ggml/src/ggml-alloc.c \
		third_party/ggml/src/ggml-quants.c \
		third_party/ggml/src/ggml-cpu/quants.c \
		third_party/ggml/src/ggml-cpu/ggml-cpu.c \
		user/ggml_upstream_glue.c user/ggml_vecdot_tables.c \
		user/ggml_base_meta_stub.c; do \
		$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) -D_GNU_SOURCE -DGGML_CPU_GENERIC \
			-D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -c $$f \
			-o $(BUILD)/ggml_cpu_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	@for f in third_party/ggml/src/ggml-backend.cpp \
		third_party/ggml/src/ggml-threading.cpp \
		third_party/ggml/src/ggml-cpu/ggml-cpu.cpp \
		third_party/ggml/src/ggml-cpu/ops.cpp \
		third_party/ggml/src/ggml-cpu/traits.cpp \
		third_party/ggml/src/ggml-cpu/binary-ops.cpp \
		third_party/ggml/src/ggml-cpu/unary-ops.cpp \
		third_party/ggml/src/ggml-cpu/vec.cpp \
		third_party/ggml/src/ggml-cpu/hbm.cpp \
		third_party/ggml/src/ggml-cpu/amx/amx.cpp \
		third_party/ggml/src/ggml-cpu/amx/mmq.cpp \
		third_party/ggml/src/ggml-cpu/tiled/tiled.cpp \
		third_party/ggml/src/ggml-cpu/tiled/tiled-kernel.cpp; do \
		g++ -O2 -std=c++17 $(UPSTREAM_INC) -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT \
			-c $$f -o $(BUILD)/ggml_cpu_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	g++ -O2 $(BUILD)/ggml_cpu_objs/*.o -o $(BUILD)/test_ggml_cpu -lm -lpthread
	$(BUILD)/test_ggml_cpu
	$(GIT) diff --exit-code -- user/ggml_cpu_ref.h

test-ggml-base:
	$(PYTHON) tools/make_ggml_base_ref.py
	mkdir -p $(BUILD)/ggml_base_objs
	@for f in tools/test_ggml_base_host.c user/ggml_base_test.c \
		third_party/ggml/src/ggml.c third_party/ggml/src/ggml-alloc.c \
		third_party/ggml/src/ggml-quants.c \
		third_party/ggml/src/ggml-cpu/quants.c \
		user/ggml_upstream_glue.c \
		user/ggml_base_meta_stub.c; do \
		$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) -DGGML_CPU_GENERIC \
			-DAI_GGML_BASE_PRESENT -c $$f \
			-o $(BUILD)/ggml_base_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	@# P14 不链接 ggml-cpu.c 本体，两张表仍由 vecdot_tables.c 定义/填充，
	@# 因此这一份要按「未定义 AI_GGML_BASE_PRESENT」编译。
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) -DGGML_CPU_GENERIC \
		-c user/ggml_vecdot_tables.c \
		-o $(BUILD)/ggml_base_objs/user_ggml_vecdot_tables.c.o
	@for f in third_party/ggml/src/ggml-backend.cpp \
		third_party/ggml/src/ggml-threading.cpp; do \
		g++ -O2 -std=c++17 $(UPSTREAM_INC) -DAI_GGML_BASE_PRESENT \
			-c $$f -o $(BUILD)/ggml_base_objs/$$(echo $$f | tr / _).o || exit 1; \
	done
	g++ -O2 $(BUILD)/ggml_base_objs/*.o -o $(BUILD)/test_ggml_base -lm
	$(BUILD)/test_ggml_base
	$(GIT) diff --exit-code -- user/ggml_base_ref.h

# P13：真实张量命名 + Q4_0 量化权重的元数据驱动 Llama 推理
test-quant-llama:
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		tools/make_q13_blobs.c third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c toolchain/sysroot/src/libm.c \
		-o $(BUILD)/make_q13_blobs -lm
	$(PYTHON) tools/make_quant_llama.py --emit-w
	$(BUILD)/make_q13_blobs $(BUILD)/q13_w.f32 $(BUILD)/q13_q4.bin $(BUILD)/q13_deq.f32
	$(PYTHON) tools/make_quant_llama.py --emit-gguf
	$(CC) -O2 -std=gnu11 -DGGML_CPU_GENERIC $(UPSTREAM_INC) \
		tools/test_quant_llama_host.c user/quant_llama.c user/gguf_loader.c \
		third_party/ggml/src/ggml-cpu/quants.c \
		third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c user/ggml_vecdot_tables.c \
		toolchain/sysroot/src/libm.c -o $(BUILD)/test_quant_llama -lm
	$(BUILD)/test_quant_llama $(BUILD)/tiny_llama_q4.gguf
	$(GIT) diff --exit-code -- user/q13_ref.h

# P12：通用 GGUF BPE tokenizer（byte-level BPE / 独立 Python 参考）
test-bpe:
	$(PYTHON) tools/make_bpe_gguf.py
	$(CC) -O2 -std=gnu11 -I include -I user \
		tools/test_bpe_host.c user/bpe_tokenizer.c user/gguf_loader.c \
		-o $(BUILD)/test_bpe
	$(BUILD)/test_bpe $(BUILD)/bpe_tok.gguf
	$(GIT) diff --exit-code -- user/bpe_ref.h

# P11：通用加载器与独立 Python 解析器交叉验证（覆盖全部现有 GGUF 文件）
test-gguf-loader:
	$(PYTHON) tools/make_tiny_gguf.py >/dev/null
	$(PYTHON) tools/make_tiny_gguf_q6k.py >/dev/null
	$(PYTHON) tools/make_steps_gguf.py --emit-gguf >/dev/null 2>&1 || true
	$(PYTHON) tools/make_tf_gguf.py >/dev/null 2>&1 || true
	$(PYTHON) tools/make_llama_gguf.py >/dev/null 2>&1 || true
	$(PYTHON) tools/make_llama_specs.py >/dev/null 2>&1 || true
	$(PYTHON) tools/make_bpe_gguf.py >/dev/null 2>&1 || true
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		tools/make_q13_blobs.c third_party/ggml/src/ggml-quants.c \
		user/ggml_upstream_glue.c toolchain/sysroot/src/libm.c \
		-o $(BUILD)/make_q13_blobs -lm
	$(PYTHON) tools/make_quant_llama.py --emit-w >/dev/null
	$(BUILD)/make_q13_blobs $(BUILD)/q13_w.f32 $(BUILD)/q13_q4.bin $(BUILD)/q13_deq.f32 >/dev/null
	$(PYTHON) tools/make_quant_llama.py --emit-gguf >/dev/null
	$(PYTHON) tools/gguf_expect.py
	$(CC) -O2 -std=gnu11 -I include -I user -I $(BUILD) \
		tools/test_gguf_loader_host.c user/gguf_loader.c \
		-o $(BUILD)/test_gguf_loader
	$(BUILD)/test_gguf_loader

# P11：通用 GGUF 加载器 + 元数据驱动双规格 Llama 推理
test-llama-generic:
	$(PYTHON) tools/make_llama_specs.py
	$(CC) -O2 -std=gnu11 -I include -I user \
		tools/test_llama_generic_host.c user/llama_generic.c user/gguf_loader.c \
		-o $(BUILD)/test_llama_generic -lm
	$(BUILD)/test_llama_generic $(BUILD)/tiny_llama_a.gguf $(BUILD)/tiny_llama_b.gguf
	$(GIT) diff --exit-code -- user/llama_specs_ref.h

# P10：ring3 侧按需分页探针（宿主用原生 mmap/read 验证偏移比对逻辑）
test-demand-probe:
	$(PYTHON) tools/make_llama_gguf.py
	$(CC) -O2 -std=gnu11 -I include -I user \
		tools/test_demand_probe_host.c user/demand_probe.c \
		-o $(BUILD)/test_demand_probe
	$(BUILD)/test_demand_probe $(BUILD)/tiny_llama.gguf

# P9：2 层 Llama 风格 Transformer（RoPE + 多层 KV cache + SwiGLU FFN）
test-llama:
	$(PYTHON) tools/make_llama_gguf.py
	$(CC) -O2 -std=gnu11 -I include -I user \
		tools/test_llama_host.c user/llama_infer.c \
		-o $(BUILD)/test_llama -lm
	$(BUILD)/test_llama $(BUILD)/tiny_llama.gguf
	$(GIT) diff --exit-code -- user/llama_ref.h

# P8：attention + KV cache 单层 Transformer 解码 / tokenizer / 采样器
test-transformer:
	$(PYTHON) tools/make_tf_gguf.py
	$(CC) -O2 -std=gnu11 -I include -I user \
		tools/test_transformer_host.c user/transformer_infer.c \
		-o $(BUILD)/test_transformer -lm
	$(BUILD)/test_transformer $(BUILD)/tiny_tf.gguf
	$(GIT) diff --exit-code -- user/tf_ref.h

# ggml-cpu 上游 vec_dot：27 个量化点积算子（未修改上游 quants.c）宿主数值回归
# 期望值由 ggml-quants.c 的 dequantize_row_* 反量化 + double 独立累加得出
test-ggml-vecdot:
	$(CC) -O2 -std=gnu11 -I toolchain/sysroot/include \
		-c toolchain/sysroot/src/libm.c -o $(BUILD)/libm_vd.o
	$(CC) -O2 -std=gnu11 -DGGML_CPU_GENERIC -I toolchain/sysroot/include $(UPSTREAM_INC) \
		-c third_party/ggml/src/ggml-cpu/quants.c -o $(BUILD)/ggml_cpu_quants.o
	$(CC) -O2 -std=gnu11 -I toolchain/sysroot/include $(UPSTREAM_INC) \
		-c third_party/ggml/src/ggml-quants.c -o $(BUILD)/ggml_quants_vd.o
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		-c user/ggml_upstream_glue.c -o $(BUILD)/ggml_glue_vd.o
	$(CC) -O2 -std=gnu11 -DGGML_CPU_GENERIC $(UPSTREAM_INC) \
		-c user/ggml_vecdot_test.c -o $(BUILD)/ggml_vecdot_test.o
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) \
		-c user/ggml_vecdot_tables.c -o $(BUILD)/ggml_vecdot_tables.o
	$(CC) -O2 -std=gnu11 tools/test_ggml_vecdot_host.c \
		$(BUILD)/ggml_vecdot_test.o $(BUILD)/ggml_vecdot_tables.o \
		$(BUILD)/ggml_cpu_quants.o $(BUILD)/ggml_quants_vd.o \
		$(BUILD)/ggml_glue_vd.o $(BUILD)/libm_vd.o \
		-o $(BUILD)/test_ggml_vecdot
	$(BUILD)/test_ggml_vecdot

# ggml 风格标量算子：宿主数值回归（独立 double 参考 + 真实算子源码）
test-ggml-scalar: test-libm
	$(PYTHON) tools/make_ggml_ref.py
	$(CC) -O2 -std=gnu11 -I toolchain/sysroot/include -I user \
		-c user/ggml_core.c -o $(BUILD)/ggml_core_host.o
	$(CC) -O2 -std=gnu11 -I user tools/test_ggml_scalar.c \
		$(BUILD)/ggml_core_host.o $(BUILD)/libm_host.o -lm \
		-o $(BUILD)/test_ggml_scalar
	$(BUILD)/test_ggml_scalar
	$(GIT) diff --exit-code -- user/ggml_ref.h user/ggml_inputs.h

# sysroot libm 子集：与宿主 libm 做数值比对（符号重命名避免 glibc 冲突）
LIBM_RENAME := -Dfabsf=ai_fabsf -Dcopysignf=ai_copysignf -Dsqrtf=ai_sqrtf -Dfloorf=ai_floorf -Dceilf=ai_ceilf -Dtruncf=ai_truncf -Droundf=ai_roundf -Dfmaf=ai_fmaf -Dfmodf=ai_fmodf -Dfrexpf=ai_frexpf -Dldexpf=ai_ldexpf -Dmodff=ai_modff -Dexpf=ai_expf -Dexp2f=ai_exp2f -Dlogf=ai_logf -Dlog2f=ai_log2f -Dpowf=ai_powf -Dtanhf=ai_tanhf -Dsinf=ai_sinf -Dcosf=ai_cosf -Dhypotf=ai_hypotf -Dcoshf=ai_coshf
test-libm:
	$(CC) -O2 -std=gnu11 -I toolchain/sysroot/include $(LIBM_RENAME) \
		-c toolchain/sysroot/src/libm.c -o $(BUILD)/libm_host.o
	$(CC) -O2 -std=gnu11 tools/test_libm.c $(BUILD)/libm_host.o -lm \
		-o $(BUILD)/test_libm
	$(BUILD)/test_libm

# syscall GS 平衡回归（EXIT/YIELD 不返回路径必须 swapgs）
test-gs:
	$(PYTHON) tools/test_gs_balance.py .

# 进程隔离测试：真实 vm.c/proc.c 的页表权限、ELF 加载、调度轮转、异常隔离
test-proc:
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-DAI_PROC_HOST_TEST -I include -I kernel tools/test_proc.c \
		kernel/vm.c kernel/proc.c -o $(BUILD)/test_proc
	$(BUILD)/test_proc

# P22：真线程 + futex 内核状态机回归（真实 proc.c/vm.c + host 桩）
test-thread:
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-DAI_PROC_HOST_TEST -I include -I kernel tools/test_thread.c \
		kernel/vm.c kernel/proc.c -o $(BUILD)/test_thread
	$(BUILD)/test_thread

# P29：未修改上游 llama-sampler.cpp 在 host 上跑真实 API 采样链，
# 与写死在 user/upstream_sampler_probe.c 的 golden 逐项比对（同源码双 ABI 交叉）
test-upstream-sampler:
	$(MAKE) test-ggml-cpu
	@O=$(BUILD)/ggml_cpu_objs; \
	g++ -O2 -std=c++17 -fexceptions -fno-rtti -fpermissive -nostdinc++ \
		$(UPSTREAM_INC) -I third_party/llama.cpp/include -I third_party/llama.cpp/src \
		-I toolchain/sysroot/include/cxx -I toolchain/sysroot/include \
		-D_GNU_SOURCE -DGGML_CPU_GENERIC -DAI_MINI_STD_NO_THROW \
		-ffunction-sections -fdata-sections \
		-c third_party/llama.cpp/src/llama-sampler.cpp -o $$O/llama_sampler_cpp.o && \
	g++ -O2 -std=c++17 -fexceptions -fno-rtti -fpermissive -nostdinc++ \
		$(UPSTREAM_INC) -I third_party/llama.cpp/include -I third_party/llama.cpp/src \
		-I toolchain/sysroot/include/cxx -I toolchain/sysroot/include \
		-ffunction-sections -fdata-sections \
		-c user/llama_sampler_glue.cpp -o $$O/llama_sampler_glue.o && \
	g++ -O2 -std=c++17 -fno-exceptions -fno-rtti -nostdinc++ \
		$(UPSTREAM_INC) -I third_party/llama.cpp/include -I third_party/llama.cpp/src \
		-I toolchain/sysroot/include/cxx -I toolchain/sysroot/include \
		-c user/llama_arch_compat.cpp -o $$O/llama_arch_compat_cpp.o && \
	gcc -O2 -std=gnu11 -I include -I user -I third_party/ggml/include -I third_party/llama.cpp/include \
		-ffunction-sections -fdata-sections \
		-c user/upstream_sampler_probe.c -o $$O/upstream_sampler_probe.o && \
	gcc -O2 -c tools/test_upstream_sampler_host.c -o $$O/test_upstream_sampler_host.o && \
	g++ -O2 -Wl,--gc-sections $$(ls $$O/*.o | grep -v 'test_ggml_cpu_host.c.o' \
		| grep -v 'tools_test_llama_cli_host.c.o' | grep -v 'user_llama_cli.c.o') \
		-o $(BUILD)/test_upstream_sampler -lm -lpthread
	$(BUILD)/test_upstream_sampler

# P28：mini-std <regex> 子集与完整 libstdc++ 的交叉回归
test-mini-regex:
	mkdir -p $(BUILD)/p28
	g++ -O2 -std=c++17 -c tools/test_mini_regex_golden.cpp \
		-o $(BUILD)/p28/golden.o
	g++ -O2 -std=c++17 -fno-exceptions -fno-rtti -nostdinc++ \
		-I toolchain/sysroot/include/cxx -c tools/test_mini_regex_host.cpp \
		-o $(BUILD)/p28/host.o
	g++ -O2 $(BUILD)/p28/*.o -o $(BUILD)/p28/test_mini_regex
	$(BUILD)/p28/test_mini_regex

# P28：未修改上游 llama-sampler.cpp 在 freestanding mini-std 下语法编译零错误
# （-fexceptions 与 P20 的 llama-chat.cpp 同口径；仅语法验证，不链接进镜像）
test-upstream-sampler-syntax:
	g++ -std=c++17 -fexceptions -fno-rtti -fpermissive -nostdinc++ \
		-I toolchain/sysroot/include/cxx -I toolchain/sysroot/include \
		-I include -I user -I third_party/ggml/include \
		-I third_party/ggml/src -I third_party/ggml/src/ggml-cpu \
		-I third_party/llama.cpp/include -I third_party/llama.cpp/src \
		-D_GNU_SOURCE -DGGML_CPU_GENERIC -DAI_MINI_STD_NO_THROW \
		-fsyntax-only third_party/llama.cpp/src/llama-sampler.cpp
	@echo "upstream llama-sampler.cpp syntax: PASS (mini-std, freestanding)"

# P27：mini-std 的 string_view / <random> / iterator tag 双标准库交叉回归
# golden 用完整 libstdc++ 编，host 侧用 -nostdinc++ + mini-std 编
test-mini-random:
	mkdir -p $(BUILD)/p27
	g++ -O2 -std=c++17 -c tools/test_mini_random_golden.cpp \
		-o $(BUILD)/p27/golden.o
	g++ -O2 -std=c++17 -fno-exceptions -fno-rtti -nostdinc++ \
		-I toolchain/sysroot/include/cxx -c tools/test_mini_random_host.cpp \
		-o $(BUILD)/p27/host.o
	g++ -O2 $(BUILD)/p27/*.o -o $(BUILD)/p27/test_mini_random
	$(BUILD)/p27/test_mini_random

# P26：llama-cli 全链路（model/context/graph/sampler）host 回归，
# 用真实上游 ggml cgraph 执行输出头，期望值来自独立 Python double 参考
test-llama-cli:
	$(PYTHON) tools/make_tf_gguf.py > /dev/null
	$(MAKE) test-ggml-cpu
	$(CC) -O2 -std=gnu11 $(UPSTREAM_INC) -D_GNU_SOURCE -DGGML_CPU_GENERIC \
		-DAI_GGML_BASE_PRESENT -c user/llama_cli.c \
		-o $(BUILD)/ggml_cpu_objs/user_llama_cli.c.o
	$(CC) -O2 -std=gnu11 -c tools/test_llama_cli_host.c \
		-o $(BUILD)/ggml_cpu_objs/tools_test_llama_cli_host.c.o
	g++ -O2 $$(ls $(BUILD)/ggml_cpu_objs/*.o | grep -v 'test_ggml_cpu_host.c.o') \
		-o $(BUILD)/test_llama_cli -lm -lpthread
	$(BUILD)/test_llama_cli $(BUILD)/tiny_tf.gguf
	$(GIT) diff --exit-code -- user/tf_ref.h

# P25：SIMD 变体（scalar/SSE2/AVX2）与运行期 CPUID+XCR0 分发 host 回归
test-simd-variants:
	$(PYTHON) tools/make_simd_variants_ref.py
	$(CC) -O2 -std=gnu11 -I include -I user \
		tools/test_simd_variants.c user/simd_variants.c -lm \
		-o $(BUILD)/test_simd_variants
	$(BUILD)/test_simd_variants
	$(GIT) diff --exit-code -- user/simd_variants_ref.h

# P23：共享页缓存 + 写回 host 回归（真实 usercall.c + FS 驱动 + 回环镜像）
test-pagecache:
	python3 tools/make_test_fs.py
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-DAI_USRCALL_HOST_TEST -I include -I kernel -I kernel/fs \
		tools/test_pagecache.c kernel/usercall.c kernel/fs/blkdev.c \
		kernel/fs/vfs.c kernel/fs/fat.c kernel/fs/ext.c \
		kernel/fs/ntfs.c -o $(BUILD)/test_pagecache
	$(BUILD)/test_pagecache $(BUILD)/fsimg

# 真实 GGUF 解析 + Q8_0/RMSNorm/GEMV 算子链 + malloc 回收（host 交叉验证）
test-gguf:
	python3 tools/make_tiny_gguf.py
	$(CC) -O2 -std=gnu11 -Wall -Wextra -I user \
		tools/test_gguf_infer.c user/infer_core.c -o $(BUILD)/test_gguf_infer -lm
	$(BUILD)/test_gguf_infer $(BUILD)/tiny.gguf $(BUILD)/tiny.gguf.expected

# 用户态 syscall 扩展层测试：真实 usercall.c + 全部 FS 驱动 + 回环镜像
test-usercall:
	python3 tools/make_test_fs.py
	$(CC) -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
		-DAI_USRCALL_HOST_TEST -I include -I kernel -I kernel/fs \
		tools/test_usercall.c kernel/usercall.c \
		kernel/fs/blkdev.c kernel/fs/vfs.c kernel/fs/fat.c \
		kernel/fs/ext.c kernel/fs/ntfs.c -o $(BUILD)/test_usercall
	$(BUILD)/test_usercall $(BUILD)/fsimg

# 用造好的交叉编译器把 C/C++ 示例编译成 AI OS 用户态 ELF
cross-user:
	@test -x "$(CROSS_PREFIX)gcc" || \
	  { echo "cross toolchain missing: run tools/build-cross.sh first"; exit 1; }
	mkdir -p build/user
	$(CROSS_PREFIX)gcc -std=gnu11 $(USER_CFLAGS) \
		user/hello.c $(CROSS_SYSROOT)/usr/lib/crt0.o -lc -lgcc \
		-o build/user/hello.elf
	$(CROSS_PREFIX)g++ -std=c++17 $(USER_CFLAGS) -nostdinc++ \
		user/hello.cpp $(CROSS_SYSROOT)/usr/lib/crt0.o -lc -lgcc \
		-o build/user/hello_cpp.elf
	$(CROSS_PREFIX)gcc -std=gnu11 $(USER_CFLAGS) -I user \
		user/shell.c user/aish_core.c $(CROSS_SYSROOT)/usr/lib/crt0.o -lc -lgcc \
		-o build/user/shell.elf
	@echo "AI OS user programs: build/user/hello.elf build/user/hello_cpp.elf build/user/shell.elf"

# 可选：CMake 交叉工具链构建内核
cmake-kernel:
	cmake -DCMAKE_TOOLCHAIN_FILE=toolchain/x86_64-ai-elf.cmake \
	      -B $(BUILD)/cmake -S .
	cmake --build $(BUILD)/cmake --target AIKERNEL.ELF

clean:
	rm -rf $(BUILD)
