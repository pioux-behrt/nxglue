#!/bin/sh
# tests/fpcr/test_fpcr.sh [quick]: the inline FPCR.FZ / host rounding-mode paths of the portable FP lowering
# (include/guestlifter/simd.h, simd_fp.h) against the reference slow path: t_fpcr.c, host build at the generated
# code's flags (-O1, x86-64-v3 floor) and at -O2, then AArch64 (qemu-aarch64 + the cross sysroot when present,
# else compile only). t_fpcr_rx.c: relaxed FZ (the host flush-to-zero follows FPCR.FZ; exact paths unchanged under
# it, relaxed functions flush). "quick" (make check, the gate's G0) uses fewer cases. SPDX-License-Identifier: MIT
set -e
cd "$(dirname "$0")"
n=40000
if [ "${1:-}" = quick ]; then n=4000; fi
CC=${CC:-clang}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
W="-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing -I../../include -I../../include/guestlifter"
case $(uname -m) in
x86_64) HOST="-march=x86-64-v3 -mfma" ;;
aarch64) HOST="-march=armv8.2-a" ;;
*) HOST= ;;
esac
for opt in -O1 -O2; do
    for t in t_fpcr t_fpcr_rx; do
        $CC $W $opt $HOST -o "$out/$t$opt" $t.c -lm
        "$out/$t$opt" $n || { echo "test_fpcr: FAIL $t host $opt"; exit 1; }
    done
done
echo "test_fpcr: ok host $(uname -m) -O1 -O2"
if [ "$(uname -m)" = x86_64 ]; then
    if command -v qemu-aarch64 >/dev/null 2>&1 && [ -d /usr/aarch64-linux-gnu/lib ]; then
        for t in t_fpcr t_fpcr_rx; do
            $CC --target=aarch64-linux-gnu $W -O1 -march=armv8.2-a -static \
                -fuse-ld=lld -o "$out/${t}_a64" $t.c -lm
            qemu-aarch64 "$out/${t}_a64" $((n / 4)) || { echo "test_fpcr: FAIL $t aarch64 (qemu)"; exit 1; }
        done
        echo "test_fpcr: ok aarch64 (qemu)"
    else
        $CC --target=aarch64-linux-gnu $W -O1 -march=armv8.2-a -fsyntax-only t_fpcr.c
        $CC --target=aarch64-linux-gnu $W -O1 -march=armv8.2-a -fsyntax-only t_fpcr_rx.c
        echo "test_fpcr: ok aarch64 compile only (no qemu-aarch64 / sysroot: run on an arm64 host)"
    fi
fi
