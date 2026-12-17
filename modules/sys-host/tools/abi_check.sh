#!/bin/sh
# make abi-check: include/syshost.h must
#  - compile as C11 and C++17 with gcc / g++ and clang / clang++ (those found), -Wall -Wextra -Wpedantic -Werror,
#    with the layout asserts of tests/abi/layout_lp64.h (every field of every public struct);
#  - compile for a 32-bit target (arm-linux-gnueabihf-gcc, if installed) against tests/abi/layout_ilp32.h;
#  - with clang, syntax-check for x86_64-pc-windows-msvc (LLP64), arm64-apple-macos and aarch64-linux-android,
#    freestanding (clang's own stddef.h / stdint.h only), against layout_lp64.h;
#  - match the committed layout files: they are regenerated into a temp dir and must be identical;
#  - with ABI_BASE=<git rev>: refuse layout changes since ABI_BASE unless NXGLUE_ABI (include/nxglue_abi.h, S2L F2) changed too.
# Compilers that are absent are skipped with a message; at least one must run. SPDX-License-Identifier: MIT
set -u
FLAGS="-Wall -Wextra -Wpedantic -Werror -Iinclude -Itests/abi"
fail=0; ran=0
find_tool() { command -v "$1" 2>/dev/null || { [ -x "/usr/lib/llvm-18/bin/$1" ] && echo "/usr/lib/llvm-18/bin/$1"; } || true; }
for pair in gcc:g++ clang:clang++; do
    cc=$(find_tool "${pair%%:*}"); cxx=$(find_tool "${pair##*:}")
    if [ -z "$cc" ] || [ -z "$cxx" ]; then echo "abi-check: ${pair%%:*} / ${pair##*:} not found, skipped"; continue; fi
    ran=1; f0=$fail
    $cc -std=c11 $FLAGS -c tests/abi/abi_check.c -o /dev/null || fail=1
    $cxx -x c++ -std=c++17 $FLAGS -c tests/abi/abi_check.c -o /dev/null || fail=1
    [ $fail = $f0 ] && echo "abi-check: $cc / $cxx ok (LP64 layout; C11 and C++17)"
done
arm=$(find_tool arm-linux-gnueabihf-gcc)
if [ -n "$arm" ]; then
    $arm -std=c11 $FLAGS -DHH_ILP32 -c tests/abi/abi_check.c -o /dev/null && echo "abi-check: $arm ok (ILP32 layout)" || fail=1
else echo "abi-check: arm-linux-gnueabihf-gcc not found, ILP32 skipped"; fi
clang=$(find_tool clang)
if [ -n "$clang" ]; then
    res=$($clang -print-resource-dir)
    for tgt in x86_64-pc-windows-msvc arm64-apple-macos aarch64-linux-android; do
        for lang in "-std=c11" "-x c++ -std=c++17"; do
            $clang --target=$tgt $lang -ffreestanding -nostdinc -isystem "$res/include" $FLAGS -fsyntax-only tests/abi/abi_check.c ||
                { echo "abi-check: $tgt ($lang) failed"; fail=1; }
        done
    done
    [ $fail = 0 ] && echo "abi-check: clang syntax ok for windows-msvc, macos, android (C11 and C++17)"
fi
# the committed layout files are current
tmp=$(mktemp -d)
gcc=$(find_tool gcc)
if [ -n "$gcc" ]; then
    python3 tools/gen_abi_layout.py "$gcc" nm "$tmp/layout_lp64.h" && cmp -s "$tmp/layout_lp64.h" tests/abi/layout_lp64.h ||
        { echo "abi-check: tests/abi/layout_lp64.h is stale (make abi-layout, and step NXGLUE_ABI on a real break)"; diff "$tmp/layout_lp64.h" tests/abi/layout_lp64.h | head -10; fail=1; }
fi
armnm=$(find_tool arm-linux-gnueabihf-nm)
if [ -n "$arm" ] && [ -n "$armnm" ]; then
    python3 tools/gen_abi_layout.py "$arm" "$armnm" "$tmp/layout_ilp32.h" && cmp -s "$tmp/layout_ilp32.h" tests/abi/layout_ilp32.h ||
        { echo "abi-check: tests/abi/layout_ilp32.h is stale (make abi-layout)"; diff "$tmp/layout_ilp32.h" tests/abi/layout_ilp32.h | head -10; fail=1; }
fi
rm -rf "$tmp"
if [ -n "${ABI_BASE:-}" ]; then
    abi_of() { sed -nE 's/^#define NXGLUE_ABI ([0-9]+).*/\1/p'; }
    old=$(git show "$ABI_BASE:include/nxglue_abi.h" 2>/dev/null | abi_of); new=$(abi_of < include/nxglue_abi.h)
    if ! git diff --quiet "$ABI_BASE" -- tests/abi/layout_lp64.h tests/abi/layout_ilp32.h && [ "$old" = "$new" ]; then
        echo "abi-check: a public layout changed since $ABI_BASE but NXGLUE_ABI is still $new"; fail=1
    else echo "abi-check: ABI_BASE $ABI_BASE: layouts unchanged or NXGLUE_ABI stepped ($old -> $new)"; fi
fi
[ $ran = 1 ] || { echo "abi-check: no compiler found"; exit 1; }
[ $fail = 0 ] && echo "abi-check: ok"
exit $fail
