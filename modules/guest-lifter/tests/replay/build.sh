#!/bin/sh
# tests/replay/build.sh: builds the replay harness (nvl_replay.c; README.md).
#   build.sh <out> [STUBS=<file.c>...]   NVL_ARCH=aarch64|x86_64 (default: uname -m), CC (default clang; a cross build passes
#                                        e.g. CC="<zig-cc wrapper> <zig> cc -target aarch64-linux-gnu.2.35")
#   build.sh --check                     compile + link for the host in a temporary directory and run it without
#                                        arguments (usage, rc 2): the dispatch sections below must still exist and build
# The L arm's dispatch is the runtime's own code: build.sh takes rt/dispatch_impl.h's lookup (dispatch_lookup_ent,
# dispatch_lookup) and everything from "// Indirect calls and jumps" to "// ---- inline cache (end)" (table init,
# HLE call, dispatch_miss, rt_dispatch, ic_resolve, the inline cache) into rt_dispatch.inc. A missing anchor fails.
# STUBS: the game library's imports the harness does not define (a port's instruction-patch hooks, HLE functions it
# imports by name) - a local file per port, next to the captures, never in this tree.
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")" && pwd)
gl=$(cd "$here/../.." && pwd)
H=$gl/include/guestlifter/rt/dispatch_impl.h
check=0
if [ "${1:-}" = --check ]; then check=1; shift; t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; out=$t/nvl_replay
else out=${1:?usage: build.sh <out> [STUBS=file.c...] | --check}; shift; t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; fi
stubs=
for a in "$@"; do case $a in STUBS=*) stubs="$stubs ${a#STUBS=}" ;; *) echo "build.sh: unknown argument $a" >&2; exit 2 ;; esac; done
arch=${NVL_ARCH:-$(uname -m)}
CC=${CC:-clang}
fail() { echo "replay build: FAIL ($*)"; exit 1; }
sed -n '/^static const GlIcEnt \*dispatch_lookup_ent(uint64_t addr) {$/,/^\/\/ An override.s entry/p' "$H" > "$t/a.inc"
sed -n '/^\/\/ Indirect calls and jumps/,/^\/\/ ---- inline cache (end)/p' "$H" > "$t/b.inc"
grep -q '^GuestFn dispatch_lookup(uint64_t addr) {' "$t/a.inc" || fail "no dispatch_lookup_ent .. dispatch_lookup section in $H"
for f in '^void rt_dispatch(Cpu \*c) {' '^void rt_hle_call(Cpu \*c, uint32_t slot) {' '^const GlIcEnt \*rt_ic_miss(' '^static void dispatch_table_init(void) {'; do
    grep -q "$f" "$t/b.inc" || fail "no '$f' between '// Indirect calls and jumps' and '// ---- inline cache (end)' in $H"
done
cat "$t/a.inc" "$t/b.inc" > "$t/rt_dispatch.inc"
inc="-I $t -I $here -I $gl/include/guestlifter"
case $arch in
aarch64|arm64)
    printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "nce_impl.h"\n' > "$t/nce_rt.c"
    # shellcheck disable=SC2086
    $CC -O2 -Wall -Wno-unused-function $inc -I "$gl/include/guestlifter/rt/nce" -o "$out" "$here/nvl_replay.c" "$t/nce_rt.c" \
        "$gl/src/nce/nce_a64.S" "$here/nvl_direct.S" $stubs -rdynamic -ldl || fail "compile ($arch)" ;;
x86_64|amd64)
    # shellcheck disable=SC2086
    $CC -O2 -Wall -Wno-unused-function $inc -o "$out" "$here/nvl_replay.c" $stubs -rdynamic -ldl || fail "compile ($arch)" ;;
*) fail "NVL_ARCH $arch: aarch64 or x86_64" ;;
esac
if [ $check = 1 ]; then
    rc=0; "$out" >/dev/null 2>&1 || rc=$?
    [ $rc = 2 ] || fail "the built harness ran with rc $rc, not the usage rc 2"
    echo "replay build: PASS ($arch, dispatch sections of rt/dispatch_impl.h)"
else
    echo "replay build: $out ($arch)"
fi
