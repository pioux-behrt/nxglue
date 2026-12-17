#!/bin/bash
# tools/sdk/test_sdk.sh (make test-sdk DEPS=<prefix>): build a native SDK bundle in a scratch dir, verify its manifest,
# build + run the smoke consumer against it the way a port does, and prove the guard: a monorepo variable stops make, a
# monorepo -I fails sdk-guard. Then the provenance stamp: a Makefile bundle plain, a command-line one local.
# SPDX-License-Identifier: MIT
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$D/../.." && pwd)
DEPS=${DEPS:?DEPS=<prefix>}; T=$(uname -m | sed 's/arm64/aarch64/')-linux
W=${SDK_TEST_DIR:-${TMPDIR:-/tmp}/nxglue-test-sdk.$$}; mkdir -p "$W"
pass=0; fail=0
ok() { echo "PASS test-sdk: $*"; pass=$((pass + 1)); }
no() { echo "FAIL test-sdk: $*"; fail=$((fail + 1)); }
TRIPLE=$T OUT=$W/out DEPS=$DEPS SDK_LOCAL=${SDK_LOCAL:-1} bash "$D/mksdk.sh" > "$W/mksdk.log" 2>&1 || { grep -E "error|mksdk:" "$W/mksdk.log" | tail -8; no "mksdk"; exit 1; }
N=$(cat "$W/out/latest-$T"); S=$W/out/$N; ok "mksdk $N"
bash "$D/nxglue-sdk" verify "$S" > /dev/null && ok "manifest verify" || no "manifest verify"
python3 -I -c 'import json,sys; m=json.load(open(sys.argv[1])); assert m["lifter"]["lifter_id"] and m["abi"] and m["commit"] and "port_compiled" in m, m.keys(); assert m["port_compiled"] == ["src/port/gamelib_entry.c", "src/port/guestlifter_rt.c", "src/port/movie.c"], m["port_compiled"]' "$S/SDK.json" && ok "SDK.json fields (port_compiled = the port skeleton's three units)" || no "SDK.json fields"
[ "$(ls "$S/src")" = port ] && [ -f "$S/mk/nxglue-port.mk" ] && grep -q "GUESTLIFTER_LIFTER_ID \"$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["lifter"]["lifter_id"])' "$S/SDK.json")\"" "$S/include/guestlifter/guestlifter_sdk_id.h" && \
  ok "src/ holds only the port skeleton (src/port/, mk/nxglue-port.mk); the lifter header carries the lifter_id" || no "bundle src/, mk/nxglue-port.mk or lifter id header"
# the consumer is built from a copy outside the monorepo (sdk-guard refuses a port tree inside a checkout)
mkdir -p "$W/csrc"; cp -p "$D"/consumer/* "$W/csrc/"; C=$W/csrc
H=$(git -C "$ROOT" rev-parse --short=12 HEAD 2>/dev/null || echo "")
if NXGLUE_SDK=$S make -s -C "$C" B=$W/c1 DEPS=$DEPS sdk-guard > "$W/c1.log" 2>&1 && "$W/c1/consumer" "$H" >> "$W/c1.log"; then ok "consumer builds, links, guard ok, runs ($(tail -1 "$W/c1.log"))"
else tail -15 "$W/c1.log"; no "consumer"; fi
[ -f "$W/c1/sdk-guard.ok" ] && ok "sdk-guard.ok written" || no "sdk-guard.ok missing"
# the port skeleton (shape port-skeleton): a port that is only port.c + its two profiles, no Makefile (tools/sdk/port-demo;
# owner 12-13: the unit's values are nxglue.profile [unit] rows) builds as a unit on the bundle's mk/nxglue-port.mk and links
# into the app (app-link: $(B)/nxglue), the guard counts the bundle's implementing unit as its one, rt_port.h is generated
# from the profiles, a port file of a skeleton name replaces that unit, and unit-stage takes the bundle's entry and the a64
# lifter headers
mkdir -p "$W/pd"; cp -rp "$D"/port-demo/. "$W/pd/"; git -C "$W/pd" init -q && git -C "$W/pd" add -A
PD=( make -s -C "$W/pd" -f "$S/mk/nxglue-port.mk" NXGLUE_SDK=$S DEPS=$DEPS B=$W/pd/build/t )
if "${PD[@]}" unit app-link sdk-guard > "$W/pd.log" 2>&1 && [ -x "$W/pd/build/t/nxglue" ] && grep -q 'sdk-guard: ok' "$W/pd.log" \
   && grep -qx 'code demo' "$W/pd/build/t/unit.txt"; then ok "port skeleton: demo port (port.c + profiles, no Makefile) builds as a unit, links the app, sdk-guard ok"
else tail -12 "$W/pd.log"; no "port skeleton: demo port build / guard"; fi
(cd "$W/pd" && make -s -f "$S/mk/nxglue-port.mk" NXGLUE_SDK=$S B=$W/pd/build/nu NXGLUE_PORT_NAME= nxglue-port-print V=x) > "$W/pdn.log" 2>&1 \
  && no "port skeleton: an empty [unit] name was accepted" || { grep -q 'has no \[unit\] name row' "$W/pdn.log" && ok "port skeleton: a unit without a [unit] name stops make" || { tail -3 "$W/pdn.log"; no "port skeleton: [unit] name refusal text"; }; }
RH=$W/pd/build/t/port/rt_port.h
grep -q '^#define MAIN_BASE 0x7000000000ull' "$RH" && grep -q '#define SDK_BASE 0x7004000000ull' "$RH" && grep -q '^enum { GAME_OTHER, GAME_DEMO };' "$RH" \
  && grep -q '^#define NXGLUE_PORT_GAMELIB_ENTRY "demo_game_tables"' "$RH" && grep -q '^#define NXRT_COMPAT_ENV_NAMED nxglue_port_env_named' "$RH" \
  && ok "port skeleton: rt_port.h from guestlifter.profile modules + [unit] game + name" || { cat "$RH"; no "port skeleton: generated rt_port.h"; }
v() { "${PD[@]}" nxglue-port-print V=$1 "${@:2}" | tail -1; }   # (the last line: make prints the local-bundle note first)
# game values (REQ values-link): the values object joins the link only when runtime/values.tsv exists
if [ -z "$(v NXGLUE_PORT_VALUES_OBJ)" ] && printf '# t\n' > "$W/pd/runtime/values.tsv" && [ "$(v NXGLUE_PORT_VALUES_OBJ | sed 's|.*/build/t/||')" = gen/nxglue_values_tsv.o ] \
   && "${PD[@]}" unit app-link > "$W/pdv.log" 2>&1 && nm "$W/pd/build/t/nxglue" | grep ' nxglue_values_tsv_demo$' > /dev/null; then ok "port skeleton: runtime/values.tsv links nxglue_values_tsv_demo into the app; no values object without the file"
else tail -8 "$W/pdv.log" 2>/dev/null; no "port skeleton: values.tsv link"; fi
rm -f "$W/pd/runtime/values.tsv"
o=$(v RT_OBJ); v RT_OBJ NXGLUE_PORT_GAME="A B" NXGLUE_PORT_EXTRA_BASES=subsdk0@0x7003000000 B=$W/pd/build/t2 > /dev/null
[ "$(echo $o | tr ' ' '\n' | sed 's|.*/build/t/||' | sort | tr '\n' ' ')" = "rt/runtime/port.o rt/skel/guestlifter_rt.o rt/skel/movie.o " ] \
  && grep -q '^enum { GAME_OTHER, GAME_A, GAME_B };' "$W/pd/build/t2/port/rt_port.h" && grep -q '#define SUBSDK0_BASE 0x7003000000ull' "$W/pd/build/t2/port/rt_port.h" \
  && ok "port skeleton: units = port.c + the skeleton's lifter runtime + movie binder; a tag list counts on; an extra base" || { echo "$o"; no "port skeleton: unit list / tags / extra base"; }
printf '#include "hle.h"\n#include "nxglue_rt_movie.h"\n' > "$W/pd/runtime/movie.c"
o2=$(v RT_OBJ); rm "$W/pd/runtime/movie.c"; o3=$(v RT_OBJ NXGLUE_USE=port)
grep -q 'rt/runtime/movie.o' <<< "$o2" && ! grep -q 'skel/movie.o' <<< "$o2" && ! grep -q 'movie.o' <<< "$o3" \
  && ok "port skeleton: a port runtime/movie.c replaces the skeleton's; no movie unit without sys-host-movie" || { echo "$o2 | $o3"; no "port skeleton: port file replaces a skeleton unit"; }
# GAMELIB_ID from repo and bundle inputs only (ports-in-monorepo 9.5): the same at another tree path, the same when `make gen`
# left rule files in $(GEN) (cold.txt / preempt.txt / regs.txt come from the dump), another when a generator rule changes
mkdir -p "$W/pd-b"; cp -rp "$W/pd/." "$W/pd-b/"; rm -rf "$W/pd-b/build"
i1=$(v GAMELIB_ID); i2=$(make -s -C "$W/pd-b" -f "$S/mk/nxglue-port.mk" NXGLUE_SDK=$S DEPS=$DEPS B=$W/pd-b/build/t nxglue-port-print V=GAMELIB_ID | tail -1)
mkdir -p "$W/pd/generated/main"; printf 'cold-lines 3000 keep - marked 4711\n' > "$W/pd/generated/main/cold.txt"; printf 'regs x\n' > "$W/pd/generated/main/regs.txt"
i3=$(v GAMELIB_ID); i4=$(v GAMELIB_ID GENCOLD=1234); rm -rf "$W/pd/generated"
[ ${#i1} = 16 ] && [ "$i1" = "$i2" ] && [ "$i1" = "$i3" ] && [ "$i4" != "$i1" ] \
  && ok "GAMELIB_ID: one id at two tree paths and with make-gen rule files present ($i1); a generator rule change moves it" || no "GAMELIB_ID path-free / rule files: $i1 $i2 $i3 $i4"
# the generated-code flags probe ships in the bundle (mk/shipped-flags.mk, the gate's [gate-flags] line), path-free
gf=$(make -s -C "$W/pd" NXGLUE_SDK=$S DEPS=$DEPS B=$W/pd/build/t -f "$S/mk/nxglue-port.mk" -f "$S/mk/shipped-flags.mk" gsf-print 2>&1 | grep -a '^\[gate-flags\]' || true)
[[ $gf == "[gate-flags] GENOPT=-O1 "* ]] && [[ $gf != *"$W"* ]] && ok "mk/shipped-flags.mk: gsf-print prints the generated-code flags, no tree path" || no "mk/shipped-flags.mk gsf-print: ${gf:-no line}"
# mksdk.sh --list-headers (tools/ports/ports-check.sh rule boundary) names only headers the bundle installs
miss=$(bash "$D/mksdk.sh" --list-headers | while IFS= read -r h; do [ -f "$S/$h" ] || echo "$h"; done | head -5)
[ -z "$miss" ] && ok "mksdk.sh --list-headers: every listed header is in the bundle ($(bash "$D/mksdk.sh" --list-headers | wc -l))" || no "mksdk.sh --list-headers lists headers the bundle lacks: $miss"
[ "$(v NXGLUE_PKG_GAMELIB_SRC)" = "$S/src/port/gamelib_entry.c" ] && [ "$(v NXGLUE_PKG_LIFTER)" = a64 ] && [ "$(v NXGLUE_PKG_LIFTER NXGLUE_PKG_LIFTER=a32)" = a32 ] \
  && ok "port skeleton: unit-stage gets the bundle entry and the profile's lifter arch (a port value wins)" || no "port skeleton: unit-stage values"
UD=$W/pd/AppDir/usr/share/nxglue/ports/demo
if "${PD[@]}" unit-stage PKG_UNIT=demo PKG_EXE=$W/pd/build/t/nxglue PKG_DIR=$W/pd/AppDir PKG_ZIG= > "$W/pds.log" 2>&1 && [ -f "$UD/gamelib-src/gamelib_entry.c" ] \
   && [ -f "$UD/nxglue.profile" ] && grep -qx 'Exec=nxglue --port demo' "$W/pd/AppDir/nxglue-demo.desktop" && [ ! -e "$W/pd/AppDir/AppRun" ]; then ok "port skeleton: make unit-stage (the unit's folder, gamelib-src/gamelib_entry.c, nxglue-demo.desktop; no AppRun of its own)"
else tail -5 "$W/pds.log"; no "port skeleton: unit-stage"; fi
"${PD[@]}" unit-stage PKG_EXE=$W/pd/build/t/nxglue PKG_DIR=$W/pd/AppDir3 > "$W/pds3.log" 2>&1 && no "unit-stage without PKG_UNIT staged" \
  || { grep -q 'make unit-stage PKG_UNIT=' "$W/pds3.log" && ok "unit-stage needs PKG_UNIT (no package of a port alone)" || { tail -3 "$W/pds3.log"; no "unit-stage PKG_UNIT refusal"; }; }
# the setup page's game code kit (gbkit-skeleton): the package holds builder/bin/gamebuild + glgen, gamebuild.profile with the
# exe's GAMELIB_ID (kit sub-make inputs = the build's), the skeleton entry + its entry name flag, a link line, no build path;
# the kit leaves the build's id stamp alone; a kit with another id is refused by nxglue-stage.sh
U=$W/pd/AppDir/usr/bin; GP=$UD/gamebuild.profile; gid=$(v GAMELIB_ID)
if [ -x "$U/builder/bin/gamebuild" ] && [ -x "$U/builder/glgen/glgen" ] && [ -f "$U/builder/cpumap.tsv" ] && grep -q '^nxbuilder *= *1' "$U/builder/VERSION" \
   && grep -qx "id *= *$gid" "$GP" && grep -aq "$gid" "$U/nxglue" && grep -qx 'entry *= *gamebuild-src/gamelib_entry.c' "$GP" && [ -f "$UD/gamebuild-src/gamelib_entry.c" ] \
   && grep -q '^cflags *=.* -DGAMELIB_ENTRY=demo_game_tables' "$GP" && grep -q '^link *= *-shared .*--build-id' "$GP" && grep -q '^include *= *gamebuild-src/i1' "$GP" \
   && ! grep -qE "^[a-z_]+ *=.*$W" "$GP" && [ "$(cat "$W/pd/build/t/gamelib-id.txt")" = "$gid" ]; then ok "port skeleton: unit-stage ships builder/ + the kit, kit id = the exe's GAMELIB_ID ($gid)"
else { grep -E '^(id|entry|link|cflags|include) ' "$GP" 2>/dev/null | cut -c1-160; ls "$U" "$U/builder" 2>/dev/null | tr '\n' ' '; } || true; no "port skeleton: unit-stage builder/ + kit (id $gid)"; fi
[ -f "$GP" ] && sed 's/^id *=.*/id          = feedface0badc0de/' "$GP" > "$W/pd/build/t/pkg-kit/gamebuild.profile" || true
if NXGLUE_SDK=$S "$S/tools/nxglue-stage.sh" --appdir "$W/pd/AppDir2" --exe "$W/pd/build/t/nxglue" --profile "$W/pd/nxglue.profile" --unit demo --kit "$W/pd/build/t/pkg-kit/gamebuild.profile" > "$W/pds2.log" 2>&1; then no "nxglue-stage.sh: a kit whose id is not the exe's GAMELIB_ID was staged"
else grep -q 'is not the GAMELIB_ID' "$W/pds2.log" && ok "nxglue-stage.sh refuses a kit whose id is not the exe's GAMELIB_ID" || { tail -3 "$W/pds2.log"; no "nxglue-stage.sh kit id refusal text"; }; fi
miss=; for f in fonts/Roboto-Medium.ttf fonts/MPLUS1p-Regular.ttf icons/nxglue-appicon-256.png licenses/SMAA-MIT.txt licenses/AMD-FSR1-MIT.txt licenses/Ryujinx-MIT.txt \
                licenses/Roboto-Apache-2.0.txt licenses/MPLUS1p-OFL.txt licenses/imgui-LICENSE.txt licenses/zstd-BSD.txt; do [ -s "$S/share/nxglue/$f" ] || miss="$miss $f"; done
[ -z "$miss" ] && grep -q "^NXGLUE_FONTS_DIR .*share/nxglue/fonts" "$S/mk/nxglue.mk" && grep -q "^NXGLUE_LICENSES_DIR " "$S/mk/nxglue.mk" && \
  ok "fonts + licence texts in share/nxglue, NXGLUE_FONTS_DIR / NXGLUE_LICENSES_DIR (ports keep no third_party copies)" || no "share/nxglue:${miss:- make variables}"
# the packaging helper (tools/nxglue-pkg.sh) and the FFmpeg 9 runtime the movie HLE dlopens (plain + hardware-decode build)
if [ -e "$S/lib/libsyshost_movie.a" ]; then
  [ -e "$S/lib/ffmpeg/libavcodec.so.63" ] && [ -e "$S/lib/ffmpeg/ffmpeg-hw/libavcodec.so.63" ] && [ -s "$S/lib/ffmpeg/FFmpeg-LGPL-2.1.txt" ] \
    && ok "movie archive + lib/ffmpeg (plain) + lib/ffmpeg/ffmpeg-hw + LGPL text" || no "lib/ffmpeg runtime missing next to libsyshost_movie.a"
  printf 'x /ffmpeg-hw x' > "$W/exe-movie"; printf 'x' > "$W/exe-plain"
  if ( NXGLUE_SDK=$S; . "$S/tools/nxglue-pkg.sh"; pkg_ffmpeg "$W/exe-movie" "$W/pk/lib" "$W/pk/lic" && pkg_ffmpeg "$W/exe-plain" "$W/pk2/lib" "$W/pk2/lic" ) > "$W/pk.log" 2>&1 \
     && cmp -s "$W/pk/lib/ffmpeg-hw/libavcodec.so.63" "$S/lib/ffmpeg/ffmpeg-hw/libavcodec.so.63" && cmp -s "$W/pk/lib/libavcodec.so.63" "$S/lib/ffmpeg/libavcodec.so.63" \
     && [ -s "$W/pk/lic/FFmpeg-LGPL-2.1.txt" ] && [ ! -e "$W/pk2/lib" ]; then ok "nxglue-pkg.sh pkg_ffmpeg: both builds for a movie exe, nothing for one without"
  else tail -3 "$W/pk.log"; no "nxglue-pkg.sh pkg_ffmpeg"; fi
else echo "SKIP test-sdk: no libsyshost_movie.a (DEPS without FFmpeg headers): lib/ffmpeg not checked"; fi
( NXGLUE_SDK=$S; . "$S/tools/nxglue-pkg.sh"; mkdir -p "$W/pk3/f" "$W/pk3/l"; pkg_fonts "$W/pk3/f"; pkg_licenses "$W/pk3/l"; pkg_lifter "$W/pk3/g" "$W/pk3/s" ) > "$W/pk3.log" 2>&1 \
  && [ -x "$W/pk3/g/glgen" ] && [ -s "$W/pk3/s/cpu.h" ] && [ -s "$W/pk3/l/nxglue-MIT.txt" ] && ls "$W/pk3/f" | grep -q ttf \
  && ok "nxglue-pkg.sh pkg_fonts / pkg_licenses / pkg_lifter" || { tail -3 "$W/pk3.log"; no "nxglue-pkg.sh fonts/licences/lifter"; }
# the SDK diagnostics' generator list (shape sdk-rows e): every SYSHOST_DIAG_NAMES name, nothing else
DG="$S/share/nxglue/hle/diag_symbols.txt"
[ -f "$DG" ] && grep -qx '_ZN2nn4diag6detail9AbortImplEPKcS3_S3_i' "$DG" && grep -qx '_ZN4sead6system4HaltEv' "$DG" \
  && [ "$(grep -c '^_Z' "$DG")" = "$(awk '/^#define SYSHOST_DIAG_NAMES/ {f = 1; next} f && /^$/ {f = 0} f && /X\([A-Z_]*, _Z/' "$S/include/sys-host/syshost_diag.h" | wc -l)" ] \
  && ok "share/nxglue/hle/diag_symbols.txt: the diag names of syshost_diag.h" || no "share/nxglue/hle/diag_symbols.txt"
# the launcher template (owner 12-07): generator + template + the --check probe for this triple; the unit stage (make
# unit-stage) adds a unit to the app AppDir whose .desktop / probe come from the template and the unit's [launcher] table
if [ -x "$S/tools/launcher/gen-launcher.sh" ] && [ -f "$S/tools/launcher/port-launcher.sh.in" ] && [ -x "$S/tools/nxglue-stage.sh" ] \
   && [ -x "$S/tools/launcher/nxlprobe" ] && [ "$(head -c4 "$S/tools/launcher/nxlprobe" | tail -c3)" = ELF ]; then ok "launcher template, generator, nxlprobe, nxglue-stage.sh in the bundle"
else no "launcher template / nxlprobe / nxglue-stage.sh missing from the bundle"; fi
mkdir -p "$W/st"; cp /bin/true "$W/st/nxglue"; printf '[port]\nprefix = DEMO\n[launcher]\nport = demo\ntitle = Demo\n' > "$W/st/nxglue.profile"
if NXGLUE_SDK=$S "$S/tools/nxglue-stage.sh" --appdir "$W/st/AppDir" --exe "$W/st/nxglue" --profile "$W/st/nxglue.profile" --unit demo > "$W/st.log" 2>&1 \
   && [ -x "$W/st/AppDir/usr/bin/nxglue" ] && [ -x "$W/st/AppDir/usr/bin/nxlprobe" ] && [ -x "$W/st/AppDir/usr/bin/glgen/glgen" ] && [ -x "$W/st/AppDir/usr/bin/builder/bin/gamebuild" ] \
   && grep -qx 'Name=Demo' "$W/st/AppDir/nxglue-demo.desktop" && [ -f "$W/st/AppDir/usr/share/nxglue/ports/demo/nxglue.profile" ]
then ok "nxglue-stage.sh --unit: the app binary, glgen, builder/bin/gamebuild, probe, the unit's folder + generated .desktop"
else tail -3 "$W/st.log"; no "nxglue-stage.sh unit AppDir"; fi
NXGLUE_SDK=$S "$S/tools/nxglue-stage.sh" --appdir "$W/st/AppDir4" --exe "$W/st/nxglue" --profile "$W/st/nxglue.profile" > "$W/st4.log" 2>&1 && no "nxglue-stage.sh staged a package of a port alone (no --unit)" \
  || { grep -q 'need --appdir, --exe, --profile and --unit' "$W/st4.log" && ok "nxglue-stage.sh needs --unit (no package of a port alone)" || { tail -3 "$W/st4.log"; no "nxglue-stage.sh --unit refusal"; }; }
if NXGLUE_SDK=$S GFXHOST_DIR=$ROOT/modules/gfx-host make -s -C "$C" B=$W/c2 DEPS=$DEPS > "$W/c2.log" 2>&1; then no "GFXHOST_DIR set: make should refuse"
else grep -q 'GFXHOST_DIR is set' "$W/c2.log" && ok "a monorepo variable stops make" || { tail -5 "$W/c2.log"; no "GFXHOST_DIR refusal text"; }; fi
if NXGLUE_SDK=$S make -s -C "$C" B=$W/c3 DEPS=$DEPS EXTRA_CFLAGS="-include $ROOT/modules/sys-host/include/syshost.h" sdk-guard > "$W/c3.log" 2>&1; then no "a monorepo -I passed the guard"
else grep -qE 'monorepo checkout|outside the port tree' "$W/c3.log" && ok "a monorepo -I fails sdk-guard" || { tail -5 "$W/c3.log"; no "guard text"; }; fi
# provenance stamp of mk/nxglue.mk: a bundle named in a Makefile builds plain; a command-line NXGLUE_SDK is stamped local
mkdir -p "$W/lk"; printf 'NXGLUE_SDK := %s\ninclude $(NXGLUE_SDK)/mk/nxglue.mk\nall:\n\t@echo bundleok\n' "$S" > "$W/lk/Makefile"
lkmf=$(env -u NXGLUE_SDK make -s -C "$W/lk" 2>&1 || true)
grep -q bundleok <<< "$lkmf" && ! grep -q 'stamped local' <<< "$lkmf" && ok "make accepts a bundle named in the Makefile" || { echo "$lkmf" | tail -3; no "Makefile bundle"; }
lkcl=$(env -u NXGLUE_SDK make -s -C "$W/lk" NXGLUE_SDK="$S" 2>&1 || true)
grep -q bundleok <<< "$lkcl" && grep -q 'stamped local' <<< "$lkcl" && ok "a command-line NXGLUE_SDK is stamped local" || { echo "$lkcl" | tail -3; no "command-line NXGLUE_SDK stamp"; }
# public headers (11-22, H3 gate: ports built against a library without the binder they include): the bundle is closed over its own
# includes, and a port-shaped tree that includes a binder + a module header passes; the same bundle without that binder fails
mkdir -p "$W/hp/runtime"; printf '#include "nxglue_rt_diag.h"\n#include "syshost_diag.h"\n#include "own.h"\n#include <stdio.h>\n' > "$W/hp/runtime/a.c"
: > "$W/hp/runtime/own.h"; git -C "$W/hp" init -q && git -C "$W/hp" add -A
bash "$D/sdk_headers_check.sh" "$S" "$W/hp" > "$W/hdr.log" 2>&1 && ok "sdk-headers: bundle closed, port includes found" || { tail -5 "$W/hdr.log"; no "sdk-headers on the bundle"; }
cp -a "$S/include" "$W/hp-inc" && rm "$W/hp-inc/rt-binders/nxglue_rt_diag.h" && mkdir -p "$W/hp-sdk" && mv "$W/hp-inc" "$W/hp-sdk/include"
if bash "$D/sdk_headers_check.sh" "$W/hp-sdk" "$W/hp" > "$W/hdr2.log" 2>&1; then no "sdk-headers passed a bundle without nxglue_rt_diag.h"
else grep -q 'MISSING hp runtime/a.c:1: #include nxglue_rt_diag.h' "$W/hdr2.log" && ok "sdk-headers: a missing binder fails" || { tail -3 "$W/hdr2.log"; no "sdk-headers missing-binder text"; }; fi
chmod -R u+w "$W/cache" 2>/dev/null || true
echo "test-sdk: $pass passed, $fail failed ($W)"
[ "$fail" = 0 ] && { [ -n "${SDK_TEST_KEEP:-}" ] || rm -rf "$W"; }
[ "$fail" = 0 ]
