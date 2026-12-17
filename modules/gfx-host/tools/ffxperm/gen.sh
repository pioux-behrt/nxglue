#!/bin/sh
# Regenerates the FidelityFX permutation headers (tools/ffxperm; FSR 3.1 upscaler, CONTRACTS §1.38) and their MANIFEST.
# Offline only: make never runs this (no shader compiler in the build). Run from anywhere:
#   DEPS=$HOME/nxglue-deps/x86_64 modules/gfx-host/tools/ffxperm/gen.sh
# Needs a C++20 compiler and the shaderc library of nxglue-deps (its glslang). Then commit the headers + MANIFEST.
# `make ffxperm-check` (no compiler) fails when an input or a header no longer matches the MANIFEST.
# SPDX-License-Identifier: MIT
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mod=$(cd "$here/../.." && pwd)
DEPS=${DEPS:-$HOME/nxglue-deps/x86_64}
CXX=${CXX:-c++}
CC=${CC:-cc}
spec=$here/fsr3upscaler.spec
out=$mod/third_party/fidelityfx-fsr3/gfxhost/permutations
work=$mod/build/ffxperm
mkdir -p "$work" "$out"
$CC -O1 -c "$here/SPIRV-Reflect/spirv_reflect.c" -I"$here/SPIRV-Reflect" -o "$work/spirv_reflect.o"
$CXX -std=c++20 -O1 -Wall "$here/ffxperm.cpp" "$work/spirv_reflect.o" -I"$here" -I"$DEPS/include" -L"$DEPS/lib" \
    -Wl,-rpath,"$DEPS/lib" -lshaderc_shared -o "$work/ffxperm"
"$work/ffxperm" "$spec" "$work/deps.txt"
# headers in the out dir that this spec no longer writes: removed
for f in "$out"/*.h; do
    [ -e "$f" ] || continue
    grep -q "^out .*/$(basename "$f")\$" "$work/deps.txt" || { echo "gen.sh: removing stale $f"; rm -f "$f"; }
done
# MANIFEST: sha256 of every input (the tool, the spec, SPIRV-Reflect, each GLSL file read) and every header written,
# paths relative to the module (sha256sum -c format, sorted)
cd "$mod"
rel() { sed "s|^$mod/||"; }
{
    for f in tools/ffxperm/ffxperm.cpp tools/ffxperm/gen.sh tools/ffxperm/fsr3upscaler.spec \
             tools/ffxperm/SPIRV-Reflect/spirv_reflect.c tools/ffxperm/SPIRV-Reflect/spirv_reflect.h; do echo "$f"; done
    sed -n 's/^in //p; s/^out //p' "$work/deps.txt" | while read -r p; do (cd "$(dirname "$p")" && echo "$(pwd)/$(basename "$p")"); done | rel
} | sort -u | xargs sha256sum > "$out/MANIFEST"
echo "gen.sh: $(grep -c . "$out/MANIFEST") files in $out/MANIFEST"
