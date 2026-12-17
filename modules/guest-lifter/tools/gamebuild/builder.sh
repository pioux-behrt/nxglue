#!/bin/bash
# tools/gamebuild/builder.sh <x86_64|aarch64> <outdir> [linux|windows|android]: the shared on-device builder kit for one
# arch and OS (default linux), the one a release ships (boards: ports/.nxbuilder/, desktop: builder/ next to the exe;
# setup design 3.4, CONTRACTS r8; per OS: windows-android plan P3):
#   zig.tar.xz    zig 0.17.0 for the OS's host (pinned sha256), slimmed to what compiling C for that OS needs, packed
#   (Windows:     (zig-pack, owner 12-05: tools/gamebuild unpacks it once per machine into the shared compiler store,
#    zig.zip)     zig-store, else into its work folder when a build starts, and it goes with the work folder).
#                 linux: the libc headers linux*/glibc* + glibc sources; windows: the mingw-w64 headers (any-windows-any,
#                 *-windows-*) + mingw sources; android: no libc of zig's (bionic comes from sysroot/). BUILDER_ZIG=dir:
#                 zig/ unpacked
#   sysroot/      android only: the NDK sysroot of plan A1 (ANDROID_SYSROOT, default ~/nxglue-deps/android/sysroot-r30;
#                 headers + API 30 link stubs and crt objects) and its libc-aarch64.txt (zig's libc file, paths relative
#                 to sysroot/; gamebuild writes the absolute copy into its work folder)
#   glgen/        the C++ generator from this tree (glgen/build.sh; or GLGEN_DIR = an earlier build.sh out folder of
#                 this same tree: its BUILD line must name this tree's commit). No Python (owner 11-21). linux only for
#                 now: glgen builds for Android but not yet Windows (proposal guest-lifter/20261215-glgen-win-os);
#                 those kits say "glgen = none" in VERSION
#   bin/gamebuild this tree's tools/gamebuild + its OS file (gbos_posix.c / gbos_win.c), zig cc for the kit's OS:
#                 <arch>-linux-gnu.2.17 (glibc 2.17 floor), <arch>-windows-gnu (bin/gamebuild.exe), aarch64-linux-android.30
#   licenses/     zig's and guest-lifter's licence texts
#   VERSION       key = value lines: nxbuilder (format), arch, os, zig, gamebuild, glgen, guest-lifter
# and the kit as one archive: <outdir>.tgz (linux, android; extract into ports/.nxbuilder) or <outdir>.zip (windows).
# No game files and nothing game-derived.
# Needs: curl (once; ZIG_DL caches the archives, default build/zig-dl), xz, zip + unzip (windows), the network once for zig (glgen is built with the same zig).
# The folder must hold no Python: ../../../../tools/check-no-python.sh --strict runs on it when that check is present.
# SPDX-License-Identifier: MIT
set -euo pipefail
U="usage: builder.sh x86_64|aarch64 <outdir> [linux|windows|android]"
A=${1:?$U}; O=${2:?$U}; OS=${3:-linux}
H=$(cd "$(dirname "$0")" && pwd); GL=$(cd "$H/../.." && pwd)
case $A in x86_64|aarch64) ;; *) echo "builder.sh: arch x86_64 or aarch64" >&2; exit 2;; esac
case $OS in linux|windows) ;; android) [ "$A" = aarch64 ] || { echo "builder.sh: android is aarch64 only" >&2; exit 2; };;
  *) echo "$U" >&2; exit 2;; esac
ZV=0.17.0; DL=${ZIG_DL:-$GL/build/zig-dl}; mkdir -p "$DL" "$(dirname "$O")"; O=$(cd "$(dirname "$O")" && pwd)/$(basename "$O")
zsha() { case $1 in  # (ziglang.org/download/index.json, 0.17.0; the same pins as tools/sdk/fetch-zig.sh)
    x86_64-linux)    echo 1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026;;
    aarch64-linux)   echo 9e8d11661d4ae3bd57702a3832781e23ad151dde5798e16a5ccd503f65234ff8;;
    x86_64-windows)  echo b5663f69581dcf391293fbf16c06cb80d81d806545ce618b4d0bab7f0eb8c428;;
    aarch64-windows) echo 0a59d91fa1cb40cf068e9b0954434ce973500c7a2ea749f1e01af62cdab52d26;; esac; }
zfetch() {  # <arch>-<linux|windows> -> unpacked dir path on stdout
    local t=$1 n=zig-$1-$ZV ext=tar.xz
    case $t in *-windows) ext=zip;; esac
    if [ ! -f "$DL/$n.$ext" ]; then
        curl -fsL --proto '=https' -o "$DL/$n.$ext.part" "https://ziglang.org/download/$ZV/$n.$ext" >&2
        mv "$DL/$n.$ext.part" "$DL/$n.$ext"
    fi
    [ "$(sha256sum < "$DL/$n.$ext" | cut -d' ' -f1)" = "$(zsha "$t")" ] || { echo "builder.sh: $n.$ext sha256 mismatch" >&2; exit 1; }
    if [ ! -d "$DL/$n/lib" ]; then
        if [ $ext = zip ]; then unzip -q -o "$DL/$n.$ext" -d "$DL" >&2; else tar -xJf "$DL/$n.$ext" -C "$DL"; fi
    fi
    echo "$DL/$n"
}
ZOS=linux; [ "$OS" = windows ] && ZOS=windows   # (Android runs the static linux zig)
HA=$(uname -m); HZ=$(zfetch "$HA-linux"); TZ=$(zfetch "$A-$ZOS")
rm -rf "$O.tmp"; mkdir -p "$O.tmp/bin" "$O.tmp/licenses"
# zig: C for the kit's OS only (no C++ runtimes, sanitizers, docs or lldb scripts). lib/std stays: zig cc builds
# compiler_rt and the libc stubs with it on the first link.
cp -a "$TZ" "$O.tmp/zig"; L=$O.tmp/zig/lib
case $OS in
  linux)   inc='linux|glibc'; keep=glibc;;
  windows) inc='windows'; keep=mingw;;
  android) inc='^$'; keep='^$';;
esac
for d in "$L"/libc/include/*; do basename "$d" | grep -qE "$inc" || rm -rf "$d"; done
for d in "$L"/libc/*; do n=$(basename "$d"); [ "$n" = include ] || [ "$n" = "$keep" ] || rm -rf "$d"; done
rm -rf "$L/libcxx" "$L/libcxxabi" "$L/libtsan" "$L/docs" "$O.tmp/zig/doc" "$L/lldb"  # (lldb: debugger pretty-printers, Python)
if [ "$OS" = android ]; then
    S=${ANDROID_SYSROOT:-$HOME/nxglue-deps/android/sysroot-r30}
    [ -f "$S/libc-aarch64.txt" ] || { echo "builder.sh: no NDK sysroot at $S (plan A1)" >&2; exit 1; }
    mkdir -p "$O.tmp/sysroot/usr/lib/aarch64-linux-android"
    cp -a "$S/usr/include" "$O.tmp/sysroot/usr/"
    cp -a "$S/usr/lib/aarch64-linux-android/30" "$O.tmp/sysroot/usr/lib/aarch64-linux-android/"
    cp "$S/libc-aarch64.txt" "$O.tmp/sysroot/"; cp "$S/NOTICE" "$O.tmp/licenses/android-ndk-sysroot-NOTICE.txt"
fi
# the tool, for the target, from this tree
GF=(-O2 -s -ffile-prefix-map="$H"=tools/gamebuild -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -std=c11)   # (-s: no debug info, which names this tree)
case $OS in
  linux)   "$HZ/zig" cc -target "$A-linux-gnu.2.17" "${GF[@]}" -o "$O.tmp/bin/gamebuild" "$H/gamebuild.c" "$H/gbos_posix.c";;
  windows) "$HZ/zig" cc -target "$A-windows-gnu" "${GF[@]}" -o "$O.tmp/bin/gamebuild.exe" "$H/gamebuild.c" "$H/gbos_win.c"
           rm -f "$O.tmp/bin/gamebuild.pdb";;
  android) sed "s|=usr/|=$O.tmp/sysroot/usr/|" "$O.tmp/sysroot/libc-aarch64.txt" > "$O.tmp.libc"
           ZIG_LIBC=$O.tmp.libc "$HZ/zig" cc -target aarch64-linux-android.30 -dynamic "${GF[@]}" -o "$O.tmp/bin/gamebuild" \
               "$H/gamebuild.c" "$H/gbos_posix.c"; rm -f "$O.tmp.libc";;
esac
# the generator: glgen built from this tree (or a given build of it); Linux kits only (see glgen/ above)
GC=$(git -C "$GL" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
gv=none
if [ "$OS" = linux ]; then
    F=${GLGEN_DIR:-$O.glgen}
    [ -n "${GLGEN_DIR:-}" ] || bash "$H/glgen/build.sh" "$A" "$F" >&2
    gv=$(cat "$F/glgen/BUILD" 2>/dev/null || true)
    case "$gv" in *" $GC"*" $A") ;; *) echo "builder.sh: $F holds '$gv', not a $A glgen of this tree ($GC)" >&2; exit 1;; esac
    case "$gv" in *"+dirty"*) echo "builder.sh: glgen is from a dirty tree" >&2; exit 1;; esac
    cp -a "$F/glgen" "$O.tmp/glgen"
else echo "builder.sh: $OS kit without glgen (glgen for $OS: later, see the glgen/build.sh header)" >&2; fi

cp "$H/cpumap.tsv" "$O.tmp/cpumap.tsv"  # (the CPU probe map: data, gamebuild --cpu auto)
cp "$TZ/LICENSE" "$O.tmp/licenses/zig-MIT.txt"; cp "$GL/LICENSE" "$O.tmp/licenses/guest-lifter-MIT.txt"
case $OS in
  linux)   libc="the C library headers and sources it carries (glibc: LGPL-2.1-or-later; Linux UAPI headers: GPL-2.0 WITH
Linux-syscall-note)";;
  windows) libc="the mingw-w64 headers and sources it carries (mingw-w64: ZPL-2.1 and public domain, see the files'
own headers; the Windows SDK-compatible headers are mingw-w64's own)";;
  android) libc="no C library of its own (removed): sysroot/ holds the Android NDK's (headers and API 30 link stubs,
licenses/android-ndk-sysroot-NOTICE.txt: Apache-2.0, BSD and others as listed there)";;
esac
zsrc=zig-$A-$ZOS-$ZV.tar.xz; [ "$ZOS" = windows ] && zsrc=zig-$A-$ZOS-$ZV.zip
{ echo "zig/: Zig $ZV (MIT, zig-MIT.txt) with LLVM, Clang and LLD (Apache-2.0 WITH LLVM-exception) and $libc."
  echo "Source: https://ziglang.org/download/$ZV/ ($zsrc, unchanged apart from removed folders)."
  if [ "$OS" = linux ]; then
    echo "glgen/: guest-lifter's game code generator, C++ (MIT, guest-lifter-MIT.txt; glgen/NOTICE: the parts from LASRecomp,"
    echo "MIT; its demangler is LLVM's, Apache-2.0 WITH LLVM-exception), with LLVM's C++ runtime linked in (libc++ / libc++abi / libunwind: Apache-2.0 WITH LLVM-exception); it uses the system C"
    echo "library (glibc 2.35 or newer)."
  fi
  echo "bin/gamebuild: guest-lifter's game code builder (MIT, guest-lifter-MIT.txt)."; } > "$O.tmp/licenses/README.txt"
{ echo "nxbuilder   = 1"; echo "arch        = $A"; echo "os          = $OS"; echo "zig         = $ZV"
  echo "gamebuild   = $(sed -n 's/^#define GAMEBUILD_VERSION "\(.*\)".*/\1/p' "$H/gamebuild.c")"
  echo "glgen       = $gv"; echo "guest-lifter = $(cat "$GL/VERSION") $GC"; } > "$O.tmp/VERSION"
NP=$GL/../../tools/check-no-python.sh
if [ -x "$NP" ]; then "$NP" --strict "$O.tmp" >&2 || { echo "builder.sh: Python in the builder folder (above)" >&2; exit 1; }; fi
# no source-checkout paths in the kit (PKG rule): the Android sysroot copy and the tool must not name this tree
if grep -rlF -- "$GL" "$O.tmp" > "$O.tmp.paths" 2>/dev/null && [ -s "$O.tmp.paths" ]; then
    echo "builder.sh: the kit names the source tree:" >&2; cat "$O.tmp.paths" >&2; rm -f "$O.tmp.paths"; exit 1; fi
rm -f "$O.tmp.paths"
if [ "${BUILDER_ZIG:-pack}" = pack ]; then  # (after the Python check, which reads the unpacked tree; reproducible archives)
    if [ "$OS" = windows ]; then   # (Windows' own tar.exe reads zip, not xz)
        (cd "$O.tmp" && find zig -print0 | LC_ALL=C sort -z | xargs -0 touch -h -d @315532800 && \
         find zig -type f -print0 | LC_ALL=C sort -z | xargs -0 zip -q -X -9 zig.zip) && unzip -tq "$O.tmp/zig.zip" > /dev/null
        rm -rf "$O.tmp/zig"; pk=zig.zip
    else
        tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 -C "$O.tmp" -cf - zig | xz -9e -T1 > "$O.tmp/zig.tar.xz"
        xz -t "$O.tmp/zig.tar.xz" && rm -rf "$O.tmp/zig"; pk=zig.tar.xz
    fi
    sed -i "s|^zig/: Zig|$pk (unpacked as zig/ for a build): Zig|" "$O.tmp/licenses/README.txt"
fi
rm -rf "$O"; mv "$O.tmp" "$O"
if [ "$OS" = windows ]; then
    rm -f "$O.zip"; (cd "$O" && find . -type f | LC_ALL=C sort | zip -q -X -0 "$O.zip.tmp" -@) && mv "$O.zip.tmp" "$O.zip"; ar=$O.zip
else tar -C "$O" -czf "$O.tgz.tmp" . && mv "$O.tgz.tmp" "$O.tgz"; ar=$O.tgz; fi
zp=$(ls "$O"/zig.* 2>/dev/null | head -1)
echo "builder $A-$OS: $O ($(du -sh "$O" | cut -f1)), $ar ($(du -sh "$ar" | cut -f1)), packed compiler ${zp:+$(basename "$zp") $(du -m "$zp" | cut -f1) MB}"
