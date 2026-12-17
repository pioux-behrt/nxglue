#!/bin/bash
# tools/gamebuild/glgen/build.sh <x86_64|aarch64> <outdir> [linux|windows|android]: glgen, the C++ game code generator
# (modules/guest-lifter/glgen, + glgen/a32 with the vendored capstone ARM disassembler glgen/third_party/capstone; owner
# 11-21: no Python in a user's distribution), as the one native binary a release ships (the builder folder's glgen/, the
# SDK bundle's tools/glgen). SPDX-License-Identifier: MIT
# Built with zig c++ (pinned zig 0.17.0, through the monorepo's shared/zig-cc) for every OS, plan D27 (replaces the
# Ubuntu 22.04 g++ 11 container): libc++ / libc++abi and compiler_rt static (Apache-2.0 WITH LLVM-exception), the
# system C library shared: linux = <arch>-linux-gnu.2.35 (glibc 2.35 floor, as before; no static glibc: LGPL),
# windows = <arch>-windows-gnu (mingw-w64 CRT, static), android = aarch64-linux-android.30 (bionic, the NDK r30 sysroot
# slice: ANDROID_SYSROOT, default ~/nxglue-deps/android/sysroot-r30, its libc-aarch64.txt). The demangler is glgen's
# own (glgen/demangle.cpp, GNU c++filt text on every runtime), so the output is the same on every OS.
# ZIG: the zig binary (default: build/zig-dl/zig-<host>-linux-0.17.0/zig, the folder builder.sh fetches into, fetched
# here when missing; pinned sha256).
# Out: <outdir>/glgen/{glgen|glgen.exe,LICENSE,NOTICE,BUILD}, <outdir>/glgen-<arch>.tgz (linux) or
# glgen-<arch>-<os>.tgz. The BUILD line ends "<os> <arch>".
# windows: glgen itself still uses POSIX calls (sys/wait.h, sys/resource.h, mkdir in gen.cpp and a32/): the build fails
# there until proposal guest-lifter/20261215-glgen-win-os lands (the demangler, this target's first gap, is done).
set -euo pipefail
U="usage: build.sh x86_64|aarch64 <outdir> [linux|windows|android]"
A=${1:?$U}; O=$(mkdir -p "${2:?$U}" && cd "$2" && pwd); OS=${3:-linux}
H=$(cd "$(dirname "$0")" && pwd); GL=${GL_TREE:-$(cd "$H/../../.." && pwd)}
# glgen's sources: modules/guest-lifter/glgen (glgen-home, owner 11-22), sha256.h from $GL/tools/gamebuild
GG=${GLGEN_TREE:-$(cd "$GL/glgen" && pwd)}
ZC=$(cd "$GL/../.." && pwd)/shared/zig-cc
[ -f "$ZC" ] || { echo "build.sh: no shared/zig-cc at $ZC (glgen is built from the monorepo)" >&2; exit 1; }
EXE=glgen; LIBC=()
case $OS-$A in
    linux-x86_64|linux-aarch64) T=$A-linux-gnu.2.35;;
    windows-x86_64|windows-aarch64) T=$A-windows-gnu; EXE=glgen.exe;;
    android-aarch64) T=aarch64-linux-android.30; SR=${ANDROID_SYSROOT:-$HOME/nxglue-deps/android/sysroot-r30}
        [ -f "$SR/libc-aarch64.txt" ] || { echo "build.sh: no Android sysroot ($SR/libc-aarch64.txt; tools/ci/build-deps.sh --android)" >&2; exit 1; }
        LIBC=(--libc "$SR/libc-aarch64.txt");;
    *) echo "build.sh: $OS $A is not a glgen target ($U)" >&2; exit 2;;
esac
ZV=0.17.0; HA=$(uname -m)
Z=${ZIG:-$GL/build/zig-dl/zig-$HA-linux-$ZV/zig}
if [ ! -x "$Z" ] && [ -z "${ZIG:-}" ]; then  # (as builder.sh zfetch; ziglang.org/download/index.json, 0.17.0)
    case $HA in x86_64) zs=1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026;;
        aarch64) zs=9e8d11661d4ae3bd57702a3832781e23ad151dde5798e16a5ccd503f65234ff8;; *) echo "build.sh: host $HA" >&2; exit 2;; esac
    DL=$GL/build/zig-dl; n=zig-$HA-linux-$ZV; mkdir -p "$DL"
    [ -f "$DL/$n.tar.xz" ] || { curl -fsL --proto '=https' -o "$DL/$n.tar.xz.part" "https://ziglang.org/download/$ZV/$n.tar.xz"; mv "$DL/$n.tar.xz.part" "$DL/$n.tar.xz"; }
    [ "$(sha256sum < "$DL/$n.tar.xz" | cut -d' ' -f1)" = "$zs" ] || { echo "build.sh: $n.tar.xz sha256 mismatch" >&2; exit 1; }
    tar -xJf "$DL/$n.tar.xz" -C "$DL"
fi
[ -x "$Z" ] || { echo "build.sh: no zig at $Z" >&2; exit 1; }
[ "$("$Z" version)" = $ZV ] || { echo "build.sh: $Z is not zig $ZV" >&2; exit 1; }
C=$(git -C "$GL" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
D=$(git -C "$GL" diff --quiet HEAD -- "$GG" tools/gamebuild/sha256.h 2>/dev/null && echo "" || echo "+dirty")
V=$(cat "$GL/VERSION" 2>/dev/null || echo "?")
B="glgen guest-lifter $V $C$D cpp $(cat "$GG"/*.cpp "$GG"/*.hpp "$GG"/*/*.cpp "$GG"/*/*.hpp "$GG"/third_party/llvm-demangle/* | sha256sum | cut -c1-16) $OS $A"
rm -rf "$O/glgen" "$O/objs"; mkdir -p "$O/glgen" "$O/objs"
CS=$GG/third_party/capstone; pids=
for f in "$CS"/*.c "$CS"/arch/ARM/*.c; do
    bash "$ZC" "$Z" cc -target "$T" "${LIBC[@]}" -O2 -w -DCAPSTONE_HAS_ARM -DCAPSTONE_USE_SYS_DYN_MEM -I"$CS/include" -I"$CS" \
        -g0 -ffile-prefix-map="$GL"=guest-lifter -c "$f" -o "$O/objs/cs_$(basename "$f" .c).o" & pids="$pids $!"
done
for f in "$GG"/*.cpp "$GG"/*/*.cpp; do
    n=${f#"$GG"/}; n=$(echo "${n%.cpp}" | tr / _)
    bash "$ZC" "$Z" c++ -target "$T" "${LIBC[@]}" -std=c++2b -O2 -Wall -Wextra -Wno-unused-parameter -pthread -I"$CS/include" \
        -g0 -ffile-prefix-map="$GL"=guest-lifter -DGLGEN_BUILD="\"$B\"" -I"$GL/tools/gamebuild" -c "$f" -o "$O/objs/$n.o" & pids="$pids $!"
done
rc=0; for p in $pids; do wait "$p" || rc=1; done
[ $rc = 0 ] || { echo "build.sh: compiling glgen for $T failed" >&2; exit 1; }
bash "$ZC" "$Z" c++ -target "$T" "${LIBC[@]}" -pthread -s -o "$O/glgen/$EXE" "$O/objs"/*.o  # (-g0 / -s: no debug info, as the g++ build)
rm -rf "$O/objs" "$O"/glgen/"$EXE".libcfwd.o*   # (zig-cc's link-time forwarder object, names this tree)
# what the binary needs from the system: only its C library (libc++ is static)
case $OS in
    linux) need=$(readelf -d "$O/glgen/$EXE" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p')
        ok='^(libc\.so\.6|libm\.so\.6|ld-linux-(x86-64|aarch64)\.so\.[12])$'
        glibc=$(readelf -V "$O/glgen/$EXE" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1);;
    android) need=$(readelf -d "$O/glgen/$EXE" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p')
        ok='^(libc|libm|libdl)\.so$'; glibc=bionic-30;;
    windows) need=$(objdump -p "$O/glgen/$EXE" | sed -n 's/^\s*DLL Name: //p')
        ok='^((KERNEL32|kernel32|ntdll|ADVAPI32|advapi32|msvcrt|ucrtbase|bcrypt|WS2_32|ws2_32)\.(dll|DLL)|api-ms-win-[a-z0-9-]*\.dll)$'; glibc=-;;
esac
bad=$(printf '%s\n' $need | grep -vE "$ok" || true)
[ -z "$bad" ] || { echo "build.sh: glgen ($OS) needs more than its C library: $bad" >&2; exit 1; }
cp "$GL/LICENSE" "$O/glgen/LICENSE"; cp "$GG/NOTICE" "$O/glgen/NOTICE"; echo "$B" > "$O/glgen/BUILD"
if [ "$OS" = linux ] && [ "$A" = "$HA" ]; then
    [ "$("$O/glgen/$EXE" --version)" = "$B" ] || { echo "build.sh: glgen --version mismatch" >&2; exit 1; }
fi
tn=glgen-$A.tgz; [ "$OS" = linux ] || tn=glgen-$A-$OS.tgz
tar -C "$O" -czf "$O/$tn" glgen
echo "glgen $OS $A: $B; needs $(printf '%s ' $need)(max $glibc); $(du -sh "$O/glgen" | cut -f1)"
