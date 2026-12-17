#!/bin/bash
# tools/sdk/mksdk.sh: build one nxglue SDK bundle (the prebuilt archives, headers, Make fragment, pkg-config / CMake
# files and tools a port links instead of building the libraries). SPDX-License-Identifier: MIT
#   make sdk TRIPLE=x86_64-linux|aarch64-linux DEPS=<prefix> [SYSROOT=<dir>] OUT=<dir> [SDK_LOCAL=1] [GLGEN=<dir>]
# Writes $OUT/nxglue-sdk-<version>-<triple>/ (the unpacked bundle), $OUT/nxglue-sdk-<version>-<triple>.tar.zst
# (+ .sha256) and $OUT/latest-<triple> (one line: the bundle dir name). Objects are built in $OUT/.build/<triple>
# with the recipes ports ran before the bundle (the old per-port library sub-makes), so the archives are the ones ports linked.
#   DEPS     the external prefix (SDL3, Vulkan headers + loader, VMA, shaderc): for aarch64 the target's prefix
#   TOOLBIN  a toolchain bin dir to put first on PATH (aarch64 today: ~/nxglue-deps/toolchain/bin, as tools/gate's a64 leg)
#   SYSROOT  the aarch64 sysroot (cross builds only); CC is clang, --target=aarch64-linux-gnu --sysroot=$SYSROOT
#   SDK_LOCAL=1  allow a dirty tree; the version then ends .local (.dirty when uncommitted changes went in)
#   LIBCPU   optional: a named CPU-level variant of the library archives (research/lib-cpu-builds-20261127.md):
#            x86_64 x86-64-v3 | x86-64-v4, aarch64 armv8.2 (the arm floor, owner 11-27; no crypto: aes/sha2 are a licence option). Unset = today's generic build, unchanged. A variant
#            bundle is nxglue-sdk-<version>-<triple>-<LIBCPU> (objects in .build/<triple>-<LIBCPU>, latest-<triple>-<LIBCPU>);
#            its flags (-march, -ffp-contract=off) go to every library archive, never to the tools (they stay generic)
#   GLGEN    optional: a glgen dir (modules/guest-lifter `make glgen`, build/glgen-<arch>/glgen) copied into tools/glgen;
#            without it the bundle builds tools/glgen/glgen from modules/guest-lifter/glgen (the C++ generator, gen-cpp P3)
#   SDK_VERSION_IN / SDK_COMMIT_IN  the version and commit computed where git is (a tree copied out without its
#            .git, e.g. a worktree on the DeskMini build container); used only when git is unavailable here
# The bundle layout and SDK.json: research/sdk-and-pr-workflow-design-20261121.md section 1 (layout notes in SDK.md).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$D/../.." && pwd); cd "$ROOT"
die() { echo "mksdk: $*" >&2; exit 1; }
# the bundle's headers (one put per include/ subfolder: put <dest> <files>): step 3 installs them; `mksdk.sh --list-headers`
# prints them as include/<dest>/<file> lines without building anything (tools/ports/ports-check.sh rule boundary: a port
# include names one of these or a file of its own; one list, no copy)
sdk_headers() {
put core core/include/*.h
put binders core/binders/*.h
put rt core/rt/include/*.h
put rt-binders core/rt/binders/*.h
put rt-bridge $(ls core/rt/bridge/*.h | grep -v _internal)
put rt-binders/compat core/rt/binders/compat/*.h
put port core/port/include/*.h
put gfx-host modules/gfx-host/include/*.h
put sys-host modules/sys-host/include/*.h
put audio-host modules/audio-host/include/*.h
put input-host modules/input-host/include/*.h
put input-host/profiles modules/input-host/profiles/*.h
put settings shared/settings/settings_desc.h shared/settings/setdesc_conformance.h   # the one copy of the settings format (CONTRACTS.md 5)
put plat shared/plat/nxplat*.h   # the OS primitives (header-only) the binders and runtime headers use (winand P2)
[ -d modules/input-host/include/sdl ] && put input-host/sdl modules/input-host/include/sdl/*
[ -d modules/input-host/include/guest ] && put input-host/guest modules/input-host/include/guest/*.h   # (the guest SDK rows header + nx_sdk_row.h: ports bind them by name)
put port-config core/port/config/config.h
put imgui modules/gfx-host/third_party/imgui/*.h; put imgui/backends modules/gfx-host/third_party/imgui/backends/*.h
}
if [ "${1:-}" = --list-headers ]; then
    put() { local d=$1 f; shift; for f in "$@"; do echo "include/$d/${f##*/}"; done; }
    sdk_headers
    # the guest-lifter's headers (step 4: include/guestlifter from tools/shipped.sh)
    (cd modules/guest-lifter && sh tools/shipped.sh) | tr ' ' '\n' | grep '^include/' || true
    exit 0
fi
TRIPLE=${TRIPLE:?TRIPLE=x86_64-linux|aarch64-linux|x86_64-windows}; OUT=${OUT:?OUT=<dir>}; DEPS=${DEPS:?DEPS=<prefix>}
SYSROOT=${SYSROOT:-}; TOOLBIN=${TOOLBIN:-}; SDK_LOCAL=${SDK_LOCAL:-0}; GLGEN=${GLGEN:-}
# x86_64-windows (windows-android plan W4): cross-built on a Linux box with zig (x86_64-windows-gnu), DEPS = the Windows prefix
# (tools/ci/build-deps.sh --windows). The bundle holds the target's archives, headers and make files; the build-host tools
# (glgen, sdkbind, gamebuild, nxlprobe) are not in it: a Windows bundle's user names the host's own bundle in NXGLUE_SDK_HOST.
OS=linux
case $TRIPLE in x86_64-linux) ARCH=x86_64;; aarch64-linux) ARCH=aarch64;; x86_64-windows) ARCH=x86_64; OS=windows;; *) die "unknown TRIPLE $TRIPLE";; esac
[ "$OS" = linux ] || [ "${NXGLUE_TOOLCHAIN:-zig}" = zig ] || die "TRIPLE=$TRIPLE: zig only (NXGLUE_TOOLCHAIN=$NXGLUE_TOOLCHAIN)"
# LIBCPU -> the variant's code flags (one table; -ffp-contract=off: no level fuses a*b+c differently from another)
# the flag spelling follows the toolchain: zig cc (the default, shared/toolchain.mk) takes CPU names (-mcpu=x86_64_v3,
# -mcpu=generic+v8_2a+...+fullfp16; it reads -march=x86-64-v3 as the CPU "x86"), the system clang takes -march=; set after the TC block
LIBCPU=${LIBCPU:-}; CPUF=""
case "$ARCH:$LIBCPU" in
    *:|x86_64:x86-64-v3|x86_64:x86-64-v4|aarch64:armv8.2) ;;
    *) die "LIBCPU=$LIBCPU is not a level of $ARCH (x86_64: x86-64-v3 x86-64-v4; aarch64: armv8.2)";;
esac
libcpu_flags() {  # $1 = zig|system: one table; -ffp-contract=off: no level fuses a*b+c differently from another
    case "$ARCH:$LIBCPU:$1" in
        *::*) ;;
        x86_64:x86-64-v3:zig)    CPUF="-mcpu=x86_64_v3 -ffp-contract=off";;
        x86_64:x86-64-v3:system) CPUF="-march=x86-64-v3 -ffp-contract=off";;
        x86_64:x86-64-v4:zig)    CPUF="-mcpu=x86_64_v4 -mprefer-vector-width=256 -ffp-contract=off";;
        x86_64:x86-64-v4:system) CPUF="-march=x86-64-v4 -mprefer-vector-width=256 -ffp-contract=off";;
        aarch64:armv8.2:zig)     CPUF="-mcpu=generic+v8_2a+lse+crc+rdm+rcpc+dotprod+fullfp16 -ffp-contract=off";;
        aarch64:armv8.2:system)  CPUF="-march=armv8.2-a+lse+crc+rdm+rcpc+dotprod+fp16 -mtune=cortex-a76 -ffp-contract=off";;
    esac
}
TV=$TRIPLE${LIBCPU:+-$LIBCPU}
# TOOLBIN: a toolchain bin dir put first on PATH (the aarch64 ports' cross clang: ~/nxglue-deps/toolchain/bin, tools/gate a64_build)
[ -n "$TOOLBIN" ] && export PATH=$(cd "$TOOLBIN" && pwd):$PATH
HOSTARCH=$(uname -m | sed 's/^arm64$/aarch64/')
[ -d "$DEPS/include" ] || die "DEPS=$DEPS has no include/"
DEPS=$(cd "$DEPS" && pwd); [ -n "$SYSROOT" ] && SYSROOT=$(cd "$SYSROOT" && pwd)
mkdir -p "$OUT"; OUT=$(cd "$OUT" && pwd)
case "$OUT/" in "$ROOT"/*) die "OUT=$OUT is inside the monorepo tree: write the bundle outside it";; esac

# ---- 1. version + commit (the rule of modules/gfx-host/tools/build_id.sh, counted on the monorepo)
base=$(sed 's/-dev$//' VERSION)
if git rev-parse --git-dir >/dev/null 2>&1; then
    COMMIT=$(git rev-parse HEAD); h=$(git rev-parse --short=12 HEAD)
    dirty=""; [ -n "$(git status --porcelain --untracked-files=no)" ] && dirty=".dirty"
    [ -n "$dirty" ] && [ "$SDK_LOCAL" != 1 ] && die "uncommitted changes (commit them, or SDK_LOCAL=1 for a local bundle)"
    tag=$(git describe --tags --abbrev=0 --match 'v[0-9]*' 2>/dev/null || true)
    if [ -n "$tag" ]; then n=$(git rev-list --count "$tag"..HEAD)
        if [ "$n" = 0 ] && [ "$tag" = "v$base" ]; then VER=$base; else VER="$base-dev.$n+g$h"; fi
    else VER="$base-dev+g$h"; fi
    GFXHOST_BUILD_ID_IN=$(sh modules/gfx-host/tools/build_id.sh)
else
    VER=${SDK_VERSION_IN:?no git here: SDK_VERSION_IN / SDK_COMMIT_IN from where git is}; COMMIT=${SDK_COMMIT_IN:?SDK_COMMIT_IN}
    dirty=""; case $VER in *.dirty*) dirty=.dirty;; esac; VER=${VER%.local}; VER=${VER%.dirty}
fi
export GFXHOST_BUILD_ID_IN
if [ "$SDK_LOCAL" = 1 ]; then case $VER in *+*) VER="$VER.local$dirty";; *) VER="$VER+local$dirty";; esac; fi
NAME=nxglue-sdk-$VER-$TV; S=$OUT/$NAME; B=$OUT/.build/$TV
echo "mksdk: $NAME (commit ${COMMIT:0:12}, ARCH=$ARCH${LIBCPU:+, LIBCPU=$LIBCPU}, DEPS=$DEPS${SYSROOT:+, SYSROOT=$SYSROOT})"
# ---- 2. compilers (shared/toolchain.mk, owner 11-25: zig cc on all OSes, gnu23 / c++23): zig targets the glibc floor
# itself (-target <arch>-linux-gnu.2.35), so no --target/--sysroot; NXGLUE_TOOLCHAIN=system keeps the old clang way
TC=${NXGLUE_TOOLCHAIN:-zig}
ZV=$(sed -n 's/^NXGLUE_ZIG_VERSION := //p' shared/toolchain.mk); ZGLIBC=$(sed -n 's/^NXGLUE_GLIBC *?= *//p' shared/toolchain.mk)
if [ "$TC" = zig ]; then
    ZIG=${NXGLUE_ZIG:-$HOME/nxglue-deps/zig/$ZV/$HOSTARCH-linux/zig}
    [ -x "$ZIG" ] || die "no zig $ZV at $ZIG (tools/sdk/fetch-zig.sh; list ~/nxglue-deps in BUILDSLOT_SYNC)"
    [ "$("$ZIG" version)" = "$ZV" ] || die "$ZIG is zig $("$ZIG" version), shared/toolchain.mk pins $ZV"
    ZT=$ARCH-linux-gnu.$ZGLIBC; ZD=""
    # (Windows: the target defines of shared/toolchain.mk NXGLUE_WINDEFS; the module Makefiles that pick their own compiler
    # read NXGLUE_ZTARGET)
    [ "$OS" = windows ] && { ZT=x86_64-windows-gnu; ZD=" $(sed -n 's/^NXGLUE_WINDEFS *:\{0,1\}= *//p' shared/toolchain.mk)"; export NXGLUE_ZTARGET=$ZT; }
    CC_T="$ZIG cc -target $ZT$ZD"; CXX_T="$ZIG c++ -target $ZT$ZD"; AR_T="$ZIG ar"
    export NXGLUE_ZIG=$ZIG NXGLUE_TOOLCHAIN=zig
    CCV="$ZIG: zig $ZV ($("$ZIG" cc --version | head -1)), target $ZT"
else
    if [ "$ARCH" = "$HOSTARCH" ]; then CROSS=""; else CROSS="--target=$ARCH-linux-gnu${SYSROOT:+ --sysroot=$SYSROOT}"; fi
    CC_T="clang${CROSS:+ $CROSS}"; CXX_T="clang++${CROSS:+ $CROSS}"
    AR_T=$(command -v llvm-ar || echo ar)
    CCV="$(command -v clang): $(clang --version | head -1)"
fi
# glgen (the generator tool, not game or library code) keeps the libstdc++ toolchain main uses (system clang++, static
# libstdc++): glgen/names.cpp needs libstdc++'s abi::__cxa_demangle (GNU c++filt text); zig c++ links libc++, whose demangler differs
if [ "$ARCH" = "$HOSTARCH" ]; then GCROSS=""; else GCROSS="--target=$ARCH-linux-gnu${SYSROOT:+ --sysroot=$SYSROOT}"; fi
GLGEN_CXX="clang++${GCROSS:+ $GCROSS}"
# debug-info paths only (no code change): the bundle does not name the build machine's tree or OUT
MAP="-ffile-prefix-map=$ROOT=nxglue -ffile-prefix-map=$OUT=sdk"
libcpu_flags "$TC"; [ -z "$CPUF" ] || echo "mksdk: LIBCPU=$LIBCPU flags: $CPUF"
CF="-O2 -g $MAP${CPUF:+ $CPUF}"
J=${SDK_JOBS:-4}
mk() { env -u CC -u CXX -u CFLAGS make -j"$J" --no-print-directory "$@"; }
# gfx-host sets its own CFLAGS: a variant's flags reach it through CC / CXX from the environment (its Makefile appends
# the cross flags to them; HOSTCC / PROFILES_CC, the build-time tools, stay plain)
[ "$TC" = zig ] && { NVN_CC_V=$CC_T; NVN_CXX_V=$CXX_T; }
nvn_mk() { if [ -n "$CPUF" ]; then env -u CFLAGS CC="${NVN_CC_V:-clang} $CPUF" CXX="${NVN_CXX_V:-clang++} $CPUF" make -j"$J" --no-print-directory "$@"; else mk "$@"; fi; }
rm -rf "$S"; mkdir -p "$B" "$S"

# gfx-host (ARCH/SYSROOT/DEPS: its Makefile builds the cross flags itself)
nvn_mk -C modules/gfx-host ARCH=$ARCH B=$B/nh DEPS=$DEPS ${SYSROOT:+SYSROOT=$SYSROOT} \
   $B/nh/libgfxhost.a $B/nh/libgfxhost_port.a $B/nh/gen/procs.txt $( [ $ARCH = aarch64 ] && echo $B/nh/gen/procs-leaf.txt )
# sys-host (+ audio-host's two archives under $B/hh/audio-host) and audio-host's SDL3 back end
mk -C modules/sys-host B=$B/hh CC="$CC_T" CFLAGS="$CF" $B/hh/libsyshost.a
mk -C modules/audio-host B=$B/hh/audio-host CC="$CC_T" CFLAGS="$CF" SDL3_PREFIX=$DEPS \
   $B/hh/audio-host/libaudiohost.a $B/hh/audio-host/libaudiohost_core.a $B/hh/audio-host/libaudiohost_sdl.a
# the sys-host movie HLE archive (CONTRACTS 4.14): its own archive, the only part that needs FFmpeg (from DEPS). Built when
# the tree has the module and DEPS has FFmpeg headers; a bundle without it says so (a port that links it fails at its link).
MOVIE_A=""
if grep -q '^movie:' modules/sys-host/Makefile; then
    if mk -C modules/sys-host B=$B/hh CC="$CC_T" CFLAGS="$CF" DEPS=$DEPS FFMPEG=$DEPS $B/hh/libsyshost_movie.a > "$B/movie.log" 2>&1; then MOVIE_A=$B/hh/libsyshost_movie.a
    else tail -3 "$B/movie.log"; echo "mksdk: WARNING no libsyshost_movie.a (FFmpeg headers not in DEPS=$DEPS)"; fi
fi
# input-host (+ its SDL3 back end)
mk -C modules/input-host B=$B/ih CC="$CC_T" CFLAGS="$CF" SDL3_PREFIX=$DEPS $B/ih/libinputhost.a $B/ih/libinputhost_sdl.a
# core + core/rt (+ the bridge, against the same sys-host / audio-host / input-host headers)
mk -C core B=$B/core CC="$CC_T" AR="$AR_T" CFLAGS="$CF" SDL3_PREFIX=$DEPS $B/core/libnxglue.a
mk -C core/rt B=$B/nxrt CC="$CC_T" AR="$AR_T" CFLAGS="$CF" SDL3_PREFIX=$DEPS $B/nxrt/libnxglue_rt.a
mk -C core/rt B=$B/nxrt CC="$CC_T" AR="$AR_T" CFLAGS="$CF" SDL3_PREFIX=$DEPS SYSHOST_INC=$ROOT/modules/sys-host/include \
   AUDIOHOST_INC=$ROOT/modules/audio-host/include INPUTHOST_INC=$ROOT/modules/input-host/include $B/nxrt/libnxglue_rt_bridge.a
# core/port: the port entry (the library main(), CONTRACTS core/port), against the same module headers
mk -C core/port B=$B/nxport CC="$CC_T" AR="$AR_T" CFLAGS="$CF" SDL3_PREFIX=$DEPS SYSHOST_INC=$ROOT/modules/sys-host/include \
   GFXHOST_INC=$ROOT/modules/gfx-host/include PORT_CONFIG_DIR=$ROOT/core/port/config \
   AUDIOHOST_INC=$ROOT/modules/audio-host/include INPUTHOST_INC=$ROOT/modules/input-host/include \
   INPUTHOST_PROFILES=$ROOT/modules/input-host/profiles $B/nxport/libnxglue_port.a

# imgui (+ its SDL3 and Vulkan back ends) as one archive; core/port/config/config.c (the settings aggregator) into libnxglue_port_config.a
IM=modules/gfx-host/third_party/imgui; IMO=$B/imgui; mkdir -p $IMO
IMGUI_SRC="$IM/imgui.cpp $IM/imgui_draw.cpp $IM/imgui_tables.cpp $IM/imgui_widgets.cpp $IM/backends/imgui_impl_sdl3.cpp $IM/backends/imgui_impl_vulkan.cpp"
IMGUI_FLAGS="-O2 -g -std=c++17 ${IMGUI_DEFS:-} $MAP${CPUF:+ $CPUF} -I$IM -I$IM/backends -I$DEPS/include"
for f in $IMGUI_SRC; do o=$IMO/$(basename "${f%.cpp}").o
    [ "$o" -nt "$f" ] || $CXX_T $IMGUI_FLAGS -c "$f" -o "$o"; done
rm -f $B/libnxglue_imgui.a; $AR_T rcs $B/libnxglue_imgui.a $IMO/*.o
PC=core/port/config
$CC_T -O2 -g $MAP${CPUF:+ $CPUF} -I$PC -Imodules/gfx-host/include -Ishared/settings -Ishared/plat -c $PC/config.c -o $B/nh/port_config.o
# its own archive, not a member of libgfxhost_port.a: ports still compile their own runtime/config/config.c until their
# switch (most copies differ from main), and a shared member pulled for one symbol would clash with theirs
rm -f $B/libnxglue_port_config.a; $AR_T rcs $B/libnxglue_port_config.a $B/nh/port_config.o

# ---- 3. install: headers (one dir per part: the -I list ports had), archives, procs lists
put() { local d=$1; shift; mkdir -p "$S/include/$d"; cp -p "$@" "$S/include/$d/"; }
sdk_headers
mkdir -p "$S/lib"
for a in $B/core/libnxglue.a $B/nxrt/libnxglue_rt.a $B/nxrt/libnxglue_rt_bridge.a $B/nxport/libnxglue_port.a $B/nh/libgfxhost.a $B/nh/libgfxhost_port.a $B/libnxglue_port_config.a \
         $B/hh/libsyshost_objs.a $B/hh/audio-host/libaudiohost.a $B/hh/audio-host/libaudiohost_core.a \
         $B/hh/audio-host/libaudiohost_sdl.a $B/ih/libinputhost.a $B/ih/libinputhost_sdl.a $B/libnxglue_imgui.a $MOVIE_A; do
    cp -p "$a" "$S/lib/"; done
# libsyshost.a: the staging linker script with bare names (found through -L$(NXGLUE_SDK)/lib); NXGLUE_LIBS names the three
echo '/* libsyshost.a (nxglue SDK): sys-host + audio-host; NXGLUE_LIBS names the three archives, this script is for old link lines */' > "$S/lib/libsyshost.a"
echo 'GROUP ( libsyshost_objs.a libaudiohost.a libaudiohost_core.a )' >> "$S/lib/libsyshost.a"
# the FFmpeg 9 runtime the movie HLE dlopens (sys-host movie_sel.c step 3; owner 11-22 / 12-06: ship the bundled hardware-decode
# build): lib/ffmpeg/ = the plain build (DEPS/lib), lib/ffmpeg/ffmpeg-hw/ = the hardware-decode build (DEPS/lib/ffmpeg-hw: VA-API,
# Vulkan, NVDEC x86_64; V4L2 m2m, Vulkan aarch64), same sonames; + its LGPL text (DEPS/share/licenses). Not on the link path
# (a subfolder, sonames only). Ports package them with tools/nxglue-pkg.sh pkg_ffmpeg. A bundle with the movie archive needs both.
# Windows: the plain build's DLLs (DEPS/bin/av*-<n>.dll; no hardware-decode build yet, plan 2.6 D9) in lib/ffmpeg/
if [ -n "$MOVIE_A" ] && [ "$OS" = windows ]; then
    FFD=$S/lib/ffmpeg; mkdir -p "$FFD"
    for n in avutil avcodec avformat swscale; do
        dll=$(cd "$DEPS/bin" && ls $n-*.dll 2>/dev/null | head -1)
        [ -n "$dll" ] || die "DEPS=$DEPS has the FFmpeg headers but no bin/$n-*.dll (tools/ci/build-deps.sh --windows)"
        cp -p "$DEPS/bin/$dll" "$FFD/"; done
    cp -p "$DEPS/share/licenses/FFmpeg-LGPL-2.1.txt" "$FFD/"
elif [ -n "$MOVIE_A" ]; then
    FFD=$S/lib/ffmpeg; mkdir -p "$FFD/ffmpeg-hw"
    for n in avutil avcodec avformat swscale; do
        so=$(readelf -d "$DEPS/lib/lib$n.so" 2>/dev/null | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')
        [ -n "$so" ] && [ -e "$DEPS/lib/$so" ] || die "DEPS=$DEPS has the FFmpeg headers but no lib/lib$n.so (the plain FFmpeg 9 the movie HLE ships)"
        [ -e "$DEPS/lib/ffmpeg-hw/$so" ] || die "DEPS=$DEPS has no lib/ffmpeg-hw/$so (the hardware-decode FFmpeg 9, build-ffmpeg-hw.sh)"
        cp -L "$DEPS/lib/$so" "$FFD/$so"; cp -L "$DEPS/lib/ffmpeg-hw/$so" "$FFD/ffmpeg-hw/$so"
    done
    [ -f "$DEPS/share/licenses/FFmpeg-LGPL-2.1.txt" ] || die "DEPS=$DEPS has no share/licenses/FFmpeg-LGPL-2.1.txt (FFmpeg's COPYING.LGPLv2.1)"
    cp -p "$DEPS/share/licenses/FFmpeg-LGPL-2.1.txt" "$FFD/"
fi

# ---- 4. the guest-lifter: its headers (the runtime is header-only: guestlifter_rt.h, CONTRACTS r13, owner O1 11-21)
# into include/guestlifter, its generator + mk files + tools into tools/guest-lifter (tools/shipped.sh minus include/
# and src/); no source a port compiles. The NCE patcher's one assembly file is built into lib/ (aarch64).
GLS=$(cd modules/guest-lifter && sh tools/shipped.sh)
mkdir -p "$S/tools/guest-lifter"
(cd modules/guest-lifter && for f in $GLS; do case $f in
    include/*) d="$S/$f";; src/*) continue;; *) d="$S/tools/guest-lifter/$f";; esac
    mkdir -p "$(dirname "$d")"; cp -p "$f" "$d"; done)
# glgen's sources (modules/guest-lifter/glgen, glgen-home owner 11-22) go to tools/guest-lifter/glgen/ of the bundle: the mk
# hashes them into GAMELIB_ID and finds them there (GUESTLIFTER_GLGEN_DIR); the pin names them glgen/<f>
GGD=modules/guest-lifter/glgen; GGS=$(sh modules/guest-lifter/tools/glgen-shipped.sh "$PWD/$GGD")
for f in $GGS; do mkdir -p "$S/tools/guest-lifter/glgen/$(dirname "$f")"; cp -p "$GGD/$f" "$S/tools/guest-lifter/glgen/$f"; done
# the pin a vendored copy had (tools/vendor.sh format, the lifter's own paths): a port's GAMELIB_ID line greps it unchanged
LIFTER_VER=$(cat modules/guest-lifter/VERSION)
{ echo "# guest-lifter pin (nxglue SDK $VER): the bundle's include/guestlifter + tools/guest-lifter"; echo "version $LIFTER_VER"; echo "commit $COMMIT"
  (cd modules/guest-lifter && printf '%s\n' $GLS | LC_ALL=C sort | xargs sha256sum)
  (cd $GGD && printf '%s\n' $GGS | LC_ALL=C sort | xargs sha256sum | sed 's#  #  glgen/#'); } > "$S/tools/guest-lifter.pin"
LIFTER_ID=$(grep -E '^[0-9a-f]{64}  (guestlifter|include|src)/' "$S/tools/guest-lifter.pin" | sha256sum | cut -c1-64)
{ echo "// guestlifter_sdk_id.h (generated by tools/sdk/mksdk.sh): the bundle this lifter runtime came with"
  echo "#define GUESTLIFTER_SDK_VERSION \"$VER\""; echo "#define GUESTLIFTER_LIFTER_ID \"$LIFTER_ID\""; } > "$S/include/guestlifter/guestlifter_sdk_id.h"
if [ "$ARCH" = aarch64 ]; then
    mkdir -p $B/nce; $CC_T -c $MAP modules/guest-lifter/src/nce/nce_a64.S -o $B/nce/nce_a64.o
    $AR_T rcs "$S/lib/libguestlifter_nce.a" $B/nce/nce_a64.o
fi

# ---- 5. tools (built for this bundle's triple)
mkdir -p "$S/tools" "$S/mk"
# the same list as an X-macro include for core/rt/binders/nxglue_rt_nvn.h (the NVN binder: one HLE row per entry point)
{ echo "// gfxhost_procs.inc (generated by tools/sdk/mksdk.sh from gfx-host gen/procs.txt): GFXHOST_PROC(name) per entry point"
  sed "s/.*/GFXHOST_PROC(&)/" $B/nh/gen/procs.txt; } > "$S/include/gfx-host/gfxhost_procs.inc"
cp -p $B/nh/gen/procs.txt "$S/tools/procs.txt"; [ -f $B/nh/gen/procs-leaf.txt ] && cp -p $B/nh/gen/procs-leaf.txt "$S/tools/"
cp -p modules/gfx-host/tests/data/nvn_signatures.tsv "$S/tools/" 2>/dev/null || true
for t in modules/gfx-host/tools/gen_nce_adapters.sh modules/gfx-host/tools/gfxhost_procs.sh modules/gfx-host/tools/gen_a32_thunks.py; do
    [ -f "$t" ] && cp -p "$t" "$S/tools/"; done
cp -p modules/input-host/tools/gen_settings.sh "$S/tools/gen_settings.sh"
cp -p tools/sdk/verify_build.py "$S/tools/sdk-guard"; chmod +x "$S/tools/sdk-guard"
# the ports' library-move checks (make dup-deny / served-by-check): standalone scripts (dup_check --deny-only reads only the port tree)
cp -p tools/dup_check.py tools/served_by.sh "$S/tools/"
# the packaging helper ports source (pkg_fonts / pkg_licenses / pkg_lifter / pkg_ffmpeg: the copy logic lives here, not in ports)
cp -p tools/sdk/nxglue-pkg.sh "$S/tools/nxglue-pkg.sh"
# the launcher template (owner 12-07): generator + template (shell, any arch) and the --check probe built for this triple
# (dlopen()s SDL3 and the Vulkan loader: no link dependency); the app package's unit stage that uses them (make unit-stage)
mkdir -p "$S/tools/launcher"; cp -p tools/launcher/gen-launcher.sh tools/launcher/port-launcher.sh.in "$S/tools/launcher/"
cp -p tools/sdk/nxglue-stage.sh "$S/tools/nxglue-stage.sh"; chmod +x "$S/tools/nxglue-stage.sh" "$S/tools/launcher/gen-launcher.sh"
# the build-host tools (Linux bundles only; a Windows bundle's user takes them from NXGLUE_SDK_HOST, see the top)
if [ "$OS" = linux ]; then
$CC_T -O2 -Wall -Wextra $MAP -o "$S/tools/launcher/nxlprobe" tools/launcher/nxlprobe.c -ldl
$CC_T -O2 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -std=c11 $MAP -o "$S/tools/gamebuild" modules/guest-lifter/tools/gamebuild/gamebuild.c modules/guest-lifter/tools/gamebuild/gbos_posix.c   # (+ its OS file: the bundle triples are Linux)
cp -p modules/guest-lifter/tools/gamebuild/cpumap.tsv "$S/tools/cpumap.tsv"   # (gamebuild --cpu auto's map; a package's builder/ takes it: nxglue-stage.sh)
SB=tools/sdkbind; mkdir -p $B/sdkbind
mk -C $SB B=$B/sdkbind $B/sdkbind/sdkdiff_rt.inc
$CC_T -std=c11 -Wall -Wextra -Wpedantic -Werror -Wno-format-truncation -D_POSIX_C_SOURCE=200809L -O2 -g $MAP -I$SB -I$B/sdkbind \
    -Imodules/sys-host/include -Imodules/audio-host/include $SB/sdkbind.c $SB/nso_read.c $SB/thunk_gen.c $SB/tables.c \
    $B/hh/libsyshost_objs.a $B/hh/audio-host/libaudiohost.a $B/hh/audio-host/libaudiohost_core.a -lpthread -lm -o "$S/tools/sdkbind"
# the C++ generator (gen-cpp P3, CONTRACTS r12): mk/guestlifter.mk runs $(NXGLUE_SDK_HOST)/tools/glgen/glgen for make gen
# and glgen profile / modalias. GLGEN=<dir with glgen> copies a container build (make glgen); otherwise it is built here
# from modules/guest-lifter/glgen for this bundle's triple (tools/glgen-local.sh), libstdc++/libgcc static so the bundle's
# tools need no C++ runtime on the build box. No Python generator ships or runs (owner 11-21).
if [ -n "$GLGEN" ]; then [ -x "$GLGEN/glgen" ] || die "GLGEN=$GLGEN has no glgen"; cp -a "$GLGEN" "$S/tools/glgen"
else
    mkdir -p "$S/tools/glgen"
    sh modules/guest-lifter/tools/glgen-local.sh "$GLGEN_CXX $MAP -static-libstdc++ -static-libgcc" "$S/tools/glgen/glgen" modules/guest-lifter "$GGD"
    [ "$ARCH" = "$HOSTARCH" ] && { "$S/tools/glgen/glgen" profile --rev >/dev/null || die "the bundle glgen does not run (profile --rev)"; }
fi
fi   # (OS = linux: the build-host tools)

# ---- the Make fragment, pkg-config, CMake, licences, contracts
cp -p tools/sdk/nxglue-sdk.mk "$S/mk/nxglue.mk"; cp -p shared/toolchain.mk shared/zig-cc "$S/mk/"
# the generated-code flags probe (mk/shipped-flags.mk: the gate's [gate-flags] line): one copy for gate, developer and release
cp -p mk/shipped-flags.mk "$S/mk/shipped-flags.mk"
# the port skeleton (shape port-skeleton): mk/nxglue-port.mk, the unit build run in a port's folder (make -f), and the units it
# compiles in the port (src/port/: the lifter runtime implementing file, the movie binder, the game code library entry)
cp -p tools/sdk/nxglue-port.mk "$S/mk/nxglue-port.mk"; mkdir -p "$S/src/port"; cp -p core/port/skeleton/*.c "$S/src/port/"
# the Windows app resources (manifest; mk/nxglue-port.mk links src/port/windows/nxglue.rc into nxglue.exe)
[ "$OS" = windows ] && { mkdir -p "$S/src/port/windows"; cp -p core/port/windows/nxglue.rc core/port/windows/nxglue.manifest "$S/src/port/windows/"; }
for m in guestlifter gamebuild sdkbind; do printf '# mk/%s.mk (nxglue SDK): the lifter'"'"'s own file (mk/nxglue.mk includes it with NXGLUE_USE guest-lifter)\ninclude $(NXGLUE_SDK_HOST)/tools/guest-lifter/mk/%s.mk\n' $m $m > "$S/mk/$m.mk"; done
mkdir -p "$S/lib/pkgconfig" "$S/lib/cmake/nxglue" "$S/share/nxglue/licenses" "$S/share/nxglue/contracts"
for p in tools/sdk/pc/*.pc.in; do sed -e "s|@VERSION@|$VER|g" "$p" > "$S/lib/pkgconfig/$(basename "${p%.in}")"; done
sed -e "s|@VERSION@|$VER|g" tools/sdk/cmake/nxglueConfig.cmake.in > "$S/lib/cmake/nxglue/nxglueConfig.cmake"
printf 'set(PACKAGE_VERSION "%s")\nset(PACKAGE_VERSION_COMPATIBLE TRUE)\nif(PACKAGE_FIND_VERSION STREQUAL PACKAGE_VERSION)\n  set(PACKAGE_VERSION_EXACT TRUE)\nendif()\n' "$VER" > "$S/lib/cmake/nxglue/nxglueConfigVersion.cmake"
cp -p LICENSE THIRD_PARTY.md "$S/share/nxglue/"; cp -rp LICENSES/. "$S/share/nxglue/licenses/"
# the SDK diagnostics' generator list (shape sdk-rows e): sys-host syshost_diag.h SYSHOST_DIAG_NAMES, one mangled name per
# line, the names whose bodies the generator replaces with the entry's hle_<name> (core/port nxglue_port_a64.h). Read
# from the header at bundle time, so it cannot drift; a port's hle list = this list + its own extras.
mkdir -p "$S/share/nxglue/hle"
{ echo "# nxglue SDK $VER: the SDK diagnostics (sys-host syshost_diag.h SYSHOST_DIAG_NAMES), generated: do not edit"
  printf '#include "syshost_diag.h"\n#define NXGLUE_HLE_N(id, sym) sym\nSYSHOST_DIAG_NAMES(NXGLUE_HLE_N)\n' | \
    $CC_T -E -P -Imodules/sys-host/include -x c - | tr -s ' \t' '\n\n' | grep -E '^_Z'; } > "$S/share/nxglue/hle/diag_symbols.txt"
[ "$(grep -c '^_Z' "$S/share/nxglue/hle/diag_symbols.txt")" -ge 7 ] || die "share/nxglue/hle/diag_symbols.txt: no diag names"
cp -p $IM/LICENSE.txt "$S/share/nxglue/licenses/imgui-LICENSE.txt"
cp -p shared/third_party/zstd/LICENSE "$S/share/nxglue/licenses/zstd-BSD.txt"   # the vendored libzstd decoder (sys-host, gfx-host)
# the files ports used to keep in third_party/ (owner 11-21 "ports link the SDK only"): the menu fonts a port
# packages (share/nxglue/fonts, NXGLUE_FONTS_DIR) and the licence texts of the code the archives carry (SMAA, FSR 1,
# Ryujinx, Dear ImGui, the fonts; share/nxglue/licenses, NXGLUE_LICENSES_DIR)
NT=modules/gfx-host/third_party; mkdir -p "$S/share/nxglue/fonts"
cp -p $IM/misc/fonts/Roboto-Medium.ttf $IM/misc/fonts/MPLUS1p-Regular.ttf "$S/share/nxglue/fonts/"
# the app icon art (docs/logo, owner 12-16): the app launcher table (tools/ports/app.sh) names it in the bundle, gen-launcher.sh --stage writes APPDIR/nxglue.png + .DirIcon
mkdir -p "$S/share/nxglue/icons"; cp -p docs/logo/nxglue-appicon-256.png "$S/share/nxglue/icons/"
cp -p $NT/smaa/LICENSE.txt "$S/share/nxglue/licenses/SMAA-MIT.txt"; cp -p $NT/fsr1-LICENSE.txt "$S/share/nxglue/licenses/AMD-FSR1-MIT.txt"
cp -p $NT/ryujinx-LICENSE.txt "$S/share/nxglue/licenses/Ryujinx-MIT.txt"; cp -p $IM/misc/fonts/Roboto-LICENSE.txt "$S/share/nxglue/licenses/Roboto-Apache-2.0.txt"
for c in CONTRACTS.md core/CONTRACTS.md core/rt/CONTRACTS.md modules/gfx-host/docs/CONTRACTS.md modules/sys-host/CONTRACTS.md \
         modules/audio-host/CONTRACTS.md modules/input-host/CONTRACTS.md modules/guest-lifter/CONTRACTS.md; do
    [ -f "$c" ] && cp -p "$c" "$S/share/nxglue/contracts/$(echo "${c%/CONTRACTS.md}" | sed 's|^CONTRACTS.md$|nxglue|; s|/docs$||; s|.*/||').md"; done
echo "$VER" > "$S/VERSION"
# mk/sdk-vars.mk: the manifest's values as make variables (no python at make time)
{ echo "# mk/sdk-vars.mk (generated by tools/sdk/mksdk.sh)"
  echo "NXGLUE_SDK_VERSION := $VER"; echo "NXGLUE_SDK_COMMIT := $COMMIT"; echo "NXGLUE_SDK_TRIPLE := $TRIPLE"
  [ -n "$LIBCPU" ] && { echo "NXGLUE_SDK_LIBCPU := $LIBCPU"; echo "NXGLUE_SDK_CPUFLAGS := $CPUF"; }
  echo "NXGLUE_SDK_BUNDLE_LOCAL := $([ "$SDK_LOCAL" = 1 ] && echo 1 || echo 0)"
  echo "GUESTLIFTER_LIFTER_ID := $LIFTER_ID"; echo "GUESTLIFTER_SDK_VERSION := $LIFTER_VER"
  sh tools/version_sync.sh --table | awk 'NR > 1 && $3 == "NXGLUE_ABI" { print "NXGLUE_SDK_ABI := " $4 }'   # the one library version (S2L F2)
} > "$S/mk/sdk-vars.mk"
# mk/sdk-target.mk (a cross bundle only, read by mk/nxglue.mk before toolchain.mk picks the compiler): its units and the app
# compile and link for the bundle's target, whatever the build host is
[ "$OS" = windows ] && printf '# mk/sdk-target.mk (generated by tools/sdk/mksdk.sh)\nNXGLUE_ZTARGET ?= %s\n' "$ZT" > "$S/mk/sdk-target.mk"

# ---- 6. SDK.json (+ files sha256), then the reproducible tarball
ABI=$(sh tools/version_sync.sh --table)
# (CCV: set with the compilers, section 2)
SDK_BUILT=$(git log -1 --format=%cI 2>/dev/null || echo "${SDK_BUILT_IN:-unknown}") python3 -I "$D/manifest.py" "$S" "$VER" "$COMMIT" "$TRIPLE" "$CCV" "$CC_T" "$CF" "${SYSROOT:-}" "$DEPS" "$LIFTER_VER" "$LIFTER_ID" <<<"$ABI"
TAR=$OUT/$NAME.tar.zst
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --format=gnu -C "$OUT" -cf - "$NAME" | zstd -q -19 -T1 -f -o "$TAR"
(cd "$OUT" && sha256sum "$NAME.tar.zst" > "$NAME.tar.zst.sha256")
cp -p "$S/SDK.json" "$OUT/$NAME.SDK.json"; echo "$NAME" > "$OUT/latest-$TV"
echo "mksdk: ok $TAR $(cut -c1-12 "$TAR.sha256") lifter_id ${LIFTER_ID:0:16} ($(du -sh "$S" | cut -f1) unpacked, $(du -h "$TAR" | cut -f1) packed)"
