#!/bin/sh
# tests/test_crypto_flags.sh (cpumap-use 11-27): the guest crypto/CRC helpers give the same bytes with the CPU's crypto
# features off and on. Arms: x86-64-v3 (no AES-NI/SHA-NI) vs v4 -maes -msha -mpclmul (native, if this CPU runs it);
# aarch64 generic (no +aes/+sha2/+crc) vs +lse+crc+rdm+dotprod+fp16+aes+sha2 tune cortex-a76 (native or qemu-aarch64).
# A probe without aes/sha2 picks the first form of each pair, so equal outputs = the no-feature build is the same code
# result as the feature build. SPDX-License-Identifier: MIT
set -u
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(dirname "$HERE"); W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
INC="-I$ROOT/include/guestlifter"; CF="-O1 -fno-strict-aliasing -w"; fail=0; outs=
arm() {  # arm <name> <runner or -> <cc args...>
  n=$1; r=$2; shift 2
  if ! "$@" $CF $INC -o "$W/$n" "$HERE/crypto_flags.c" -lm 2> "$W/$n.cc"; then echo "FAIL $n: compile ($(head -1 "$W/$n.cc"))"; fail=1; return; fi
  if [ "$r" = - ]; then o=$("$W/$n"); else o=$($r "$W/$n"); fi || { echo "FAIL $n: run"; fail=1; return; }
  echo "ok   $n: $o"; outs="$outs $o"
}
case $(uname -m) in aarch64) AR=-;; *) AR=$(command -v qemu-aarch64 || echo none);; esac
case $(uname -m) in x86_64) XR=-;; *) XR=none;; esac
[ "$XR" != none ] && arm x86-v3 - clang --target=x86_64-linux-gnu -march=x86-64-v3
[ "$XR" != none ] && grep -q avx512vl /proc/cpuinfo && grep -q " aes" /proc/cpuinfo && arm x86-v4-aes-sha - clang --target=x86_64-linux-gnu -march=x86-64-v4 -maes -msha -mpclmul -mtune=znver4
[ "$XR" != none ] && ! grep -q avx512vl /proc/cpuinfo && grep -q " aes" /proc/cpuinfo && arm x86-v3-aes - clang --target=x86_64-linux-gnu -march=x86-64-v3 -maes -mpclmul
if [ "$AR" != none ]; then
  arm a64-generic "$AR" clang --target=aarch64-linux-gnu -mcpu=generic -static -fuse-ld=lld
  arm a64-crypto "$AR" clang --target=aarch64-linux-gnu -march=armv8-a+lse+crc+rdm+dotprod+fp16+aes+sha2 -mtune=cortex-a76 -static -fuse-ld=lld
fi
n=$(echo $outs | tr ' ' '\n' | grep -v crypto_flags | sort -u | wc -l)
[ "$n" = 1 ] || { echo "FAIL crypto helpers differ between feature-off and feature-on builds:$outs"; fail=1; }
[ $fail = 0 ] && echo "test_crypto_flags: all passed" || echo "test_crypto_flags: FAILED"
exit $fail
