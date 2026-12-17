#!/bin/bash
# tools/sdk/fetch-zig.sh [<arch>[-<os>]...]: put the pinned zig (shared/toolchain.mk NXGLUE_ZIG_VERSION) at
# $NXGLUE_DEPS/zig/<version>/<arch>-<os>/zig (Windows: zig.exe; default NXGLUE_DEPS=~/nxglue-deps, arch = this
# machine's, os linux), checked against the sha256 from ziglang.org/download/index.json. <os>: linux (.tar.xz) or
# windows (.zip: the Windows-host compiler, for a Windows build box and the Windows builder kit; windows-android plan
# P3). The folder is portable (one static binary + lib/): list ~/nxglue-deps in BUILDSLOT_SYNC and the DeskMini/closet
# slots get it. Idempotent. SPDX-License-Identifier: MIT
set -euo pipefail
ZV=0.17.0
DEPSD=${NXGLUE_DEPS:-$HOME/nxglue-deps}
zsha() { case $1 in  # (ziglang.org/download/index.json, 0.17.0; the same pins as modules/guest-lifter/tools/gamebuild/builder.sh)
    x86_64-linux)    echo 1cbe9df9f27e6b78d14ccbca43b6703a404ef79ef1c463de901d7f088d4e2026;;
    aarch64-linux)   echo 9e8d11661d4ae3bd57702a3832781e23ad151dde5798e16a5ccd503f65234ff8;;
    x86_64-windows)  echo b5663f69581dcf391293fbf16c06cb80d81d806545ce618b4d0bab7f0eb8c428;;
    aarch64-windows) echo 0a59d91fa1cb40cf068e9b0954434ce973500c7a2ea749f1e01af62cdab52d26;;
    *) echo "fetch-zig: no pin for $1" >&2; exit 2;; esac; }
unzip_to() {  # <zip> <dir>
    if command -v unzip > /dev/null; then unzip -q "$1" -d "$2"; else bsdtar -xf "$1" -C "$2"; fi; }
[ $# -gt 0 ] || set -- "$(uname -m | sed 's/^arm64$/aarch64/')"
for a in "$@"; do
    case $a in *-*) t=$a;; *) t=$a-linux;; esac
    case $t in *-windows) ext=zip exe=.exe;; *) ext=tar.xz exe=;; esac
    zsha "$t" > /dev/null
    n=zig-$t-$ZV; dst=$DEPSD/zig/$ZV/$t
    if [ -f "$dst/zig$exe" ] && { [ -n "$exe" ] || [ "$("$dst/zig" version)" = "$ZV" ]; }; then echo "fetch-zig: $dst/zig$exe ($ZV) present"; continue; fi
    mkdir -p "$DEPSD/src" "$DEPSD/zig/$ZV"
    if [ ! -f "$DEPSD/src/$n.$ext" ]; then
        curl -fsL --proto '=https' -o "$DEPSD/src/$n.$ext.part" "https://ziglang.org/download/$ZV/$n.$ext"
        mv "$DEPSD/src/$n.$ext.part" "$DEPSD/src/$n.$ext"
    fi
    [ "$(sha256sum < "$DEPSD/src/$n.$ext" | cut -d' ' -f1)" = "$(zsha "$t")" ] || { echo "fetch-zig: $n.$ext sha256 mismatch" >&2; exit 1; }
    rm -rf "$DEPSD/zig/$ZV/$n" "$dst.tmp"
    if [ "$ext" = zip ]; then unzip_to "$DEPSD/src/$n.$ext" "$DEPSD/zig/$ZV"; else tar -xJf "$DEPSD/src/$n.$ext" -C "$DEPSD/zig/$ZV"; fi
    mv "$DEPSD/zig/$ZV/$n" "$dst.tmp" && mv "$dst.tmp" "$dst"
    # (a Windows compiler does not run here: its version is the pin's)
    if [ -n "$exe" ]; then echo "fetch-zig: $dst/zig$exe ($ZV, sha256 pinned)"; else echo "fetch-zig: $dst/zig ($("$dst/zig" version))"; fi
done
