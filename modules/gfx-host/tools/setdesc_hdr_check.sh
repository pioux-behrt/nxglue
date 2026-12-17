#!/bin/sh
# tools/setdesc_hdr_check.sh (make setdesc-hdr-check): settings_desc.h and setdesc_conformance.h (SETDESC_INC, default
# ../../shared/settings: the one copy of the format, framework CONTRACTS.md 5)
# compile as C11 and C++17 with -Wall -Wextra -Werror (the descriptor header also -Wpedantic) for every target
# whose compiler is installed, and settings_desc.h matches the layout pins of tests/setdesc/hdr_check.c:
#   x86_64 gcc / g++ / clang / clang++, aarch64-linux-gnu-gcc / -g++ (LP64), arm-linux-gnueabihf-gcc / -g++ and
#   clang i686 (ILP32), clang x86_64-pc-windows-msvc (LLP64) and arm64-apple-macos (both freestanding, no SDK).
# Two byte-identical copies of the header from two paths are included in one translation unit (the port's case).
# Absent compilers are skipped with a line; at least the host gcc and g++ must run. CONTRACTS 1.20.
# SPDX-License-Identifier: MIT
set -u
SD=${SETDESC_INC:-../../shared/settings}
[ -f "$SD/settings_desc.h" ] && [ -f "$SD/setdesc_conformance.h" ] || { echo "setdesc-hdr-check: no settings_desc.h / setdesc_conformance.h in SETDESC_INC=$SD"; exit 1; }
B=${B:-build}/setdesc-hdr; case $B in /*) ;; *) B=$(pwd)/$B ;; esac
mkdir -p "$B/a" "$B/b"
cp $SD/settings_desc.h "$B/a/settings_desc.h"; cp $SD/settings_desc.h "$B/b/settings_desc.h"
rc=0; ran=0
W="-Wall -Wextra -Werror"
# the header includes nothing but <stddef.h>, <stdint.h> and "nxglue_abi.h" (macros only: NXGLUE_ABI)
bad=$(grep -E '^[[:space:]]*#[[:space:]]*include' $SD/settings_desc.h | grep -vE "<(stddef|stdint)\.h>|\"nxglue_abi\.h\"")
[ -z "$bad" ] || { echo "setdesc-hdr-check: settings_desc.h includes more than stddef.h / stdint.h / nxglue_abi.h: $bad"; rc=1; }
hits=$(grep -nE '^[^/*]*\b(long|bool|_Bool|enum)\b' $SD/settings_desc.h)
[ -z "$hits" ] || { echo "setdesc-hdr-check: settings_desc.h uses long, bool or enum outside comments: $hits"; rc=1; }
one() {  # name, compiler words..., then flags (all as one string)
    name=$1; shift
    cc=$1; command -v "$cc" > /dev/null 2>&1 || { echo "setdesc-hdr-check: skip $name ($cc not installed)"; return; }
    if "$@" > "$B/$name.log" 2>&1; then echo "setdesc-hdr-check: ok   $name"; ran=$((ran + 1));
    else echo "setdesc-hdr-check: FAIL $name"; head -20 "$B/$name.log"; rc=1; fi
}
TWO="-DSETDESC_COPY_A='\"$B/a/settings_desc.h\"' -DSETDESC_COPY_B='\"$B/b/settings_desc.h\"'"
C11="-std=c11 $W -Wpedantic -I$SD"
CXX17="-std=c++17 $W -Wpedantic -I$SD"
CONF_C="-std=c11 $W -D_POSIX_C_SOURCE=200809L -DSETDESC_WITH_CONFORMANCE -DSETDESC_CONF_THREADS -I$SD"
CONF_X="-std=c++17 $W -D_POSIX_C_SOURCE=200809L -DSETDESC_WITH_CONFORMANCE -DSETDESC_CONF_THREADS -I$SD"
SRC=tests/setdesc/hdr_check.c
CLANG=$(command -v clang || echo /usr/lib/llvm-18/bin/clang)
CLANGXX=$(command -v clang++ || echo "$(dirname "$CLANG")/clang++")
for t in gcc:gcc g++:g++ clang:$CLANG clang++:$CLANGXX aarch64-gcc:aarch64-linux-gnu-gcc aarch64-g++:aarch64-linux-gnu-g++ \
         armhf-gcc:arm-linux-gnueabihf-gcc armhf-g++:arm-linux-gnueabihf-g++; do
    n=${t%%:*}; c=${t#*:}
    case $n in *++) L=c++; F=$CXX17; FC=$CONF_X ;; *) L=c; F=$C11; FC=$CONF_C ;; esac
    eval "one '$n-hdr' '$c' -x $L $F $TWO -c $SRC -o $B/$n-hdr.o"
    eval "one '$n-conf' '$c' -x $L $FC -c $SRC -o $B/$n-conf.o"
done
for t in i686:i686-linux-gnu win64:x86_64-pc-windows-msvc mac-arm64:arm64-apple-macos; do
    n=${t%%:*}; tg=${t#*:}
    eval "one '$n-c11' '$CLANG' --target=$tg -ffreestanding -fsyntax-only -x c $C11 $TWO $SRC"
    eval "one '$n-cxx17' '$CLANG' --target=$tg -ffreestanding -fsyntax-only -x c++ $CXX17 $TWO $SRC"
done
[ $ran -ge 2 ] || { echo "setdesc-hdr-check: fewer than two compilers ran"; rc=1; }
[ $rc = 0 ] && echo "setdesc-hdr-check: ok ($ran builds)"
exit $rc
