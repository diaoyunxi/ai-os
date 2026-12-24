#!/usr/bin/env bash
# ==========================================================================
# 主 CI 使用的「交叉编译到 AI OS」确定性验证（秒级，无大源码下载）。
#
# 用构建机 gcc/g++ 以 AI OS freestanding 目标参数编译（自定义 user.ld、
# 自有 sysroot 头、crt0、stub libc），产出与完整 x86_64-ai-elf 交叉工具链
# 同一目标 ABI 的用户态 ELF，并逐项校验 ELF64 / x86-64 / ET_EXEC /
# 加载基址 0x400000 / _start / main / 无未定义符号 / 无动态解释器。
#
# 完整的 binutils + gcc(c,c++) + libgcc 源码构建保留在
# tools/build-cross.sh 与 .github/workflows/cross-full.yml（手动触发）。
# ==========================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/build/user"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$OUT"

# -march=x86-64 锁定基线 ISA：与内核/UEFI 一致，避免宿主 GCC 在 -O2 下
# 把变量移位优化成 BMI2 的 shlx 等 VEX 指令（QEMU qemu64 不支持会 #UD）。
TARGET_FLAGS=(-O2 -march=x86-64 -ffreestanding -fno-builtin -fno-pic -fno-pie
              -fno-stack-protector -mno-red-zone -static -nostartfiles
              -nodefaultlibs -T "$ROOT/toolchain/linker/user.ld"
              -Wl,--build-id=none)
INC=(-I "$ROOT/toolchain/sysroot/include" -I "$ROOT/include" -I "$ROOT/user"
     -I "$ROOT/third_party/ggml/include" -I "$ROOT/third_party/ggml/src"
     -I "$ROOT/third_party/ggml/src/ggml-cpu"
     -I "$ROOT/third_party/llama.cpp/include" -I "$ROOT/third_party/llama.cpp/src")
CXXFLAGS=(-std=c++17 -fno-exceptions -fno-rtti -nostdinc++
          -I "$ROOT/toolchain/sysroot/include/cxx")

echo "==> AI OS target ABI: compile stub libc / crt0"
gcc -std=gnu11 "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -c "$ROOT/toolchain/sysroot/src/libc.c" -o "$TMP/libc.o"
gcc -std=gnu11 "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -c "$ROOT/toolchain/sysroot/src/crt0.S" -o "$TMP/crt0.o"
gcc -std=gnu11 "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -c "$ROOT/toolchain/sysroot/src/libm.c" -o "$TMP/libm.o"

build() { # build <out> <compiler> <flags...> <srcs...>
    local out="$1" cc="$2"; shift 2
    echo "==> compile $(basename "$out") for AI OS"
    "$cc" "$@" "${TARGET_FLAGS[@]}" "${INC[@]}" \
        "$TMP/crt0.o" "$TMP/libc.o" "$TMP/libm.o" -o "$out"
}

build "$OUT/hello.elf" gcc -std=gnu11 "$ROOT/user/hello.c"
build "$OUT/hello_cpp.elf" g++ "${CXXFLAGS[@]}" "$ROOT/user/hello.cpp"
# P14：上游 ggml-base 的 C++ 编译单元（ggml-backend.cpp 3245 行，
# ggml-threading.cpp）用 mini-std 编成目标 ABI 的 .o，再由 gcc 与纯 C
# 上游本体一起链接进 gguf_infer.elf。
echo "==> compile upstream ggml-base + ggml-cpu C++ backend units for AI OS"
for f in ggml-backend.cpp ggml-threading.cpp \
         ggml-cpu/ggml-cpu.cpp ggml-cpu/ops.cpp ggml-cpu/traits.cpp \
         ggml-cpu/binary-ops.cpp ggml-cpu/unary-ops.cpp ggml-cpu/vec.cpp \
         ggml-cpu/hbm.cpp ggml-cpu/amx/amx.cpp ggml-cpu/amx/mmq.cpp \
         ggml-cpu/tiled/tiled.cpp ggml-cpu/tiled/tiled-kernel.cpp; do
    g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
        -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -DGGML_CPU_GENERIC \
        -c "$ROOT/third_party/ggml/src/$f" -o "$TMP/$(echo "$f" | tr / _).o"
done
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" -fexceptions \
    -c "$ROOT/toolchain/sysroot/src/cxxabi.cpp" -o "$TMP/cxxabi.o"
# P16：上游 gguf.cpp 是唯一用 -fexceptions 编译的上游单元（写盘路径有
# throw）；异常 ABI 与 typeinfo vtable 由 cxxabi.o 如实降级提供。
echo "==> compile upstream gguf.cpp loader for AI OS"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" -fexceptions \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -DGGML_CPU_GENERIC \
    -c "$ROOT/third_party/ggml/src/gguf.cpp" -o "$TMP/gguf.o"

# P18：llama.cpp 上层的 llama-hparams.cpp（同 commit 对齐，未修改）。
# llama-hparams.h 的 static_assert(is_trivially_copyable) 在其 <algorithm>
# 间接带入 <type_traits> 之前，故用 -include type_traits 预包含（编译配置，
# 非源码补丁）；mini-std 用编译器内建实现该 trait。
echo "==> compile upstream llama.cpp llama-hparams.cpp for AI OS"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -include type_traits \
    -c "$ROOT/third_party/llama.cpp/src/llama-hparams.cpp" -o "$TMP/llama_hparams.o"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -include type_traits \
    -c "$ROOT/user/llama_hparams_test.cpp" -o "$TMP/llama_hparams_test.o"

# P19：llama.cpp 的 llama-arch.cpp（未修改，1703 行 / 122 KB），
# 4 张静态 std::map 在 crt0 的 .init_array 里构造（P16 已打通）。
echo "==> compile upstream llama.cpp llama-arch.cpp for AI OS"
for f in "$ROOT/third_party/llama.cpp/src/llama-arch.cpp" \
         "$ROOT/user/llama_arch_compat.cpp" "$ROOT/user/llama_arch_test.cpp"; do
    g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
        -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -include type_traits \
        -c "$f" -o "$TMP/$(basename "$f" | tr . _).o"
done

# P20：llama.cpp 的 llama-chat.cpp（未修改，41 KB / 58 个 chat template）。
# 上游 detect_template 有 try/catch，必须用 -fexceptions 才能编译；
# AI_MINI_STD_NO_THROW 让 mini-std::map::at 不抛（cxxabi 的 __cxa_throw
# 是如实中止的降级桩），正常命中的模板名与 58 个渲染分支不受影响。
echo "==> compile upstream llama.cpp llama-chat.cpp for AI OS"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" -fexceptions \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -DAI_MINI_STD_NO_THROW \
    -c "$ROOT/third_party/llama.cpp/src/llama-chat.cpp" -o "$TMP/llama_chat.o"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" -fexceptions \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -DAI_MINI_STD_NO_THROW \
    -DAI_CHAT_TARGET -include type_traits \
    -c "$ROOT/user/llama_chat_test.cpp" -o "$TMP/llama_chat_test.o"

# P21：上游 chatml 模板 -> BPE tokenizer 端到端探针（实机全链路）
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" -fexceptions \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -DAI_MINI_STD_NO_THROW \
    -include type_traits \
    -c "$ROOT/user/chat_bpe_e2e.cpp" -o "$TMP/chat_bpe_e2e.o"

echo "==> compile mini_std.elf (C++17 mini-std, no libstdc++)"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    "$ROOT/user/mini_std.cpp" "$ROOT/toolchain/sysroot/src/cxxabi.cpp" \
    "$TMP/crt0.o" "$TMP/libc.o" "$TMP/libm.o" -o "$OUT/mini_std.elf"
# P27：mini-std string_view / <random> / iterator tag 的目标 ABI 编译验证；
# 主镜像用的同份源码去掉 main，由 gguf_infer.c 开机调用 selftest
# P29：未修改上游 llama-sampler.cpp 编成目标 ABI .o（供独立 ELF 使用）。
# -fexceptions/-fno-rtti/-fpermissive 与 P28 语法验证同口径；
# -ffunction-sections/-fdata-sections + 链接 --gc-sections 丢弃不可达的
# 后端采样/vocab/grammar 路径，只保留 probe 可达的 CPU 采样链。
echo "==> compile upstream llama-sampler.cpp for AI OS target ABI"
g++ -std=c++17 -fexceptions -fno-rtti -fpermissive -nostdinc++ \
    -I "$ROOT/toolchain/sysroot/include/cxx" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -D_GNU_SOURCE -DGGML_CPU_GENERIC -DAI_MINI_STD_NO_THROW \
    -ffunction-sections -fdata-sections \
    -c "$ROOT/third_party/llama.cpp/src/llama-sampler.cpp" -o "$TMP/llama-sampler_cpp.o"
g++ -std=c++17 -fexceptions -fno-rtti -fpermissive -nostdinc++ \
    -I "$ROOT/toolchain/sysroot/include/cxx" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -ffunction-sections -fdata-sections \
    -c "$ROOT/user/llama_sampler_glue.cpp" -o "$TMP/llama_sampler_glue.o"

# P29：上游 llama-sampler.cpp 原文 + 真实 API 探针编成**独立目标 ABI ELF**。
# 与 mini_std_p27/p28.elf 同口径：编译与 ELF 检查 + host 运行时回归；
# 不链进开机镜像 gguf_infer.elf（实机挂死与 +40KiB 映像增量相关，见 README）。
echo "==> compile upstream_sampler.elf (unmodified upstream llama-sampler.cpp)"
build "$OUT/upstream_sampler.elf" gcc -std=gnu11 -Wl,--gc-sections \
    -D_GNU_SOURCE -DAI_GGML_BASE_PRESENT -DGGML_CPU_GENERIC \
    "$TMP"/ggml-backend.cpp.o "$TMP"/ggml-threading.cpp.o \
    "$TMP"/ggml-cpu_*.o "$TMP/cxxabi.o" "$TMP/gguf.o" \
    "$TMP/llama_arch_compat_cpp.o" \
    "$ROOT/third_party/ggml/src/ggml.c" \
    "$ROOT/third_party/ggml/src/ggml-alloc.c" \
    "$ROOT/third_party/ggml/src/ggml-cpu/ggml-cpu.c" \
    "$ROOT/third_party/ggml/src/ggml-quants.c" \
    "$ROOT/third_party/ggml/src/ggml-cpu/quants.c" \
    "$ROOT/user/ggml_base_compat.c" "$ROOT/user/ggml_base_meta_stub.c" \
    "$ROOT/user/ggml_upstream_glue.c" \
    "$ROOT/user/upstream_sampler_probe.c" "$ROOT/tools/test_upstream_sampler_host.c" \
    "$TMP/llama-sampler_cpp.o" "$TMP/llama_sampler_glue.o"

echo "==> compile mini-std P28 regex probe for AI OS"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -DAI_MINI_STD_P28_NO_MAIN \
    -c "$ROOT/user/mini_std_p28.cpp" -o "$TMP/mini_std_p28.o"
echo "==> compile mini-std P27 probe for AI OS"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    -DAI_MINI_STD_P27_NO_MAIN \
    -c "$ROOT/user/mini_std_p27.cpp" -o "$TMP/mini_std_p27.o"
g++ "${CXXFLAGS[@]}" "${TARGET_FLAGS[@]}" "${INC[@]}" \
    "$ROOT/user/mini_std_p27.cpp" "$ROOT/toolchain/sysroot/src/cxxabi.cpp" \
    "$TMP/crt0.o" "$TMP/libc.o" "$TMP/libm.o" -o "$OUT/mini_std_p27.elf"
build "$OUT/shell.elf" gcc -std=gnu11 \
    "$ROOT/user/shell.c" "$ROOT/user/aish_core.c"
# ggml 本体量化层（未修改上游源码）交叉编译到同一目标 ABI
# ggml 本体量化层 + CPU 后端 vec_dot（未修改上游源码）交叉编译到同一目标 ABI；
# GGML_CPU_GENERIC 令 arch-fallback.h 选中 27 个纯标量 *_generic 实现
build "$OUT/gguf_infer.elf" gcc -std=gnu11 -D_GNU_SOURCE -DGGML_CPU_GENERIC -DAI_GGML_BASE_PRESENT \
    "$TMP"/ggml-backend.cpp.o "$TMP"/ggml-threading.cpp.o \
    "$TMP"/ggml-cpu_*.o "$TMP/cxxabi.o" "$TMP/gguf.o" \
    "$TMP/llama_hparams.o" "$TMP/llama_hparams_test.o" \
    "$TMP/llama-arch_cpp.o" "$TMP/llama_arch_compat_cpp.o" \
    "$TMP/llama_arch_test_cpp.o" \
    "$TMP/llama_chat.o" "$TMP/llama_chat_test.o" "$TMP/chat_bpe_e2e.o" \
    "$ROOT/user/gguf_upstream_test.c" "$ROOT/user/upstream_graph_test.c" \
    "$ROOT/third_party/ggml/src/ggml.c" \
    "$ROOT/third_party/ggml/src/ggml-alloc.c" \
    "$ROOT/third_party/ggml/src/ggml-cpu/ggml-cpu.c" \
    "$ROOT/user/ggml_cpu_test.c" \
    "$ROOT/user/ggml_base_compat.c" "$ROOT/user/ggml_base_meta_stub.c" \
    "$ROOT/user/ggml_base_test.c" \
    "$ROOT/user/gguf_infer.c" "$ROOT/user/infer_core.c" "$ROOT/user/ggml_core.c" \
    "$ROOT/third_party/ggml/src/ggml-quants.c" \
    "$ROOT/third_party/ggml/src/ggml-cpu/quants.c" \
    "$ROOT/user/ggml_upstream_glue.c" "$ROOT/user/ggml_upstream_test.c" \
    "$ROOT/user/ggml_vecdot_test.c" "$ROOT/user/ggml_vecdot_tables.c" \
    "$ROOT/user/quant_infer.c" "$ROOT/user/step_infer.c" \
    "$ROOT/user/transformer_infer.c" \
    "$ROOT/user/llama_infer.c" \
    "$ROOT/user/demand_probe.c" \
    "$ROOT/user/gguf_loader.c" "$ROOT/user/llama_generic.c" \
    "$ROOT/user/bpe_tokenizer.c" \
    "$ROOT/user/thread_probe.c" "$ROOT/user/pagecache_probe.c" \
    "$ROOT/user/simd_variants.c" \
    "$ROOT/user/llama_cli.c" "$TMP/mini_std_p27.o" "$TMP/mini_std_p28.o" \
    "$ROOT/user/quant_llama.c"

echo "==> verify ELF64 / x86-64 / ET_EXEC / load base / entry / symbols"
for f in "$OUT/hello.elf" "$OUT/hello_cpp.elf" "$OUT/mini_std.elf" \
         "$OUT/mini_std_p27.elf" "$OUT/shell.elf" "$OUT/gguf_infer.elf" \
         "$OUT/upstream_sampler.elf"; do
    file "$f"
    readelf -h "$f" | grep -E 'Type:|Machine:|Entry point'
    readelf -h "$f" > "$TMP/ehdr"; readelf -l "$f" > "$TMP/phdr"; nm "$f" > "$TMP/syms"
    grep -q 'Type:.*EXEC' "$TMP/ehdr"       || { echo "not ET_EXEC: $f"; exit 1; }
    grep -q 'Machine:.*X86-64' "$TMP/ehdr"  || { echo "not x86-64: $f"; exit 1; }
    grep -q '0x0000000000400000' "$TMP/phdr" || { echo "bad load base: $f"; exit 1; }
    ! grep -q 'INTERP' "$TMP/phdr"          || { echo "unexpected PT_INTERP: $f"; exit 1; }
    grep -q ' T _start' "$TMP/syms"         || { echo "no _start: $f"; exit 1; }
    grep -q ' T main' "$TMP/syms"           || { echo "no main: $f"; exit 1; }
    [[ -z "$(nm -u "$f")" ]]               || { echo "undefined symbols: $f"; nm -u "$f"; exit 1; }
    echo "PASS: $(basename "$f")"
done

# P29：确认未修改上游 llama-sampler.cpp 的真实 API 确实编进独立 ELF
nm "$OUT/upstream_sampler.elf" > "$TMP/p29syms"
for sym in llama_sampler_chain_init llama_sampler_chain_add \
           llama_sampler_init_temp llama_sampler_init_top_k \
           llama_sampler_init_dist llama_sampler_init_greedy \
           llama_sampler_apply llama_sampler_free ai_upstream_sampler_probe; do
    grep -q " T $sym" "$TMP/p29syms" || { echo "P29: upstream sampler symbol missing: $sym"; exit 1; }
done
echo "P29: upstream llama-sampler.cpp API symbols present in upstream_sampler.elf"

echo "==> cross target declaration (full toolchain build is manual)"
tools/build-cross.sh --check
echo "==> AI OS userland ELF check PASSED"
