#!/bin/bash
# tools/ports/app.sh: `make app` / `make app-stage` (ports-in-monorepo 9.1, U1 + U2): the app's executable holding port units,
# from this tree's SDK bundle. SPDX-License-Identifier: MIT
#   make app [PORTS="a b"] [ARCH=x86_64|aarch64] [APP_OS=linux|windows] DEPS=<prefix> [NXGLUE_SDK=<bundle>] [APP_B=<dir>]
#   APP_OS=windows (x86_64 only; plan windows-android W4): nxglue.exe from an x86_64-windows bundle (DEPS = the Windows prefix,
#   tools/ci/build-deps.sh --windows; the bundle in build/sdk beside the Linux one), cross-linked on this Linux box; no app-stage yet (W7)
#   make app-stage APP_STAGE=<AppDir> NXGLUE_GAMEDATA_PKG_SRC=<plug-in clone> [PKG_DEPS=<prefix>] [PKG_ZIG=<dir>] [PKG_BUILDER=<dir>]
#   (+ the make app values)
#   bash tools/ports/app.sh [VAR=value ...]: the same, every make call of a unit also gets these (a gate's cross-link LDFLAGS,
#   NXGLUE_SDK_HOST, SHADERC; the values a unit build of the same arch gets)
# PORTS: default every `ship` row of ports/ship.tsv. NXGLUE_SDK: a bundle or a mksdk OUT dir (its latest-<triple>); default
# build/sdk, made here (make sdk SDK_LOCAL=1) when it holds no bundle. A port has no Makefile (owner 12-13: no standalone port
# build): each unit builds alone in its folder from the bundle's skeleton, `make -C ports/<p> -f <bundle>/mk/nxglue-port.mk
# unit` (its objects, unit.txt; the values are its nxglue.profile [unit] rows). Every unit, A64 and A32 alike, links into
# $APP_B/bin/nxglue (owner 12-13: one executable; guest-lifter r21: one guest-kind-neutral lifter runtime serves every unit,
# one runtime flags key). The first port's skeleton links the executable (app-link) with the others' objects
# (NXGLUE_APP_OBJS, NXGLUE_APP_USE). Each unit's profile goes to
# $APP_B/share/nxglue/ports/<code>/nxglue.profile, where the app reads it for that unit (core/port nxglue_app_unit_dir; no
# profile beside the executable).
# APP_STAGE: after the link, one AppDir for the app: each unit's `make unit-stage PKG_UNIT=<code>` (tools/sdk/nxglue-stage.sh
# --unit: shared runtime files once in usr/bin + usr/lib, the unit's own in usr/share/nxglue/ports/<code>/, its
# nxglue-<code>.desktop), then the app's AppRun from the launcher template (no port: `AppRun --port <code> ...`).
# Then the game-data plug-in (tools/ports/gamedata-pkg.sh, its pin) in usr/bin/plugins/ + its licence texts (owner 12-12).
# The executable is renamed into place, never written over. Exit non-zero on any failed step.
set -euo pipefail
cd "$(dirname "$0")/../.."
TOP=$PWD
ARCH=${ARCH:-$(uname -m | sed 's/arm64/aarch64/')}
APP_OS=${APP_OS:-linux}; TRIPLE=$ARCH-$APP_OS; EXE=nxglue; [ "$APP_OS" = linux ] || EXE=nxglue.exe
case $TRIPLE in x86_64-linux|aarch64-linux|x86_64-windows) ;; *) echo "app: no $TRIPLE app (APP_OS=linux|windows)" >&2; exit 2;; esac
APP_B=${APP_B:-$TOP/build/app/$ARCH$([ "$APP_OS" = linux ] || echo "-$APP_OS")}
SDK=${NXGLUE_SDK:-$TOP/build/sdk}   # (a bundle, or an OUT dir of tools/sdk/mksdk.sh: the bundle latest-<triple> names)
latest() { [ -f "$1/latest-$TRIPLE" ] && echo "$1/$(cat "$1/latest-$TRIPLE")"; }   # (mksdk: the bundle's name)
[ -f "$SDK/mk/nxglue-port.mk" ] || ! l=$(latest "$SDK") || SDK=$l
if [ -n "${PORTS:-}" ]; then read -r -a ports <<< "$PORTS"
else mapfile -t ports < <(awk -F'\t' '!/^#/ && $1 != "code" && $2 == "ship" {print $1}' ports/ship.tsv); fi
[ "${#ports[@]}" -gt 0 ] || { echo "app: no ports (ports/ship.tsv has no ship row; PORTS=\"a b\" names some)" >&2; exit 2; }
for p in "${ports[@]}"; do [ -f "ports/$p/nxglue.profile" ] || { echo "app: ports/$p/nxglue.profile missing (no such port)" >&2; exit 2; }; done
if [ ! -f "$SDK/mk/nxglue-port.mk" ]; then
  [ -z "${NXGLUE_SDK:-}" ] || { echo "app: NXGLUE_SDK=$SDK is not an SDK bundle (no mk/nxglue-port.mk)" >&2; exit 2; }
  make sdk TRIPLE="$TRIPLE" OUT="$SDK" DEPS="${DEPS:?app: DEPS=<prefix> (to build the SDK bundle)}" SDK_LOCAL=1
  SDK=$(latest "$SDK")
fi
EXTRA=("$@")
mk() { make -C "ports/$1" -f "$SDK/mk/nxglue-port.mk" NXGLUE_SDK="$SDK" ARCH="$ARCH" B="$APP_B/units/$1" ${DEPS:+DEPS="$DEPS"} "${EXTRA[@]}" "${@:2}"; }
field() { sed -n "s/^$2 //p" "$APP_B/units/$1/unit.txt"; }
# ---- every unit alone, then the one executable
declare -A code_of=()
for p in "${ports[@]}"; do
  mk "$p" unit sdk-guard NXGLUE_GUARD_ALSO="$APP_B/units"   # (a rerun, e.g. app-stage: the first unit's link.d of the app link names the other units' objects)
  code_of[$p]=$(field "$p" code)
  case $(field "$p" guest) in a64|a32) ;; *) echo "app: $p: unknown guest kind in unit.txt" >&2; exit 2 ;; esac
done
mkdir -p "$APP_B/bin"
rm -f "$APP_B/bin/nxglue.profile"   # (U1 put one unit's profile beside the executable; the units' folders hold them now)
# link <port>...: the first port's skeleton links the executable (nxglue) with the other units' objects
link() { local exe=$EXE first=$1 p k key= objs=() use=() o w
  for p in "$@"; do k=$(field "$p" rtkey)
    [ -z "$key" ] || [ "$k" = "$key" ] || { echo "app: $p's lifter runtime flags ($k) differ from $first's ($key): one $exe holds one runtime" >&2; exit 2; }
    key=$k; [ "$p" = "$first" ] && continue
    read -r -a o <<< "$(field "$p" objs)"; objs+=("${o[@]}")
    read -r -a w <<< "$(field "$p" use)"; use+=("${w[@]}")
    [ -z "$(field "$p" ldlibs)" ] || { echo "app: $p needs NXGLUE_PORT_LDLIBS: not supported for a second unit yet" >&2; exit 2; }
  done
  mk "$first" NXGLUE_APP_OBJS="${objs[*]}" NXGLUE_APP_USE="$(printf '%s\n' "${use[@]}" | sort -u | tr '\n' ' ')" app-link
  mk "$first" sdk-guard NXGLUE_GUARD_ALSO="$APP_B/units"   # (the app link: every input from a unit build dir, the bundle, DEPS or the system)
  cp "$APP_B/units/$first/$exe" "$APP_B/bin/.$exe.tmp" && mv -f "$APP_B/bin/.$exe.tmp" "$APP_B/bin/$exe"; }
link "${ports[@]}"
for p in "${ports[@]}"; do
  d=$APP_B/share/nxglue/ports/${code_of[$p]}; mkdir -p "$d"
  cp "ports/$p/nxglue.profile" "$d/.nxglue.profile.tmp" && mv -f "$d/.nxglue.profile.tmp" "$d/nxglue.profile"
done
# the launcher template in the app (U3: `nxglue --write-launchers` and the game list's "Add to the system menu" write the
# per-game frontend entries on the player's machine from it): share/nxglue/launcher/, the bundle's generator + template
launcher_tpl() { mkdir -p "$1"; local f
  for f in gen-launcher.sh port-launcher.sh.in; do cp "$SDK/tools/launcher/$f" "$1/.$f.tmp" && mv -f "$1/.$f.tmp" "$1/$f"; done
  chmod 755 "$1/gen-launcher.sh"; }
launcher_tpl "$APP_B/share/nxglue/launcher"
echo "app: $APP_B/bin: nxglue (units: $(for p in "${ports[@]}"; do printf '%s(%s) ' "${code_of[$p]}" "$(field "$p" guest)"; done))"
# ---- the package (APP_STAGE)
[ -n "${APP_STAGE:-}" ] || exit 0
[ "$APP_OS" = linux ] || { echo "app-stage: no $APP_OS package yet (plan windows-android W7)" >&2; exit 2; }
rm -rf "$APP_STAGE"; mkdir -p "$APP_STAGE"
for p in "${ports[@]}"; do
  mk "$p" unit-stage PKG_UNIT="${code_of[$p]}" PKG_EXE="$APP_B/bin/nxglue" PKG_DIR="$APP_STAGE" \
    ${PKG_DEPS:+PKG_DEPS="$PKG_DEPS"} ${PKG_ZIG:+PKG_ZIG="$PKG_ZIG"} ${PKG_BUILDER:+PKG_BUILDER="$PKG_BUILDER"}
done
# the app's AppRun: the template with the app's own table (no port: the caller names one, `AppRun --port <code>`)
ap=$APP_B/app-launcher.profile
{ echo "# the app's launcher table (tools/ports/app.sh): the AppRun of the app package, no port of its own"
  echo "[port]"; echo "prefix = NXGLUE"; echo "[launcher]"; echo "title = nxglue"; echo "icon = $SDK/share/nxglue/icons/nxglue-appicon-256.png"; } > "$ap"
NXGLUE_SDK="$SDK" bash "$SDK/tools/launcher/gen-launcher.sh" --profile "$ap" --stage "$APP_STAGE" --exe-dir usr/bin
launcher_tpl "$APP_STAGE/usr/share/nxglue/launcher"
# the game-data plug-in (owner 12-12): built from its own repo at tools/ports/gamedata-pkg.pin (tools/ports/gamedata-pkg.sh),
# placed in usr/bin/plugins/, the loader's <exe dir>/plugins/ (the app's executable is in usr/bin), so game files load
# with no player step; its licence texts go with the others in usr/bin/licenses/. Never any keys: the player's own are found
# where the plug-in looks (beside the game file, beside the AppImage, EmuDeck / emulator folders).
: "${NXGLUE_GAMEDATA_PKG_SRC:?app-stage: NXGLUE_GAMEDATA_PKG_SRC=<a clone of the game-data plug-in repo holding the pinned commit> (tools/ports/gamedata-pkg.pin; tools/ports/gamedata-pkg.sh fetch <dir>)}"
G=$APP_B/gamedata-pkg
bash tools/ports/gamedata-pkg.sh build "$NXGLUE_GAMEDATA_PKG_SRC" "$ARCH" "$G"
mkdir -p "$APP_STAGE/usr/bin/plugins" "$APP_STAGE/usr/bin/licenses"
cp "$G/nxglue-gamedata-pkg.so" "$APP_STAGE/usr/bin/plugins/.nxglue-gamedata-pkg.so.tmp"
mv -f "$APP_STAGE/usr/bin/plugins/.nxglue-gamedata-pkg.so.tmp" "$APP_STAGE/usr/bin/plugins/nxglue-gamedata-pkg.so"
cp "$G/LICENSE" "$APP_STAGE/usr/bin/licenses/nxglue-gamedata-pkg-MIT.txt"
cp "$G/THIRD_PARTY.md" "$APP_STAGE/usr/bin/licenses/nxglue-gamedata-pkg-THIRD_PARTY.md"
echo "app-stage: $APP_STAGE (units: $(for p in "${ports[@]}"; do printf '%s ' "${code_of[$p]}"; done))"
