#!/bin/bash
# tools/ports/gamedata-pkg.sh: the game-data plug-in the app package carries (owner 12-12 "bundle the plugin").
# The plug-in is its own MIT repo (tools/ports/gamedata-pkg.pin: repo + commit); this tree holds no plug-in code, only the pin
# and this build step (the core stays free of package code, design gamedata-vfs s11). SPDX-License-Identifier: MIT
#   gamedata-pkg.sh fetch <dir>                  clone the pinned commit into <dir> (CI; GAMEDATA_PKG_SSH_KEY = a read-only
#                                                deploy key's private text, else git's own credentials)
#   gamedata-pkg.sh build <src> <target> <out>   build the pinned commit of the clone <src> for <target> into <out>:
#                                                <plug-in file>, LICENSE, THIRD_PARTY.md, build.txt. <target>:
#                                                x86_64 | aarch64 (Linux, the glibc floor): nxglue-gamedata-pkg.so;
#                                                x86_64-windows (x86_64-windows-gnu): nxglue-gamedata-pkg.dll + COPYING.mingw-w64.txt
#                                                (the mingw-w64 start-up code linked into it), for the app's plugins\ folder;
#                                                aarch64-android (aarch64-linux-android.30 against the NDK sysroot slice, as
#                                                the libraries: shared/zig-cc --libc): libnxglue-gamedata-pkg.so for the APK's
#                                                lib/arm64-v8a/ (the installer extracts only lib*.so; sys-host's loader looks
#                                                for the lib prefix in the native library folder)
# build takes the commit out of <src> with git archive (the clone's own checkout and working files never matter), builds it with
# the pinned zig (Linux: for the glibc floor, shared/toolchain.mk), runs its own tests when <target> is this machine's, and checks that its
# vendored ABI header is byte-identical to this tree's (a header change here needs a new plug-in commit and pin). <out> is reused
# when its build.txt names the same commit, arch and zig. Zig: PKG_ZIG=<zig dir>, else NXGLUE_ZIG=<zig>, else
# ${NXGLUE_DEPS:-~/nxglue-deps}/zig/<version>/<host arch>-linux/zig. Android sysroot: NXGLUE_ANDROID_SYSROOT, else
# ${NXGLUE_DEPS:-~/nxglue-deps}/android/sysroot-r30 (tools/ci/build-deps.sh --android). Exit non-zero on any failed step.
set -euo pipefail
cd "$(dirname "$0")/../.."
TOP=$PWD
die() { echo "gamedata-pkg: $*" >&2; exit 1; }
pin() { sed -n "s/^$1=//p" "$TOP/tools/ports/gamedata-pkg.pin" | head -1; }
REPO=$(pin repo) REV=$(pin rev) VER=$(pin version)
[ -n "$REPO" ] && [[ $REV =~ ^[0-9a-f]{40}$ ]] && [ -n "$VER" ] || die "tools/ports/gamedata-pkg.pin needs repo=, rev=<40 hex>, version="
cmd=${1:-}; shift || true
case $cmd in
fetch)
  D=${1:?usage: gamedata-pkg.sh fetch <dir>}
  rm -rf "$D"; mkdir -p "$D"
  if [ -n "${GAMEDATA_PKG_SSH_KEY:-}" ]; then
    K=$(mktemp -d); trap 'rm -rf "$K"' EXIT
    printf '%s\n' "$GAMEDATA_PKG_SSH_KEY" > "$K/id"; chmod 600 "$K/id"
    # github.com's published ed25519 host key (docs.github.com, "GitHub's SSH key fingerprints")
    echo 'github.com ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl' > "$K/known_hosts"
    export GIT_SSH_COMMAND="ssh -i $K/id -o IdentitiesOnly=yes -o UserKnownHostsFile=$K/known_hosts -o StrictHostKeyChecking=yes"
    URL=git@github.com:$REPO.git
  else URL=https://github.com/$REPO.git; fi
  git -C "$D" init -q
  git -C "$D" fetch -q --depth 1 "$URL" "$REV" || die "fetch $REPO $REV failed"
  git -C "$D" -c advice.detachedHead=false checkout -q FETCH_HEAD
  [ "$(git -C "$D" rev-parse HEAD)" = "$REV" ] || die "fetched commit is not the pin"
  echo "gamedata-pkg: fetched $REPO $REV into $D" ;;
build)
  S=${1:?usage: gamedata-pkg.sh build <src> <target> <out>} A=${2:?target} O=${3:?out}
  GL=$(sed -n 's/^NXGLUE_GLIBC *?= *//p' shared/toolchain.mk)
  # target -> zig triple, the plug-in's arch flags, the file its make builds (BF) and the file name it ships as (PF)
  case $A in
    x86_64) T=x86_64-linux-gnu.$GL HW="-maes -msse2" BF=nxglue-gamedata-pkg.so PF=$BF ;;
    aarch64) T=aarch64-linux-gnu.$GL HW="-mcpu=generic+aes" BF=nxglue-gamedata-pkg.so PF=$BF ;;
    x86_64-windows) T=x86_64-windows-gnu HW="-maes -msse2" BF=nxglue-gamedata-pkg.dll PF=$BF ;;
    aarch64-android) T=aarch64-linux-android.30 HW="-mcpu=generic+aes" BF=nxglue-gamedata-pkg.so PF=lib$BF ;;
    *) die "target $A: x86_64, aarch64, x86_64-windows or aarch64-android" ;;
  esac
  git -C "$S" cat-file -e "$REV^{commit}" 2>/dev/null || die "$S has no commit $REV (the pin): fetch it (gamedata-pkg.sh fetch, or git fetch in that clone)"
  ZV=$(sed -n 's/^NXGLUE_ZIG_VERSION := //p' shared/toolchain.mk)
  HA=$(uname -m | sed 's/^arm64$/aarch64/')
  if [ -n "${PKG_ZIG:-}" ]; then Z=$PKG_ZIG/zig; elif [ -n "${NXGLUE_ZIG:-}" ]; then Z=$NXGLUE_ZIG
  else Z=${NXGLUE_DEPS:-$HOME/nxglue-deps}/zig/$ZV/$HA-linux/zig; fi
  [ -x "$Z" ] || die "no zig at $Z (tools/sdk/fetch-zig.sh $HA, or PKG_ZIG=<dir>)"
  ZG=$("$Z" version)
  key="rev=$REV arch=$A target=$T zig=$ZG version=$VER"
  CC="$Z cc -target $T"
  if [[ $A == *-android ]]; then
    # the libraries' way (shared/toolchain.mk NXGLUE_CC for an *-android* target): shared/zig-cc hands the slice's libc file
    # to zig (ZIG_LIBC) and adds -dynamic and the 16 KB page size to the link
    SR=${NXGLUE_ANDROID_SYSROOT:-${NXGLUE_DEPS:-$HOME/nxglue-deps}/android/sysroot-r30}
    [ -f "$SR/libc-aarch64.txt" ] || die "no Android sysroot at $SR (tools/ci/build-deps.sh --android ~/nxglue-deps/android, or NXGLUE_ANDROID_SYSROOT)"
    CC="$TOP/shared/zig-cc $Z cc -target $T --libc $SR/libc-aarch64.txt"
    key="$key sysroot=$(cat "$SR/source.properties" "$SR/libc-aarch64.txt" | sha256sum | cut -c1-16)"
  fi
  if [ -f "$O/build.txt" ] && [ "$(sed -n 's/^key //p' "$O/build.txt")" = "$key" ] && [ -f "$O/$PF" ]; then
    echo "gamedata-pkg: $O current ($key)"; exit 0; fi
  W=$O.work; rm -rf "$W" "$O"; mkdir -p "$W/src"
  git -C "$S" archive "$REV" | tar -x -C "$W/src"
  hp=$(sha256sum "$W/src/include/nxglue_gamedata.h" | cut -d' ' -f1); ht=$(sha256sum modules/sys-host/include/nxglue_gamedata.h | cut -d' ' -f1)
  [ "$hp" = "$ht" ] || die "the plug-in's include/nxglue_gamedata.h ($hp) is not this tree's ($ht): refresh its header (scripts/sync-header.sh), commit, bump the pin"
  mk=(make -C "$W/src" B="$W/b" CC="$CC" ARCH="$T" HWFLAGS="$HW" VERSION="$VER")
  "${mk[@]}" all > "$W/build.log" 2>&1 || { tail -20 "$W/build.log" >&2; die "build failed (log $W/build.log)"; }
  if [ "$A" = "$HA" ]; then
    "${mk[@]}" check > "$W/check.log" 2>&1 || { tail -20 "$W/check.log" >&2; die "its tests failed (log $W/check.log)"; }
    t=$(grep -a '^t_pkg: ' "$W/check.log" | tr '\n' ' '); else t="not run (cross build)"; fi
  F=$W/b/$BF
  [ -f "$F" ] || die "the build made no $BF (log $W/build.log)"
  rm -rf "$O.new"; mkdir -p "$O.new"
  case $A in
  *-windows)
    # PE32+ for x86-64 (MZ, e_lfanew -> "PE\0\0", machine 0x8664), the entry's name in its export names, no pthreads DLL
    [ "$(head -c2 "$F")" = MZ ] || die "$F is not a PE file"
    pe=$(od -An -tu4 -j60 -N4 "$F" | tr -d ' ')
    [ "$(od -An -tx1 -j"$pe" -N6 "$F" | tr -d ' \n')" = 504500006486 ] || die "$F is not an x86-64 PE image"
    grep -qa 'nxglue_gamedata_plugin_v1' "$F" || die "$F exports no nxglue_gamedata_plugin_v1"
    ! grep -qai 'libwinpthread' "$F" || die "$F needs libwinpthread (the plug-in's Windows locks are its own)"
    MC=$(dirname "$Z")/lib/libc/mingw/COPYING
    [ -s "$MC" ] || die "no mingw-w64 licence text at $MC (zig's lib/libc/mingw)"
    cp "$MC" "$O.new/COPYING.mingw-w64.txt" ;;
  *)
    readelf -h "$F" | grep -q "Machine: *$( [ "$A" = x86_64 ] && echo 'Advanced Micro Devices X86-64' || echo AArch64)" || die "$F is not $A"
    readelf -W --dyn-syms "$F" | grep -q ' nxglue_gamedata_plugin_v1$' || die "$F exports no nxglue_gamedata_plugin_v1"
    if [[ $A == *-android ]]; then
      # bionic only (libc / libdl / libm: no glibc or libpthread), the Android note, 16 KB-aligned segments (plan 3.1)
      nd=$(readelf -d "$F" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')
      for l in $nd; do case $l in libc.so|libdl.so|libm.so) ;; *) die "$F needs $l (bionic libc / libdl / libm only)" ;; esac; done
      readelf -W -n "$F" | grep -q 'Android' || die "$F has no .note.android.ident (not linked against the bionic slice?)"
      ! readelf -W -l "$F" | awk '$1 == "LOAD" && $NF != "0x4000" { bad = 1 } END { exit !bad }' || die "$F has LOAD segments not aligned to 16 KB"
    fi ;;
  esac
  cp "$F" "$O.new/$PF"; cp "$W/src/LICENSE" "$W/src/THIRD_PARTY.md" "$O.new/"
  { echo "key $key"; echo "repo $REPO"; echo "sha256 $(sha256sum "$F" | cut -d' ' -f1)"; echo "tests $t"; } > "$O.new/build.txt"
  mv "$O.new" "$O"; rm -rf "$W"
  echo "gamedata-pkg: $O ($key; tests: $t)" ;;
*) die "usage: gamedata-pkg.sh fetch <dir> | build <src> <target> <out>" ;;
esac
