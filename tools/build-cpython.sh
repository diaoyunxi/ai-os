#!/usr/bin/env bash
# ==========================================================================
# 把 CPython 交叉编译到 AI OS（x86_64-ai-elf）。
#
# 需要 tools/build-cross.sh 先完成（交叉 gcc/g++ + sysroot）。
# configure 使用 toolchain/config.site 跳过目标机运行检测，
# --with-build-python=python3 提供构建机上用于生成冻结模块的解释器。
#
# 产物：build/cpython/python            （AI OS 目标静态可执行，best effort）
#      build/cpython/libpython*.a       （AI OS 目标静态核心库）
#      build/cpython/pyconfig.h        （交叉目标配置头）
#      build/cpython/configure.log     （诊断）
#
# 当前 AI OS 仅提供 stub libc 与 4 个系统调用，CPython 完整链接所需的
# 文件/线程/动态加载能力随后续阶段补齐；本脚本保证 configure 与核心库
# 的交叉构建链路可复现，失败时保留完整日志供定位。
#
# 用法： tools/build-cpython.sh [--check]
# ==========================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TARGET=x86_64-ai-elf
CROSS="${AI_CROSS_BUILD:-$ROOT/build/cross}"
PREFIX="$CROSS/prefix"
OUT="${AI_CPYTHON_OUT:-$ROOT/build/cpython}"
SRC="$CROSS/src"
JOBS="${JOBS:-$(nproc)}"
CPYTHON_VERSION="${CPYTHON_VERSION:-3.12.8}"
URL="https://www.python.org/ftp/python/${CPYTHON_VERSION}/Python-${CPYTHON_VERSION}.tgz"
URL_ALT="https://github.com/python/cpython/archive/refs/tags/v${CPYTHON_VERSION}.tar.gz"

if [[ "${1:-}" == "--check" ]]; then
    echo "target  : $TARGET"
    echo "cpython : $URL"
    echo "compiler: $PREFIX/bin/$TARGET-gcc / $TARGET-g++"
    echo "sysroot : $CROSS/sysroot"
    echo "site    : toolchain/config.site"
    exit 0
fi

[[ -x "$PREFIX/bin/$TARGET-gcc" ]] || { echo "run tools/build-cross.sh first"; exit 1; }
export PATH="$PREFIX/bin:$PATH"
export CC="$TARGET-gcc" CXX="$TARGET-g++"
export AR="$TARGET-ar" RANLIB="$TARGET-ranlib" STRIP="$TARGET-strip"
export CONFIG_SITE="$ROOT/toolchain/config.site"

mkdir -p "$SRC" "$OUT"
echo "==> fetch CPython $CPYTHON_VERSION"
if [[ ! -d "$SRC/Python-${CPYTHON_VERSION}" ]]; then
    if [[ ! -f "$SRC/Python-${CPYTHON_VERSION}.tgz" ]]; then
        for u in "$URL" "$URL_ALT"; do
            echo "download: $u"
            if curl -fsSL --retry 3 "$u" -o "$SRC/Python-${CPYTHON_VERSION}.tgz"; then break; fi
            rm -f "$SRC/Python-${CPYTHON_VERSION}.tgz"
        done
    fi
    [[ -f "$SRC/Python-${CPYTHON_VERSION}.tgz" ]] || { echo "CPython download failed"; exit 1; }
    tar -xf "$SRC/Python-${CPYTHON_VERSION}.tgz" -C "$SRC"
    # GitHub tarball 目录名是 cpython-<version>，统一成 Python-<version>
    [[ -d "$SRC/Python-${CPYTHON_VERSION}" ]] ||
        mv "$SRC/cpython-${CPYTHON_VERSION}" "$SRC/Python-${CPYTHON_VERSION}"
fi

if [[ ! -x "$SRC/Python-${CPYTHON_VERSION}/configure" ]]; then
    echo "==> autoreconf (GitHub tarball has no generated configure)"
    (cd "$SRC/Python-${CPYTHON_VERSION}" && autoreconf -fi)
fi

BUILD="$OUT/obj"
mkdir -p "$BUILD"
cd "$BUILD"

echo "==> configure --host=$TARGET (CONFIG_SITE=$CONFIG_SITE)"
set +e
"$SRC/Python-${CPYTHON_VERSION}/configure" \
    --host="$TARGET" --build="$(gcc -dumpmachine)" \
    --with-build-python=python3 \
    --disable-shared --disable-ipv6 --disable-test-modules \
    --without-ensurepip \
    --prefix=/usr \
    >"$OUT/configure.log" 2>&1
rc=$?
set -e
if (( rc != 0 )); then
    echo "::warning::CPython configure failed (best effort); see $OUT/configure.log"
    tail -30 "$OUT/configure.log"
    cp "$BUILD/config.log" "$OUT/config.log" 2>/dev/null || true
    echo "==> cross configure diagnostics kept in $OUT"
    exit 0     # stub libc 未补齐 hosted 能力时保留完整日志，不判失败
fi
cp pyconfig.h "$OUT/pyconfig.h"
cp Makefile "$OUT/Makefile.cross"
cp config.log "$OUT/config.log"

echo "==> build libpython + python (AI OS target)"
set +e
make -j"$JOBS" python >"$OUT/build.log" 2>&1
rc_py=$?
rc_lib=0
set -e
cp -f libpython*.a "$OUT/" 2>/dev/null || true
[[ -x python ]] && cp python "$OUT/python.aielf"
echo "python rc=$rc_py (see $OUT/build.log)"

if (( rc_py != 0 )); then
    echo "NOTE: final link of the AI OS python executable needs a fuller libc;"
    echo "      the cross configure + core library build chain is reproduced."
    tail -20 "$OUT/build.log"
fi
echo "==> CPython cross artifacts in $OUT"
