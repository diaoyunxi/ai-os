#!/usr/bin/env bash
# 把 AI OS 用户态头 + crt0 + stub libc 安装到交叉工具链的 sysroot。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TARGET=x86_64-ai-elf
PREFIX="${AI_PREFIX:-$ROOT/build/cross/prefix}"
SYSROOT="${AI_SYSROOT:-$ROOT/build/cross/sysroot}"
CC="${AI_CC:-$PREFIX/bin/$TARGET-gcc}"
AR="${AI_AR:-$PREFIX/bin/$TARGET-ar}"

CFLAGS="-O2 -std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -mno-red-zone -Wall -Wextra"

echo "==> install AI OS sysroot headers -> $SYSROOT/usr/include"
mkdir -p "$SYSROOT/usr/include/ai" "$SYSROOT/usr/include/cxx" "$SYSROOT/usr/lib"
cp -r "$ROOT/toolchain/sysroot/include/." "$SYSROOT/usr/include/"
cp "$ROOT/include/ai/syscall.h" "$SYSROOT/usr/include/ai/syscall.h"
cp -r "$ROOT/toolchain/sysroot/include/cxx/." "$SYSROOT/usr/include/cxx/"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
echo "==> cross-compile crt0.o / libc.a with $CC"
"$CC" $CFLAGS -I"$SYSROOT/usr/include" -c "$ROOT/toolchain/sysroot/src/crt0.S" -o "$TMP/crt0.o"
"$CC" $CFLAGS -I"$SYSROOT/usr/include" -c "$ROOT/toolchain/sysroot/src/libc.c" -o "$TMP/libc.o"
cp "$TMP/crt0.o" "$SYSROOT/usr/lib/crt0.o"
"$CC" $CFLAGS -I"$SYSROOT/usr/include" -c "$ROOT/toolchain/sysroot/src/libm.c" -o "$TMP/libm.o"
"$AR" rcs "$SYSROOT/usr/lib/libc.a" "$TMP/libc.o"
"$AR" rcs "$SYSROOT/usr/lib/libm.a" "$TMP/libm.o"   # ggml 标量后端所需单精度 libm

echo "==> cross-compile mini-std C++ ABI -> libai_cxx.a"
"$CC" $CFLAGS -x c++ -std=c++17 -fno-exceptions -fno-rtti \
    -I"$SYSROOT/usr/include" -I"$SYSROOT/usr/include/cxx" \
    -c "$ROOT/toolchain/sysroot/src/cxxabi.cpp" -o "$TMP/cxxabi.o"
"$AR" rcs "$SYSROOT/usr/lib/libai_cxx.a" "$TMP/cxxabi.o"

echo "==> sysroot ready: $SYSROOT"
