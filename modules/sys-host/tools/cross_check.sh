#!/bin/sh
# make cross-check: the OS-specific back-end files compile for the OS they are for, syntax only, with no SDK headers:
#   font_win.c   clang --target=x86_64-pc-windows-msvc and aarch64-pc-windows-msvc, freestanding, tests/crossstub for
#                the two C library headers it uses (it declares the Win32 calls itself);
#   font_mac.c   clang --target=arm64-apple-macos and x86_64-apple-macos, freestanding (declares what it uses);
#   font_posix.c its macOS branch (CoreText hook, ~/Library/Fonts, /System/Library/Fonts), compiled on this host with
#                __APPLE__ defined: this checks the branch, not the macOS headers.
# This is a compile check only: nothing here runs on Windows or macOS (the M1 report says what was run where).
# SPDX-License-Identifier: MIT
set -u
find_tool() { command -v "$1" 2>/dev/null || { [ -x "/usr/lib/llvm-18/bin/$1" ] && echo "/usr/lib/llvm-18/bin/$1"; } || true; }
clang=$(find_tool clang)
[ -n "$clang" ] || { echo "cross-check: clang not found"; exit 1; }
res=$($clang -print-resource-dir)
fail=0
for tgt in x86_64-pc-windows-msvc aarch64-pc-windows-msvc; do
    $clang --target=$tgt -std=c11 -Wall -Wextra -Werror -ffreestanding -nostdinc -isystem "$res/include" -Itests/crossstub -Isrc/back \
        -fsyntax-only src/back/font_win.c || { echo "cross-check: font_win.c failed for $tgt"; fail=1; }
done
for tgt in arm64-apple-macos x86_64-apple-macos; do
    $clang --target=$tgt -std=c11 -Wall -Wextra -Werror -ffreestanding -nostdinc -isystem "$res/include" -Isrc/back \
        -fsyntax-only src/back/font_mac.c || { echo "cross-check: font_mac.c failed for $tgt"; fail=1; }
done
${CC:-cc} -std=c11 -Wall -Wextra -Werror -D__APPLE__ -Isrc/back -I../../shared/plat -fsyntax-only src/back/font_posix.c || { echo "cross-check: font_posix.c (macOS branch) failed"; fail=1; }
# the platform layer (src/plat): windows.c needs real mingw-w64 headers (windows.h, psapi.h): compiled with the tree's zig for
# x86_64-windows-gnu (NXGLUE_WINCC from shared/toolchain.mk, given by make cross-check; skipped with a line when it is not
# given). macos.c needs the macOS SDK (mach/, crt_externs.h): not checked here (no SDK on the build boxes).
plat=""
win=${NXGLUE_WINCC:-}   # "<zig-cc> <zig> cc -target x86_64-windows-gnu ..." (the zig binary is its second word)
[ -n "$win" ] && [ -x "$(echo "$win" | cut -d" " -f2)" ] || win=""
if [ -n "$win" ]; then
    for f in src/plat/windows.c src/plat/common.c; do
        $win -std=c11 -Wall -Wextra -Wpedantic -Werror -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX \
            -Iinclude -Isrc/plat -I../../shared/plat -fsyntax-only "$f" || { echo "cross-check: $f failed for x86_64-windows-gnu"; fail=1; }
    done
    plat=", src/plat windows.c + common.c x86_64-windows-gnu"
else echo "cross-check: no zig for Windows (NXGLUE_WINCC unset or its zig missing): src/plat/windows.c skipped"; fi
echo "cross-check: src/plat/macos.c not checked (no macOS SDK here)"
[ $fail = 0 ] && echo "cross-check: ok (font_win.c x2 Windows targets, font_mac.c x2 macOS targets, font_posix.c macOS branch$plat)"
exit $fail
