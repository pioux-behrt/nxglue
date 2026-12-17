#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/nxglue-stage.sh (nxglue SDK bundle; source tools/sdk/nxglue-stage.sh): one port unit of the app's Linux package AppDir,
# with the BUILT app executable (owner 12-07 launcher template: a port keeps only its typed tables; owner 12-05: a package
# holds build outputs only, never a library checkout; owner 12-13: no package of a port alone, every unit is in the one app).
# No build here. tools/ports/app.sh APP_STAGE calls it once per unit through the skeleton (make unit-stage, mk/nxglue.mk).
#
# usage: nxglue-stage.sh --appdir A --exe E --profile P --unit CODE [--deps PREFIX] [--zig DIR] [--lifter a64|a32]
#                        [--gamelib-src "FILE ..."] [--files "FILE ..."] [--probe-bin FILE] [--kit gamebuild.profile] [--builder DIR]
#   --unit CODE  the port unit (ports-in-monorepo U2): the AppDir is added to, not made afresh; the executable is the app's
#             (the profile's [launcher] port must be CODE); the unit's own files go to usr/share/nxglue/ports/CODE/
#             (nxglue.profile, gamelib-src/, gamebuild.profile + gamebuild-src/, --files), where the app reads them for that
#             unit (core/port nxglue_app_unit_dir); its launcher is nxglue-CODE.desktop (+ icon). The app's AppRun and the
#             game-data plug-in are app.sh's.
#   usr/bin   the executable (debug info stripped, symbols kept; the first unit copies it), the menu fonts,
#             glgen/ + gamelib-src/ (the setup page's game code build: the bundle's generator and CPU headers + --gamelib-src,
#             the port's entry / HLE list), builder/ (the setup page's game code builder: --builder, else the bundle's gamebuild,
#             sdkbind, glgen, cpumap.tsv + --zig packed as zig.tar.xz; no --zig = no compiler, a warning), gamebuild.profile + gamebuild-src/
#             (--kit: the game-code kit; its id must be the executable's GAMELIB_ID),
#             licenses/ (the bundle's texts + nxglue + lifter + Zig + deps), nxlprobe (the launcher's --check probe)
#   usr/lib   the DT_NEEDED libraries found in --deps PREFIX/lib, recursively (glibc, libstdc++, libgcc_s, the Vulkan loader and
#             the GPU drivers stay the system's), + FFmpeg 9 when the binary has the movie HLE (tools/nxglue-pkg.sh pkg_ffmpeg)
#   nxglue-CODE.desktop, icon   generated from the launcher template and the profile's [launcher] table
#             (tools/launcher/gen-launcher.sh --stage --unit): no port-owned launcher, AppRun or .desktop file
# Exit 0 staged; 1 failed (reason printed); 2 usage. Env NXGLUE_SDK (required).
set -euo pipefail
die() { echo "nxglue-stage: $*" >&2; exit "${2:-1}"; }
: "${NXGLUE_SDK:?NXGLUE_SDK: the nxglue SDK bundle}"
A= EXE= PROF= DEPS= ZIG= LIFTER=a64 GLS= FILES= PROBE= KIT= BLD= UNIT=
while [ $# -gt 0 ]; do
  [ $# -ge 2 ] || die "option $1 needs a value" 2
  case $1 in
    --appdir) A=$2 ;; --exe) EXE=$2 ;; --profile) PROF=$2 ;; --deps) DEPS=$2 ;; --zig) ZIG=$2 ;; --lifter) LIFTER=$2 ;;
    --gamelib-src) GLS=$2 ;; --files) FILES=$2 ;; --probe-bin) PROBE=$2 ;; --kit) KIT=$2 ;; --builder) BLD=$2 ;; --unit) UNIT=$2 ;;
    *) die "unknown option $1" 2 ;;
  esac; shift 2
done
[ -n "$A" ] && [ -n "$EXE" ] && [ -n "$PROF" ] && [ -n "$UNIT" ] || die "need --appdir, --exe, --profile and --unit" 2
[ -x "$EXE" ] || die "no executable $EXE"
[ -f "$PROF" ] || die "no profile $PROF"
case $LIFTER in a64|a32) ;; *) die "--lifter a64 or a32" 2 ;; esac
T=$NXGLUE_SDK/tools
. "$T/nxglue-pkg.sh"
N=$(basename "$EXE")
lkey() { awk -v k="$1" '/^[ \t]*\[/ { s = tolower($0); gsub(/[ \t\[\]]/, "", s); next } s == "launcher" && $0 ~ "^[ \t]*" k "[ \t]*=" { v = $0; sub(/^[^=]*=[ \t]*/, "", v); sub(/[ \t]+#.*$/, "", v); sub(/[ \t]+$/, "", v); print v; exit }' "$PROF"; }
U=$A/usr/bin
# the profile's [launcher] port names the unit; the executable is the app's
lp=$(lkey port); [ "$lp" = "$UNIT" ] || die "$PROF [launcher] port = '${lp:-<none>}', the unit is $UNIT (a port's launcher table names its code)"
UD=$A/usr/share/nxglue/ports/$UNIT
rm -rf "$UD" && mkdir -p "$U" "$A/usr/lib" "$UD"
[ "$EXE" -ef "$U/$N" ] || cp "$EXE" "$U/"
cp "$PROF" "$UD/nxglue.profile"   # (the app hands the unit's profile to the libraries: core/port nxglue_port_unit_dir)
if command -v llvm-strip >/dev/null; then llvm-strip --strip-debug "$U/$N"; else echo "nxglue-stage: no llvm-strip: $N keeps its debug info"; fi
pkg_fonts "$U"
for f in $FILES; do [ -f "$f" ] || die "--files: no $f"; cp "$f" "$UD/"; done
pkg_lifter "$U/glgen" "$UD/gamelib-src" $( [ "$LIFTER" = a32 ] && echo a32 )
for f in $GLS; do [ -f "$f" ] || die "--gamelib-src: no $f"; cp "$f" "$UD/gamelib-src/"; done
D=$U/licenses; mkdir -p "$D"
pkg_licenses "$D"
if [ -n "$ZIG" ]; then [ -x "$ZIG/zig" ] || die "--zig $ZIG has no zig"; [ -f "$ZIG/LICENSE" ] && cp "$ZIG/LICENSE" "$D/Zig-MIT.txt"; fi
# the setup page's game code phase (core/binders/nxglue_setup.h): <exe dir>/builder/bin/gamebuild --profile <exe dir>/gamebuild.profile.
# builder/: --builder (a guest-lifter `make builder` folder), else this bundle's gamebuild + sdkbind (bin/), glgen (glgen/),
# cpumap.tsv and --zig (slimmed + packed: zig.tar.xz), with a VERSION (tools/gamebuild/builder.sh keys). The kit: --kit's gamebuild.profile and
# the gamebuild-src/ folder beside it; its id must be this executable's GAMELIB_ID (the app loads no library of another id).
BD=$U/builder
if [ -f "$BD/VERSION" ]; then
  echo "nxglue-stage: builder/ already staged (an earlier unit of this app)"
elif [ -n "$BLD" ]; then
  [ -x "$BLD/bin/gamebuild" ] && [ -x "$BLD/glgen/glgen" ] && [ -f "$BLD/VERSION" ] || die "--builder $BLD: no bin/gamebuild, glgen/glgen or VERSION (make builder output)"
  { [ -f "$BLD/zig.tar.xz" ] || [ -x "$BLD/zig/zig" ]; } || die "--builder $BLD has no zig.tar.xz or zig/"
  cp -R "$BLD" "$BD"
else
  for f in tools/gamebuild tools/sdkbind tools/glgen/glgen tools/cpumap.tsv tools/guest-lifter/VERSION; do
    [ -e "$NXGLUE_SDK/$f" ] || die "the bundle has no $f (builder/ for the setup page; an older bundle: rebuild it, or give --builder)"; done
  mkdir -p "$BD/bin" "$BD/glgen" "$BD/licenses"
  cp "$T/gamebuild" "$T/sdkbind" "$BD/bin/"; cp "$T/glgen/glgen" "$BD/glgen/"; cp "$T/cpumap.tsv" "$BD/"
  cp "$NXGLUE_SDK/tools/guest-lifter/LICENSE" "$BD/licenses/guest-lifter-MIT.txt"
  zv=x
  if [ -n "$ZIG" ]; then cp -R "$ZIG" "$BD/zig"; [ -f "$ZIG/LICENSE" ] && cp "$ZIG/LICENSE" "$BD/licenses/zig-MIT.txt"
    zv=$("$ZIG/zig" version 2>/dev/null || echo "$ZIG" | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | tail -1); zv=${zv:-x}
    # slimmed and packed as builder.sh does (C for Linux only; zig.tar.xz, which gamebuild unpacks once per machine)
    L=$BD/zig/lib
    for d in "$L"/libc/include/*; do basename "$d" | grep -qE 'linux|glibc' || rm -rf "$d"; done
    for d in "$L"/libc/*; do n=$(basename "$d"); [ "$n" = include ] || [ "$n" = glibc ] || rm -rf "$d"; done
    rm -rf "$L/libcxx" "$L/libcxxabi" "$L/libtsan" "$L/docs" "$BD/zig/doc" "$L/lldb"
    tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 -C "$BD" -cf - zig | xz -6 -T"${PKG_XZ_THREADS:-4}" > "$BD/zig.tar.xz"
    xz -t "$BD/zig.tar.xz" && rm -rf "$BD/zig"
  else echo "nxglue-stage: warning: no --zig: builder/ has no compiler for the setup page (gate staging only)"; fi
  case $(readelf -h "$EXE" 2>/dev/null | sed -n 's/^ *Machine: *//p') in *AArch64*) ba=aarch64;; *X86-64*) ba=x86_64;; *) ba=unknown;; esac
  { echo "nxbuilder   = 1"; echo "arch        = $ba"; echo "os          = linux"; echo "zig         = $zv"
    echo "gamebuild   = $(sed -n 's/^#define GAMEBUILD_VERSION "\(.*\)".*/\1/p' "$NXGLUE_SDK/tools/guest-lifter/tools/gamebuild/gamebuild.c" 2>/dev/null)"
    echo "glgen       = bundle $(cat "$NXGLUE_SDK/VERSION")"; echo "guest-lifter = $(cat "$NXGLUE_SDK/tools/guest-lifter/VERSION")"
    echo "source      = nxglue SDK bundle $(cat "$NXGLUE_SDK/VERSION")"; } > "$BD/VERSION"
fi
if [ -n "$KIT" ]; then
  [ -f "$KIT" ] && [ -d "$(dirname "$KIT")/gamebuild-src" ] || die "--kit $KIT: no such gamebuild.profile, or no gamebuild-src/ beside it"
  kid=$(sed -n 's/^id *= *\([0-9a-f]*\) *$/\1/p' "$KIT" | head -1)
  [[ $kid =~ ^[0-9a-f]{16}$ ]] || die "--kit $KIT: no 16-hex id line"
  grep -aq "$kid" "$EXE" || die "--kit $KIT: id $kid is not the GAMELIB_ID of $N (a library built from this kit would be refused)"
  cp "$KIT" "$UD/gamebuild.profile"; cp -R "$(dirname "$KIT")/gamebuild-src" "$UD/gamebuild-src"
else echo "nxglue-stage: warning: no --kit: no gamebuild.profile, the setup page cannot build the game code (non-skeleton port)"; fi
if [ -n "$DEPS" ] && [ -d "$DEPS/share/licenses" ]; then cp "$DEPS"/share/licenses/* "$D/" 2>/dev/null || true
else echo "nxglue-stage: no deps licence texts ($DEPS/share/licenses): dependency licences not staged (gate staging only)"; fi

# libraries: what the app needs (DT_NEEDED, recursively) that --deps provides; anything else must be a base system library
needed() { readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
rpath() { if command -v patchelf >/dev/null; then patchelf --set-rpath "$1" "$2"; else echo "nxglue-stage: no patchelf: $(basename "$2") keeps its rpath"; fi; }
SYSTEM_LIBS='^(libc|libm|libdl|libpthread|librt|libresolv|libstdc\+\+|libgcc_s|libvulkan|libatomic)\.so|^ld-linux|^linux-vdso'
if [ -n "$DEPS" ]; then
  todo=("$U/$N")
  while [ ${#todo[@]} -gt 0 ]; do
    f=${todo[0]}; todo=("${todo[@]:1}")
    for n in $(needed "$f"); do
      [ -e "$A/usr/lib/$n" ] && continue
      if [ -e "$DEPS/lib/$n" ]; then cp -L "$DEPS/lib/$n" "$A/usr/lib/$n"; rpath '$ORIGIN' "$A/usr/lib/$n"; todo+=("$A/usr/lib/$n")
      elif ! [[ $n =~ $SYSTEM_LIBS ]]; then die "$(basename "$f") needs $n, neither in --deps nor a base system library"; fi
    done
  done
  rpath '$ORIGIN/../lib' "$U/$N"
else echo "nxglue-stage: no --deps: no libraries bundled"; fi
pkg_ffmpeg "$U/$N" "$A/usr/lib" "$D"
if ls "$A/usr/lib" | grep -iE 'x264|x265|xvid|postproc|vulkan'; then die "a library that must not ship (GPL codec / Vulkan loader)"; fi
if find "$A" -name '*.a' -o -name '*.o' | grep -q .; then die "static archives / objects inside"; fi

# the unit's launcher: .desktop + icon + probe, from the template and the profile's [launcher] table
"$T/launcher/gen-launcher.sh" --profile "$PROF" --stage "$A" --exe-dir usr/bin ${PROBE:+--probe-bin "$PROBE"} --binary "$N" --unit "$UNIT"
echo "nxglue-stage: $A ($N, unit $UNIT; bundled: $(ls "$A/usr/lib" | tr '\n' ' '))"
