#!/usr/bin/env bash
# ==========================================================================
# 主 CI 使用的「CPython 交叉编译到 AI OS」确定性链路检查（秒级）。
#
# 1) 校验 toolchain/config.site 的交叉编译缓存值（AC_RUN_IFELSE 结果）
# 2) 打印 tools/build-cpython.sh --check 声明的目标/编译器/sysroot/版本
# 3) 真实编译 CPython 核心 C 代码风格的 ABI 探针到 AI OS 用户态 ELF，
#    校验 ELF64/x86-64/ET_EXEC/0x400000/无未定义符号
# 4) 产出 AI OS 目标 ABI 宏头与诊断日志，供 artifact 上传
#
# 完整 CPython configure + libpython + python 构建（best effort）保留在
# tools/build-cpython.sh 与 .github/workflows/cross-full.yml（手动触发）。
# ==========================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/build/cpython"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$OUT"

FLAGS=(-O2 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector
       -mno-red-zone -static -nostartfiles -nodefaultlibs
       -T "$ROOT/toolchain/linker/user.ld" -Wl,--build-id=none)
INC=(-I "$ROOT/toolchain/sysroot/include" -I "$ROOT/include" -I "$ROOT/tools")

echo "==> cross config.site checks"
SITE="$ROOT/toolchain/config.site"
for key in ac_cv_func_fork=no ac_cv_func_mmap=no ac_cv_func_dlopen=no \
           ac_cv_func_gettimeofday=yes ac_cv_func_stat=yes; do
    grep -q "^${key}$" "$SITE" || { echo "config.site missing/changed: $key"; exit 1; }
    echo "  PASS: $key"
done
count=$(grep -c '^ac_cv_' "$SITE")
echo "  config.site: $count autoconf cache entries"

echo "==> full CPython cross build declaration"
"$ROOT/tools/build-cpython.sh" --check | tee "$OUT/cross-plan.log"

echo "==> compile CPython-core-style C code for the AI OS target"
gcc -std=gnu11 "${FLAGS[@]}" "${INC[@]}" \
    -c "$ROOT/toolchain/sysroot/src/libc.c" -o "$TMP/libc.o"
gcc -std=gnu11 "${FLAGS[@]}" "${INC[@]}" \
    -c "$ROOT/toolchain/sysroot/src/crt0.S" -o "$TMP/crt0.o"
gcc -std=gnu11 "${FLAGS[@]}" "${INC[@]}" \
    "$ROOT/tools/cpython_probe.c" "$TMP/crt0.o" "$TMP/libc.o" \
    -o "$OUT/python_core_probe.aielf"

ELF="$OUT/python_core_probe.aielf"
file "$ELF"
readelf -h "$ELF" | grep -E 'Type:|Machine:|Entry point'
readelf -h "$ELF" > "$TMP/ehdr"; readelf -l "$ELF" > "$TMP/phdr"; nm "$ELF" > "$TMP/syms"
grep -q 'Type:.*EXEC' "$TMP/ehdr"        || { echo "not ET_EXEC"; exit 1; }
grep -q 'Machine:.*X86-64' "$TMP/ehdr"   || { echo "not x86-64"; exit 1; }
grep -q '0x0000000000400000' "$TMP/phdr" || { echo "bad load base"; exit 1; }
! grep -q 'INTERP' "$TMP/phdr"           || { echo "unexpected PT_INTERP"; exit 1; }
grep -q ' T main' "$TMP/syms"            || { echo "no main"; exit 1; }
[[ -z "$(nm -u "$ELF")" ]] || { echo "undefined symbols"; nm -u "$ELF"; exit 1; }

cat > "$OUT/pyconfig_ai_target.h" <<'EOF'
/* AI OS target ABI facts (verified by tools/ci-cpython-check.sh).
 * This is NOT CPython's autoconf-generated pyconfig.h; the full configure
 * result is produced by tools/build-cpython.sh in the manual workflow. */
#define AI_OS_TARGET        "x86_64-ai-elf"
#define SIZEOF_VOID_P       8
#define SIZEOF_PY_SSIZE_T   8
#define HAVE_LONG_LONG      1
#define HAVE_FORK           0
#define HAVE_MMAP           0
#define HAVE_DLOPEN         0
#define HAVE_THREADS        0
#define HAVE_GETTIMEOFDAY   1
EOF

echo "==> CPython AI OS target ABI check PASSED"
