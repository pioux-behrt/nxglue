#!/usr/bin/env bash
# tools/gamebuild/xos.sh: gamebuild's cross-OS compile row (G0 xos-win; windows-android plan P3). gamebuild + its OS file
# (gbos_win.c / gbos_posix.c) compile and link, warnings as errors, for x86_64-windows-gnu, aarch64-windows-gnu and
# aarch64-linux-android (NDK sysroot of plan A1; no sysroot = SKIP for that target, never PASS). Nothing runs on the target.
#   xos.sh [--zig <zig>] [--android-sysroot <dir>]    (defaults: the tree's pinned zig, ~/nxglue-deps/android/sysroot-r30)
# Last line "gamebuild-xos: PASS|FAIL ..."; exit 0 PASS, 1 FAIL, 2 usage. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")" && pwd)
ver=$(sed -n 's/^NXGLUE_ZIG_VERSION := //p' "$here/../../../../shared/toolchain.mk")
zig=${NXGLUE_ZIG:-$HOME/nxglue-deps/zig/$ver/$(uname -m)-linux/zig}
sysroot=$HOME/nxglue-deps/android/sysroot-r30
while [ $# -gt 0 ]; do case $1 in
  --zig) zig=$2; shift 2;; --android-sysroot) sysroot=$2; shift 2;;
  *) echo "usage: xos.sh [--zig z] [--android-sysroot d]"; exit 2;; esac; done
[ -x "$zig" ] || { echo "gamebuild-xos: FAIL no zig at $zig"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/gbxos.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
export ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-$HOME/.cache/zig}
F=(-O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-format-truncation -std=c11)
fail=0 skip=0 ok=0
one() {   # <target> <os file> [extra flags...]
  local t=$1 os=$2; shift 2
  if "$zig" cc -target "$t" "$@" "${F[@]}" -o "$work/gb-$t" "$here/gamebuild.c" "$here/gbos_$os.c" > "$work/$t.log" 2>&1; then
    echo "ok   $t"; ok=$((ok + 1))
  else echo "FAIL $t"; sed 's/^/     /' "$work/$t.log" | head -20; fail=$((fail + 1)); fi
}
one x86_64-windows-gnu win
one aarch64-windows-gnu win
if [ -f "$sysroot/libc-aarch64.txt" ]; then
  sed "s|=usr/|=$sysroot/usr/|" "$sysroot/libc-aarch64.txt" > "$work/libc-and.txt"
  ZIG_LIBC=$work/libc-and.txt one aarch64-linux-android.30 posix -dynamic
else echo "SKIP aarch64-linux-android (no NDK sysroot at $sysroot)"; skip=1; fi
r=PASS; [ $fail = 0 ] || r=FAIL
echo "gamebuild-xos: $r ok=$ok fail=$fail skip=$skip"
[ $fail = 0 ]
