#!/usr/bin/env bash
# ==========================================================================
# 构建「交叉编译到 AI OS」的工具链：
#   binutils (x86_64-ai-elf-as/ld/objcopy/...)  +
#   gcc / g++ --enable-languages=c,c++ + libgcc +
#   AI OS sysroot（用户态头 / crt0 / stub libc）
#
# 产物：build/cross/prefix/bin/x86_64-ai-elf-{gcc,g++,ld,as,ar,...}
#      build/cross/sysroot/{usr/include,usr/lib}
#
# 用法： tools/build-cross.sh            # 真实构建（CI 中执行）
#        tools/build-cross.sh --check    # 只打印步骤与源码 URL，不下载
# ==========================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TARGET=x86_64-ai-elf
BUILD="${AI_CROSS_BUILD:-$ROOT/build/cross}"
PREFIX="$BUILD/prefix"
SYSROOT="$BUILD/sysroot"
SRC="$BUILD/src"
JOBS="${JOBS:-$(nproc)}"

BINUTILS_VERSION="${BINUTILS_VERSION:-2.43.1}"
GCC_VERSION="${GCC_VERSION:-14.2.0}"
BINUTILS_URL="https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS_VERSION}.tar.xz"
BINUTILS_URL_ALT="https://mirrors.kernel.org/gnu/binutils/binutils-${BINUTILS_VERSION}.tar.xz"
GCC_URL="https://ftp.gnu.org/gnu/gcc/gcc-${GCC_VERSION}/gcc-${GCC_VERSION}.tar.xz"
GCC_URL_ALT="https://mirrors.kernel.org/gnu/gcc/gcc-${GCC_VERSION}/gcc-${GCC_VERSION}.tar.xz"

CHECK=0
[[ "${1:-}" == "--check" ]] && CHECK=1

step() { echo; echo "==================== $* ===================="; }

if (( CHECK )); then
    echo "target      : $TARGET"
    echo "prefix      : $PREFIX"
    echo "sysroot     : $SYSROOT"
    echo "binutils    : $BINUTILS_URL (alt: $BINUTILS_URL_ALT)"
    echo "gcc (c,c++) : $GCC_URL (alt: $GCC_URL_ALT)"
    echo "sysroot src : toolchain/sysroot/{include,src}"
    echo "verify      : make cross-user  (user/hello.c + user/hello.cpp)"
    exit 0
fi

mkdir -p "$SRC" "$PREFIX" "$SYSROOT/usr/include" "$SYSROOT/usr/lib"
export PATH="$PREFIX/bin:$PATH"

fetch() {                       # fetch <output> <url> [url...]
    local out="$1"; shift
    if [[ -f "$out" ]]; then echo "cached: $out"; return; fi
    for url in "$@"; do
        echo "download: $url"
        if curl -fsSL --retry 3 "$url" -o "$out"; then return; fi
        rm -f "$out"
    done
    echo "all mirrors failed for $out" >&2; exit 1
}

# ---- 1. binutils ----------------------------------------------------------
if [[ ! -x "$PREFIX/bin/$TARGET-ld" ]]; then
    step "binutils $BINUTILS_VERSION -> $TARGET"
    fetch "$SRC/binutils-${BINUTILS_VERSION}.tar.xz" "$BINUTILS_URL" "$BINUTILS_URL_ALT"
    tar -xf "$SRC/binutils-${BINUTILS_VERSION}.tar.xz" -C "$SRC"
    mkdir -p "$BUILD/obj-binutils"; cd "$BUILD/obj-binutils"
    "$SRC/binutils-${BINUTILS_VERSION}/configure" \
        --target="$TARGET" --prefix="$PREFIX" --with-sysroot="$SYSROOT" \
        --disable-nls --disable-werror --disable-gdb --disable-sim \
        --disable-readline --enable-lto
    make -j"$JOBS"
    make install
    cd "$ROOT"
else
    echo "binutils already installed"
fi

# ---- 2. sysroot 头文件（gcc 的 libgcc / libstdc++ 配置需要） --------------
step "AI OS sysroot headers"
mkdir -p "$SYSROOT/usr/include/ai"
cp -r "$ROOT/toolchain/sysroot/include/." "$SYSROOT/usr/include/"
cp "$ROOT/include/ai/syscall.h" "$SYSROOT/usr/include/ai/syscall.h"

# ---- 3. gcc + g++ + libgcc ------------------------------------------------
if [[ ! -x "$PREFIX/bin/$TARGET-gcc" ]]; then
    step "gcc $GCC_VERSION (c, c++) -> $TARGET"
    fetch "$SRC/gcc-${GCC_VERSION}.tar.xz" "$GCC_URL" "$GCC_URL_ALT"
    tar -xf "$SRC/gcc-${GCC_VERSION}.tar.xz" -C "$SRC"
    mkdir -p "$BUILD/obj-gcc"; cd "$BUILD/obj-gcc"
    "$SRC/gcc-${GCC_VERSION}/configure" \
        --target="$TARGET" --prefix="$PREFIX" --with-sysroot="$SYSROOT" \
        --enable-languages=c,c++ --with-newlib --without-headers \
        --disable-nls --disable-werror --disable-shared --disable-threads \
        --disable-libssp --disable-libgomp --disable-libquadmath \
        --disable-libatomic --disable-libvtv --disable-libsanitizer \
        --disable-multilib --enable-checking=release
    make -j"$JOBS" all-gcc
    make install-gcc
    make -j"$JOBS" all-target-libgcc
    make install-target-libgcc
    cd "$ROOT"
else
    echo "gcc/g++ already installed"
fi

# ---- 4. stub libc / crt0（用刚造好的交叉编译器编译） ----------------------
step "AI OS stub libc + crt0"
bash "$ROOT/toolchain/sysroot/build-sysroot.sh"

# ---- 5. libstdc++（可选：AI OS libc 补齐前尽力而为） ----------------------
if [[ -d "$BUILD/obj-gcc" && ! -f "$PREFIX/$TARGET/lib/libstdc++.a" ]]; then
    step "target libstdc++-v3 (best effort)"
    set +e
    cd "$BUILD/obj-gcc"
    make -j"$JOBS" all-target-libstdc++-v3 >"$BUILD/libstdcxx.log" 2>&1
    rc=$?
    make install-target-libstdc++-v3 >>"$BUILD/libstdcxx.log" 2>&1 || true
    cd "$ROOT"
    set -e
    if (( rc != 0 )); then
        echo "libstdc++ not built (stub libc lacks hosted features);"
        echo "g++ still usable with -nostdinc++ / freestanding code. See $BUILD/libstdcxx.log"
    fi
fi

# ---- 6. 冒烟验证：交叉编译 C / C++ 用户程序 -------------------------------
step "verify: compile user programs for $TARGET"
make -C "$ROOT" cross-user
file "$ROOT/build/user/hello.elf" "$ROOT/build/user/hello_cpp.elf"
"$PREFIX/bin/$TARGET-readelf" -h "$ROOT/build/user/hello.elf" | grep -E 'Type:|Machine:'
echo "==> cross toolchain ready: $PREFIX/bin/$TARGET-{gcc,g++,ld,as,ar}"
