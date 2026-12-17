#!/bin/sh
# tests/oracle/test_idiff_harness.sh [cc]: the oracle insn layer's harness (tests/oracle/idiff_harness.c) compiles in
# every form tests/oracle/idiff.py builds it (a64 x86 + aarch64 with -DIDIFF_SIMD_C, a64 aarch64 asm form, a32 x86 +
# aarch64), object only (the bodies file comes from the lifters at run time). make check runs it: a runtime / CPU
# header change that breaks the harness fails here, not first in a gate's ORACLE tier. SPDX-License-Identifier: MIT
CC=${1:-clang}
cd "$(dirname "$0")/../.." || exit 2
command -v "$CC" > /dev/null || { echo "test_idiff_harness: SKIP (no $CC)"; exit 0; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
INC=include/guestlifter
F="-std=gnu11 -O1 -ffp-contract=off -fno-strict-aliasing -Werror=implicit-function-declaration"
fail=0; n=0
one() { name=$1; shift; n=$((n + 1))
  if ! "$CC" "$@" $F -I $INC -c -o "$T/h.o" tests/oracle/idiff_harness.c > "$T/err" 2>&1; then
    echo "test_idiff_harness: FAIL $name"; head -20 "$T/err"; fail=1; fi; }
one a64-x86-c   --target=x86_64-linux-gnu -DIDIFF_SIMD_C
one a64-arm-c   --target=aarch64-linux-gnu -DIDIFF_SIMD_C
one a64-arm-asm --target=aarch64-linux-gnu
one a32-x86     --target=x86_64-linux-gnu -DIDIFF_A32 -I $INC/a32
one a32-arm     --target=aarch64-linux-gnu -DIDIFF_A32 -I $INC/a32
[ $fail = 0 ] && echo "test_idiff_harness: ok ($n forms)"
exit $fail
