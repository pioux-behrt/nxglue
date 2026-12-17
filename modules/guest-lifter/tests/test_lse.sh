#!/bin/sh
# tests/test_lse.sh (X5): lifted code built with the support-floor flags
# (tools/gamebuild/cpuprobe.h CP_FLOOR_A64_CFLAGS = mk GUESTLIFTER_GENARCH; a probed build adds features on top) has
# every atomic inline (LSE): no __aarch64_* outline-atomics helper call. The generic -march=armv8-a build must still
# call them (the check sees what it looks for). clang with the aarch64 target; zig cc too when it is on PATH.
# SPDX-License-Identifier: MIT
set -e
cd "$(dirname "$0")/.."
FLOOR=$(sed -n 's/^#define CP_FLOOR_A64_CFLAGS "\(.*\)"$/\1/p' tools/gamebuild/cpuprobe.h)
ZFLOOR=$(sed -n 's/^#define CP_FLOOR_A64_ZIGFLAGS "\(.*\)"$/\1/p' tools/gamebuild/cpuprobe.h)
[ -n "$FLOOR" ] || { echo "test_lse: FAIL no CP_FLOOR_A64_CFLAGS in cpuprobe.h"; exit 1; }
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
NM=$(command -v llvm-nm || command -v nm)
helpers() { "$NM" -u "$1" | grep -c '__aarch64_\(cas\|swp\|ldadd\|ldclr\|ldeor\|ldset\)' || true; }
fail=0
check() {  # <name> <want: 0 none | some> <compiler words...>
    n=$1 want=$2; shift 2
    "$@" -O1 -std=gnu11 -Iinclude/guestlifter -c tests/t_lse.c -o "$out/$n.o"
    h=$(helpers "$out/$n.o")
    if [ "$want" = 0 ] && [ "$h" != 0 ]; then echo "test_lse: FAIL $n: $h outline-atomics helper call(s)"; "$NM" -u "$out/$n.o" | grep __aarch64_; fail=1
    elif [ "$want" = some ] && [ "$h" = 0 ]; then echo "test_lse: FAIL $n: the generic build has no helper calls (the check is blind)"; fail=1
    else echo "test_lse: ok $n ($h helper calls)"; fi
}
check clang-floor 0 clang --target=aarch64-linux-gnu $FLOOR
check clang-generic some clang --target=aarch64-linux-gnu -march=armv8-a -moutline-atomics
if command -v zig >/dev/null 2>&1 && [ -n "$ZFLOOR" ]; then
    check zig-floor 0 zig cc -target aarch64-linux-gnu $ZFLOOR
fi
exit $fail
