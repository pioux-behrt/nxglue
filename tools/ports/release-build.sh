#!/bin/bash
# tools/ports/release-build.sh <out dir> <version>: the release build of the app for THIS machine's arch (ports-in-monorepo 9.3,
# step R2). .github/workflows/release.yml runs it on a GitHub-hosted runner of each arch (native, never QEMU); it runs the same
# on a dev box. Steps: the pinned zig (tools/sdk/fetch-zig.sh), the SDK bundle (make sdk, the gate's recipe), the app over every
# `ship` row of ports/ship.tsv (tools/ports/app.sh with APP_STAGE: the gate's PKG staging), then the assets:
#   nxglue-<version>-linux-<arch>.tar.zst   the AppDir as folder nxglue-<version>-linux-<arch>/ (boards: unpack into the ports folder)
#   nxglue-<version>-linux-<arch>.AppImage  the same tree as an AppImage (appimagetool pinned by sha256, runs extracted: no FUSE)
#   release-notes-<arch>.md                 shipped / held ports and the GNU build id of each executable (the run-ident exe_bid)
# Every asset is deny-scanned before it is written: no game code or data (*.nso *.nca *.nacp *.npdm *.keys icon_*.dat *_game.so,
# generated/ trees), no .a / .o. CI has no dump, so no game library can be built (the skeleton builds one only from generated
# sources). Never runs make gen, a game-library link, a smoke or a bench.
# The app package carries the game-data plug-in built from its own repo at tools/ports/gamedata-pkg.pin (owner 12-12; never keys).
# Env: DEPS (required: the deps prefix, tools/ci/build-deps.sh), NXGLUE_GAMEDATA_PKG_SRC (required: a clone of the plug-in repo
# holding the pinned commit; CI: tools/ports/gamedata-pkg.sh fetch), NXGLUE_DEPS (zig home, default ~/nxglue-deps), SDK_LOCAL=1 (a
# dirty tree on a dev box), PORTS (default: the ship rows), RELEASE_APPIMAGE=0 (tarball only). Exit non-zero on any failed step.
# SPDX-License-Identifier: MIT
set -euo pipefail
OUT=${1:?usage: release-build.sh <out dir> <version>}; VER=${2:?usage: release-build.sh <out dir> <version>}
cd "$(dirname "$0")/../.."
TOP=$PWD
ARCH=$(uname -m | sed 's/^arm64$/aarch64/')
: "${DEPS:?release-build: DEPS=<deps prefix> (tools/ci/build-deps.sh)}"
: "${NXGLUE_GAMEDATA_PKG_SRC:?release-build: NXGLUE_GAMEDATA_PKG_SRC=<clone of the game-data plug-in repo> (tools/ports/gamedata-pkg.sh fetch <dir>)}"
export NXGLUE_GAMEDATA_PKG_SRC
DEPS=$(cd "$DEPS" && pwd)
OUT=$(mkdir -p "$OUT" && cd "$OUT" && pwd)
NAME=nxglue-$VER-linux-$ARCH
W=$OUT/work-$ARCH; rm -rf "$W"; mkdir -p "$W"
say() { echo "release-build: $*"; }
die() { echo "release-build: $*" >&2; exit 1; }
# ---- zig + SDK bundle
ZV=$(sed -n 's/^NXGLUE_ZIG_VERSION := //p' shared/toolchain.mk)
tools/sdk/fetch-zig.sh "$ARCH"
ZIGD=${NXGLUE_DEPS:-$HOME/nxglue-deps}/zig/$ZV/$ARCH-linux
[ -x "$ZIGD/zig" ] || die "no zig at $ZIGD"
say "sdk ($ARCH)"
NXGLUE_ZIG="$ZIGD/zig" make sdk TRIPLE="$ARCH-linux" DEPS="$DEPS" OUT="$W/sdk" ${SDK_LOCAL:+SDK_LOCAL=$SDK_LOCAL} > "$W/sdk.log" 2>&1 \
  || { tail -40 "$W/sdk.log"; die "make sdk failed (log $W/sdk.log)"; }
SDK=$W/sdk/$(cat "$W/sdk/latest-$ARCH-linux")
[ -f "$SDK/mk/nxglue-port.mk" ] || die "no SDK bundle in $W/sdk"
say "sdk $(basename "$SDK")"
# ---- the app + its AppDir (the gate's make values for a native build: SHADERC only)
A=$W/AppDir
say "app + app-stage (ports: ${PORTS:-ship rows})"
ARCH=$ARCH NXGLUE_SDK="$SDK" DEPS="$DEPS" APP_B="$W/app" APP_STAGE="$A" PKG_DEPS="$DEPS" PKG_ZIG="$ZIGD" \
  bash tools/ports/app.sh SHADERC=-lshaderc_shared > "$W/app.log" 2>&1 || { tail -40 "$W/app.log"; die "app build/stage failed (log $W/app.log)"; }
grep -a '^app\(-stage\)\?:' "$W/app.log" || true
[ -x "$A/AppRun" ] && [ -d "$A/usr/bin" ] || die "app-stage made no AppDir"
[ -f "$A/usr/bin/plugins/nxglue-gamedata-pkg.so" ] || die "app-stage put no game-data plug-in in usr/bin/plugins/"
# ---- deny scan (the whole tree, before anything is packed)
deny='\.(nso|nca|nacp|npdm|keys|a|o)$|(^|/)icon_[^/]*\.dat$|_game\.so(\.id)?$|(^|/)generated(/|$)'
bad=$(cd "$A" && find . \( -type f -o -type l \) | grep -E "$deny" || true)
[ -z "$bad" ] || { echo "$bad" | head -20 >&2; die "deny scan: game-derived or static files in the AppDir"; }
say "deny scan: clean ($(cd "$A" && find . -type f | wc -l) files)"
# ---- release notes fragment
{ echo "### linux-$ARCH"
  echo; echo "| executable | GNU build id |"; echo "|---|---|"
  echo "| nxglue | $(readelf -n "$A/usr/bin/nxglue" | sed -n 's/.*Build ID: *//p' | head -1) |"
  echo; bash tools/ports/games-doc.sh --notes $(ls "$A/usr/share/nxglue/ports")
  gp=$(sed -n "s/^key //p" "$W/app/gamedata-pkg/build.txt"); echo; echo "Game-data plug-in: nxglue-gamedata-pkg (MIT, its own repo) in usr/bin/plugins/: $gp"
  held=$(awk -F'\t' '!/^#/ && $1 != "code" && $2 == "held" {printf "%s (%s); ", $1, $3}' ports/ship.tsv)
  echo; echo "Held (not in this release): ${held:-none}"
  echo; echo "Built from $(git rev-parse HEAD 2>/dev/null || echo unknown), SDK $(basename "$SDK")."; } > "$OUT/release-notes-$ARCH.md"
# ---- tarball
rm -rf "$W/pack"; mkdir -p "$W/pack"; cp -a "$A" "$W/pack/$NAME"
( cd "$W/pack" && find "$NAME" \( -type f -o -type l -o -type d \) | LC_ALL=C sort | \
  tar --no-recursion -cf - -T - --owner=0 --group=0 --numeric-owner | zstd -T0 -19 -q -o "$OUT/$NAME.tar.zst" )
tar --zstd -tf "$OUT/$NAME.tar.zst" | grep -E "$deny" && die "deny scan: the tarball lists a denied file"
say "$OUT/$NAME.tar.zst ($(du -m "$OUT/$NAME.tar.zst" | cut -f1) MB)"
# ---- AppImage: the same tree; appimagetool needs exactly one .desktop at the root, so the per-port entries move to
# usr/share/applications/ inside the image (the AppImage's own entry = the app's nxglue.desktop from the launcher template)
[ "${RELEASE_APPIMAGE:-1}" = 1 ] || exit 0
AI=$W/AppImageDir; cp -a "$A" "$AI"; mkdir -p "$AI/usr/share/applications"
for d in "$AI"/nxglue-*.desktop; do [ -f "$d" ] && mv "$d" "$AI/usr/share/applications/"; done
nd=$(ls "$AI"/*.desktop 2>/dev/null | wc -l)
[ "$nd" = 1 ] || die "AppImage: $nd .desktop files at the AppDir root after moving the per-port ones (want the app's one)"
ic=$(sed -n 's/^Icon=//p' "$AI"/*.desktop | head -1)
# an AppImage needs an icon: the app launcher table (tools/ports/app.sh) names the bundle's nxglue-appicon-256.png, so a missing one is a build break
[ -n "$ic" ] && [ -f "$AI/$ic.png" ] || die "AppImage: the app AppDir has no icon ($AI/${ic:-?}.png): tools/ports/app.sh icon row / SDK share/nxglue/icons"
[ -e "$AI/.DirIcon" ] || ln -s "$ic.png" "$AI/.DirIcon"
C=${XDG_CACHE_HOME:-$HOME/.cache}/nxglue-appimage; mkdir -p "$C"
fetch() { [ -f "$C/$2" ] || curl -fsSL --retry 3 --proto '=https' -o "$C/$2" "$1"
  echo "$3  $C/$2" | sha256sum -c --quiet || { rm -f "$C/$2"; die "$2: wrong sha256"; }; }
case $ARCH in
  x86_64) fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage appimagetool-x86_64.AppImage ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
          fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 runtime-x86_64 2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
  aarch64) fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-aarch64.AppImage appimagetool-aarch64.AppImage f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158
          fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-aarch64 runtime-aarch64 00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
esac
chmod +x "$C/appimagetool-$ARCH.AppImage"
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=$ARCH "$C/appimagetool-$ARCH.AppImage" --no-appstream --runtime-file "$C/runtime-$ARCH" "$AI" "$OUT/$NAME.AppImage" > "$W/appimage.log" 2>&1 \
  || { tail -20 "$W/appimage.log"; die "appimagetool failed"; }
say "$OUT/$NAME.AppImage ($(du -m "$OUT/$NAME.AppImage" | cut -f1) MB)"
