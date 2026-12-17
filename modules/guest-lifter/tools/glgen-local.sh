#!/bin/sh
# tools/glgen-local.sh <c++ compiler> <out> [guest-lifter dir] [glgen dir]: build the C++ generator (<glgen dir>/*.cpp */*.cpp
# and the vendored capstone ARM disassembler <glgen dir>/third_party/capstone, C, compiled with the matching C compiler) for this host,
# one compiler process per file in parallel, then link; <out> appears only when the build succeeded (a rename).
# mk/guestlifter.mk runs it for build/guestlifter/glgen: at parse time when the profile reader is missing (so a build
# reads its guestlifter.profile without Python, owner 11-21) and as the rule for make gen.
# <glgen dir> defaults to <guest-lifter dir>/glgen (an SDK bundle, and modules/guest-lifter/glgen in the monorepo,
# glgen-home owner 11-22). sha256.h is found in <guest-lifter dir>/tools/gamebuild (-I).
# SPDX-License-Identifier: MIT
set -eu
cxx=$1 out=$2 dir=${3:-$(cd "$(dirname "$0")/.." && pwd)}
gg=${4:-}
gg=${gg:-$dir/glgen}
[ -f "$gg/gen.cpp" ] || { echo "glgen-local: no glgen sources in $gg" >&2; exit 1; }
mkdir -p "$(dirname "$out")"
o=$out.objs.$$; rm -rf "$o"; mkdir -p "$o"; trap 'rm -rf "$o" "$out.tmp.$$"' EXIT
pids=
cc=$(echo "$cxx" | sed 's/clang++/clang/; s/g++/gcc/; s/c++$/cc/')
cs=$gg/third_party/capstone
for f in "$gg"/*.cpp "$gg"/*/*.cpp; do
    n=${f#"$gg"/}; n=$(echo "${n%.cpp}" | tr / _)
    $cxx -std=c++2b -O2 -pthread -I"$dir/tools/gamebuild" -I"$cs/include" -c "$f" -o "$o/$n.o" & pids="$pids $!"
done
# the vendored capstone ARM disassembler (BSD-3-Clause) for glgen a32 (glgen/a32/vfp32.cpp)
for f in "$cs"/*.c "$cs"/arch/ARM/*.c; do
    $cc -O2 -w -DCAPSTONE_HAS_ARM -DCAPSTONE_USE_SYS_DYN_MEM -I"$cs/include" -I"$cs" -c "$f" -o "$o/cs_$(basename "$f" .c).o" & pids="$pids $!"
done
rc=0; for p in $pids; do wait "$p" || rc=1; done
[ $rc = 0 ] || { echo "glgen-local: compiling $gg failed ($cxx)" >&2; exit 1; }
$cxx -pthread -o "$out.tmp.$$" "$o"/*.o
mv -f "$out.tmp.$$" "$out"
