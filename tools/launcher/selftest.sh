#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/launcher/selftest.sh: the launcher template + generator without boards or a GPU (fake profile, fake binary, fake probe).
# Prints "ok <n> <what>" / "not ok <n> <what>", last line "launcher selftest: <pass>/<n> PASS"; rc 0 = all pass.
set -u
here=$(cd "$(dirname "$0")" && pwd)
G=$here/gen-launcher.sh
T=$(mktemp -d "${TMPDIR:-/tmp}/nxl-st.XXXXXX"); trap 'rm -rf "$T"' EXIT
export NXGLUE_LAUNCHER_REV=selftest
n=0 pass=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then pass=$((pass + 1)); echo "ok $n $2"; else echo "not ok $n $2"; [ -f "$T/last" ] && tail -5 "$T/last" | sed 's/^/#   /'; fi; }
expect_rc() { local want=$1 what=$2; shift 2; "$@" > "$T/last" 2>&1; local rc=$?; [ "$rc" = "$want" ]; ok $? "$what (rc $rc, want $want)"; }
has() { grep -q -- "$1" "$T/last"; ok $? "$2"; }

P=$T/nxglue.profile
cat > "$P" <<'EOF'
# a port's profile: [port] prefix + the [launcher] table, nothing else needed
[port]
prefix = FAKE
[launcher]
title = Fake Game
comment = A fake port (bring your own game files)
icon = icon.png   # relative to the profile
gamedir = fakedir
[video]
hdr = off
EOF
printf 'PNG' > "$T/icon.png"
mkdir -p "$T/x11"; : > "$T/x11/X99"   # a display session for the fake probe (cases below take it away)
export NXGLUE_LAUNCH_X11DIR=$T/x11 DISPLAY=:99; unset WAYLAND_DISPLAY

# a fake binary: answers --list-settings like an nxglue binary (data root = --data-root, else FAKE_BIN_DATA)
fake_bin() {
  cat > "$1" <<'EOF'
#!/bin/bash
all="$*"; np=1; [ "${1:-}" = --port ] && { np=0; shift 2; }; d=${FAKE_BIN_DATA:-$PWD}; [ "${1:-}" = --data-root ] && { d=${FAKE_BIN_DATA:-$2}; shift 2; }
# FAKE_APP=list: an app of many ports, no --port = its game list; FAKE_APP=nolist: an app that refuses (the 12-10 walk bug)
if [ $np = 1 ] && [ "${FAKE_APP:-}" = nolist ] && [ "${1:-}" != --games ]; then echo "fakegame: this app holds more than one port: name one with --port <code>." >&2; exit 2; fi
[ $np = 1 ] && [ "${FAKE_APP:-}" = list ] && [ "${1:-}" != --games ] && echo "[games] the game list (2 ports in this executable), list folder x, data root $d" >&2
if [ "${1:-}" = --list-settings ]; then
  echo "[syshost] platform layer: sys-host abi 12 (prefix ${FAKE_BIN_PREFIX:-FAKE}, flags 0x2)"
  [ "${FAKE_NO_PATHS:-0}" = 1 ] || echo "[paths] data: $d (env)"   # (an older binary logs this to its own file in list mode)
  s=${FAKE_SETTINGS:-nxglue.ini}
  echo "# settings: $s; 2 lists, 3 items; precedence default < port < ini < env < --set"
  f=$s; case $s in /*) ;; *) f=$d/$s ;; esac
  if [ -f "$f" ]; then grep -q "hdr = on" "$f" && echo "hdr                          = on             # ini; player" || echo "hdr                          = off            # ini; player"
  else echo "hdr                          = off            # default; player"; fi
  exit 0
fi
[ "${1:-}" = --games ] && { echo "# nxglue games (x): 0 added"; echo "# ports in this executable: fake"; exit ${FAKE_GAMES_RC:-0}; }
echo "fakegame ran: $all"; exit ${FAKE_RC:-0}
EOF
  chmod 755 "$1"
}
fake_probe() {
  cat > "$1" <<'EOF'
#!/bin/bash
echo "dev 0 1002:743f AMD Radeon RX 6400 (RADV NAVI24) | driver radv Mesa"
echo "dev 1 8086:3e92 Intel(R) UHD Graphics 630 (CFL GT2) | driver anv Mesa"
[ "${1:-}" = --list ] && exit 0
[ "${FAKE_NOOUT:-0}" = 1 ] && { echo "probe result NODISPLAY no output"; exit 3; }
want=""; hdr=0
while [ $# -gt 0 ]; do case $1 in --want) want=$2; shift ;; --hdr) hdr=1 ;; esac; shift; done
echo "probe gpu ${MESA_VK_DEVICE_SELECT:-1002:743f} want=$want ldpath=$LD_LIBRARY_PATH"
[ -n "$want" ] && [ "$want" != "${MESA_VK_DEVICE_SELECT:-}" ] && { echo "probe result FAIL want"; exit 1; }
[ $hdr = 1 ] && [ "${FAKE_HDR:-0}" != 1 ] && { echo "probe hdr not-offered"; echo "probe result FAIL hdr"; exit 1; }
echo "probe result OK"; exit 0
EOF
  chmod 755 "$1"
}
I=$T/inst; mkdir -p "$I/bin" "$I/data/extracted"; fake_bin "$I/bin/nxglue"; fake_probe "$I/nxlprobe"

# ---- generator input checks
expect_rc 2 "no --profile is a usage error" "$G" --target desktop
expect_rc 2 "no --target / --stage is a usage error" "$G" --profile "$P"
printf '[port]\nprefix = FAKE\n[launcher]\nbinary = fakegame\n' > "$T/bin.profile"
expect_rc 1 "a [launcher] binary key is refused (owner 12-13: the one app executable)" "$G" --profile "$T/bin.profile" --target desktop
printf '[port]\nprefix = FAKE\n[launcher]\nprefixed_env = DATA_ROOT=@DATA@\n' > "$T/env.profile"
expect_rc 1 "a [launcher] key that sets env is refused (no setenv, owner 12-06)" "$G" --profile "$T/env.profile" --target desktop
printf '[port]\nprefix = FAKE\n[launcher]\ncolour = red\n' > "$T/unk.profile"
expect_rc 1 "an unknown [launcher] key fails" "$G" --profile "$T/unk.profile" --target desktop
expect_rc 1 "--gpu refuses a driver file" "$G" --profile "$P" --target desktop --gpu /usr/share/vulkan/icd.d/radeon_icd.json
expect_rc 1 "bench kind needs --body" "$G" --profile "$P" --target batocera --kind bench
expect_rc 2 "--body only with bench kind" "$G" --profile "$P" --target desktop --body "$G"
expect_rc 2 "appimage kind only through --stage" "$G" --profile "$P" --target desktop --kind appimage

# ---- every target/kind generates a launcher that parses, with the generated header and the table's values
for tk in desktop:play rocknix:play batocera:test board:play; do
  "$G" --profile "$P" --target "${tk%:*}" --kind "${tk#*:}" -o "$T/l-${tk%:*}.sh" > "$T/last" 2>&1 && bash -n "$T/l-${tk%:*}.sh" &&
    grep -q '^# generated by nxglue tools/launcher/gen-launcher.sh (selftest' "$T/l-${tk%:*}.sh" && grep -q "^L_EXE='nxglue'" "$T/l-${tk%:*}.sh" &&
    grep -q "^L_PREFIX='FAKE'" "$T/l-${tk%:*}.sh" && grep -q '^# GENERATED FILE: do not edit by hand' "$T/l-${tk%:*}.sh"
  ok $? "generate $tk: parses, generated header, values from the profile"
done
grep -q "^L_GAMEDIR='fakedir'" "$T/l-rocknix.sh" && grep -q "^L_TARGET=rocknix" "$T/l-board.sh"; ok $? "board launcher: gamedir from the table; board = rocknix values"
! grep -q 'VK_ICD_FILENAMES=/\|icd.d/' "$T/l-desktop.sh"; ok $? "desktop launcher names no ICD file"
! grep -qE '^export [A-Z_]*(FAST_GPU|DATA_ROOT)' "$T/l-desktop.sh"; ok $? "no library setting exported by the launcher"

# ---- --check on a desktop install (fake binary, fake probe), GPU picked by name
"$G" --profile "$P" --target desktop --kind test --gpu "rx 6400" --save save -o "$I/run.sh" >/dev/null
expect_rc 0 "--check OK (desktop, gpu by name)" "$I/run.sh" --check
has "gpu: 'rx 6400' = 1002:743f" "GPU name resolved to vendor:device through the probe"
# ---- the app's game list launcher (--game-list yes): no port, --check asks the list (--games), not a port's settings
"$G" --profile "$P" --target desktop --kind test --game-list yes --arg "" -o "$I/run-gl.sh" >/dev/null
grep -q "^L_GAME_LIST=yes" "$I/run-gl.sh" && grep -q "^L_GAME_LIST=no" "$I/run.sh"; ok $? "--game-list yes sets L_GAME_LIST; the default is no"
FAKE_APP=list FAKE_BIN_PREFIX=OTHER FAKE_SETTINGS=other.ini expect_rc 0 "game list --check OK without a port's prefix or settings file" "$I/run-gl.sh" --check
has "check game list: \[games\] the game list" "game list --check ran the play command line into the list"
has "check games: # nxglue games" "game list --check prints the list's first lines"
FAKE_APP=list FAKE_GAMES_RC=2 expect_rc 1 "game list --check FAIL when --games fails" "$I/run-gl.sh" --check
FAKE_APP=nolist expect_rc 1 "game list --check FAIL when the play command line does not open the list (12-10 walk)" "$I/run-gl.sh" --check
expect_rc 1 "game list --check FAIL when the binary never says it opened the list" "$I/run-gl.sh" --check
FAKE_APP=list FAKE_BIN_DATA=/elsewhere expect_rc 1 "game list --check FAIL on another data root" "$I/run-gl.sh" --check
expect_rc 1 "--game-list takes yes or no" "$G" --profile "$P" --target desktop --game-list maybe
"$G" --profile "$P" --target desktop --gpu "GeForce" -o "$I/run-bad.sh" >/dev/null
expect_rc 1 "--check FAIL when the GPU is absent" "$I/run-bad.sh" --check
FAKE_BIN_PREFIX=OTHER expect_rc 1 "--check FAIL on a prefix mismatch (stale profile / launcher)" "$I/run.sh" --check
"$G" --profile "$P" --target desktop --ini other.ini -o "$I/run-ini.sh" >/dev/null
expect_rc 1 "--check FAIL when the binary's settings file is not the launcher's" "$I/run-ini.sh" --check
"$G" --profile "$P" --target desktop --kind test --ini-file hdr.ini -o "$I/run-hdr.sh" >/dev/null
expect_rc 1 "--check FAIL when the --ini-file is missing" "$I/run-hdr.sh" --check
printf '[video]\nhdr = on\n' > "$I/hdr.ini"
FAKE_SETTINGS=$I/hdr.ini expect_rc 1 "--check FAIL when hdr = on and no HDR colour space" "$I/run-hdr.sh" --check
FAKE_SETTINGS=$I/hdr.ini FAKE_HDR=1 expect_rc 0 "--check OK when hdr = on and HDR offered" "$I/run-hdr.sh" --check
has "check settings parsed: 1 values" "ini found and parsed (values marked # ini)"
FAKE_BIN_DATA=/elsewhere expect_rc 1 "--check FAIL when the binary's data root is not the launcher's" "$I/run.sh" --check
ln -s "$I/data" "$T/datalink"; FAKE_BIN_DATA=$T/datalink expect_rc 0 "--check OK when the binary names the data root through a link" "$I/run.sh" --check
mv "$I/data/extracted" "$I/data/x"; expect_rc 1 "--check FAIL without game files" "$I/run.sh" --check; mv "$I/data/x" "$I/data/extracted"
cp "$T/l-rocknix.sh" "$I/run-rn.sh"; expect_rc 1 "--check FAIL: rocknix launcher on a desktop box" "$I/run-rn.sh" --check
expect_rc 3 "run refuses: rocknix launcher on a desktop box" "$I/run-rn.sh"
FAKE_RC=7 expect_rc 7 "run: game exit code kept" "$I/run.sh" --windowed
has "fakegame ran: --data-root $I/data extracted --windowed" "run: data root, game files arg + player args passed"
ls "$I"/data/logs/launch-test-*.txt >/dev/null 2>&1; ok $? "run: per-run launcher log in data/logs"

# ---- bench kind: body inserted (shebang dropped), LAUNCH_* given
mkdir -p "$I/b"; printf '#!/bin/bash\necho "body T=${1:-300} exe=$LAUNCH_EXE log=$LAUNCH_GAME_LOG rel=$LAUNCH_GAME_LOG_REL"\nexit 5\n' > "$T/body.sh"
"$G" --profile "$P" --target desktop --kind bench --gamedir "$I" --body "$T/body.sh" -o "$I/b/bench.sh" > "$T/last" 2>&1; ok $? "bench kind generates"
[ "$(grep -c '^#!' "$I/b/bench.sh")" = 1 ]; ok $? "bench body shebang dropped"
expect_rc 5 "bench body runs, exit code kept" "$I/b/bench.sh" 42
has "body T=42 exe=$I/bin/nxglue log=$I/data/logs/nxglue.log rel=logs/nxglue.log" "bench body gets LAUNCH_EXE / LAUNCH_GAME_LOG (log policy path)"
mkdir -p "$T/b2"; cp "$T/body.sh" "$T/b2/body.sh"; cp "$P" "$T/b2/nxglue.profile"
"$G" --profile "$T/b2/nxglue.profile" --target desktop --kind bench --gamedir "$I" --body "$T/b2/body.sh" -o "$T/b2/bench.sh" >/dev/null 2>&1
cmp -s "$T/b2/bench.sh" "$I/b/bench.sh"; ok $? "launcher bytes do not depend on the profile's / body's folder"
"$G" --profile "$P" --target desktop --kind test --gpu "rx 6400" --save save -o "$T/again.sh" >/dev/null
cmp -s "$T/again.sh" "$I/run.sh"; ok $? "regeneration is byte-identical"

# ---- no display session / no output
NXGLUE_LAUNCH_RUNDIRS= XDG_RUNTIME_DIR=$T/norun DISPLAY=:0.0 expect_rc 2 "--check NODISPLAY: DISPLAY set but no X socket" "$I/run.sh" --check
NXGLUE_LAUNCH_RUNDIRS= XDG_RUNTIME_DIR=$T/norun DISPLAY= expect_rc 2 "--check NODISPLAY without a display session" "$I/run.sh" --check
NXGLUE_LAUNCH_RUNDIRS= XDG_RUNTIME_DIR=$T/norun DISPLAY= expect_rc 0 "bench --check without a display: GPU only, OK" "$I/b/bench.sh" --check
FAKE_NOOUT=1 expect_rc 2 "--check NODISPLAY when the session has no output (probe rc 3)" "$I/run.sh" --check
has "launcher-check NODISPLAY the display session has no usable output" "NODISPLAY reason printed"

# ---- package mode (--stage): AppRun (appimage kind) + .desktop + icon + probe; the AppRun --check and run
A=$T/AppDir; mkdir -p "$A/usr/bin" "$A/usr/lib"; fake_bin "$A/usr/bin/nxglue"; fake_probe "$T/probe-bin"
expect_rc 1 "--stage needs the executable staged first" "$G" --profile "$P" --stage "$T/nope"
expect_rc 1 "--stage needs a probe" "$G" --profile "$P" --stage "$A" --probe-bin "$T/none"
expect_rc 0 "--stage writes the package launchers" "$G" --profile "$P" --stage "$A" --probe-bin "$T/probe-bin"
[ -x "$A/AppRun" ] && [ -x "$A/usr/bin/nxlprobe" ] && [ -f "$A/nxglue.png" ] && [ "$(readlink "$A/.DirIcon")" = nxglue.png ]; ok $? "AppRun, probe, icon, .DirIcon staged"
grep -qx 'Name=Fake Game' "$A/nxglue.desktop" && grep -qx 'Exec=nxglue' "$A/nxglue.desktop" && grep -qx 'Icon=nxglue' "$A/nxglue.desktop" &&
  grep -qx 'Comment=A fake port (bring your own game files)' "$A/nxglue.desktop"; ok $? ".desktop from the [launcher] table"
grep -q "^L_KIND=appimage" "$A/AppRun" && ! grep -q 'icd.d/' "$A/AppRun"; ok $? "AppRun is the template, appimage kind"
mkdir -p "$T/pdata/extracted"
FAKE_BIN_DATA=$T/pdata expect_rc 0 "AppRun --check OK (data root = the binary's own)" "$A/AppRun" --check
has "check data root $T/pdata (the binary's own choice)" "AppRun --check reads the data root from the binary"
has "ldpath=$A/usr/bin/../lib" "AppRun --check: the probe sees the AppDir's usr/lib"
FAKE_NO_PATHS=1 expect_rc 0 "AppRun --check OK when the binary prints no data root (data / log checks skipped, said)" "$A/AppRun" --check
has "check data root: not printed in list mode" "AppRun --check names the skipped data-root check"
FAKE_BIN_DATA=$T/pdata FAKE_RC=4 expect_rc 4 "AppRun runs the game with the player's args, exit code kept" "$A/AppRun" --fullscreen
has "fakegame ran: --fullscreen" "AppRun passes no --data-root (the binary's portable default)"
"$G" --profile "$P" --stage "$A" --probe-bin "$T/probe-bin" >/dev/null 2>&1; cp "$A/AppRun" "$T/AppRun.1"
"$G" --profile "$P" --stage "$A" --probe-bin "$T/probe-bin" >/dev/null 2>&1; cmp -s "$A/AppRun" "$T/AppRun.1"; ok $? "--stage is byte-identical on rerun"

# ---- an app's port unit (ports-in-monorepo U2): [launcher] port = <code>; --binary names the app's executable
P2=$T/app/nxglue.profile; mkdir -p "$T/app"; cp "$T/icon.png" "$T/app/"
printf "[port]\nprefix = FAKE\n[launcher]\nport = fake_a\ntitle = Fake Game\nicon = icon.png\ngamedir = fakedir\n" > "$P2"
"$G" --profile "$P2" --target desktop --kind test -o "$I/run-app.sh" > "$T/last" 2>&1 && grep -q "^L_PORT_CODE='fake_a'" "$I/run-app.sh" &&
  grep -q "^L_INI='fake.ini'" "$I/run-app.sh" && grep -q "^L_GAME_LOG='logs/fake.log'" "$I/run-app.sh"
ok $? "port key: L_PORT_CODE, ini and log named after the prefix (the runtime's names)"
FAKE_SETTINGS=fake.ini expect_rc 0 "--check OK for an app port (the binary asked with --port)" "$I/run-app.sh" --check
FAKE_SETTINGS=fake.ini expect_rc 0 "run an app port" "$I/run-app.sh" --windowed
has "fakegame ran: --port fake_a --data-root $I/data extracted --windowed" "run: --port <code> first, then data root, game files, player args"
"$G" --profile "$P2" --target desktop -o "$T/l-def.sh" > "$T/last" 2>&1 && grep -q "^L_EXE='nxglue'" "$T/l-def.sh" && "$G" --profile "$P2" --target desktop --binary other -o "$T/l-bin.sh" > "$T/last" 2>&1 && grep -q "^L_EXE='other'" "$T/l-bin.sh"; ok $? "the executable is nxglue; --binary names a stand-in"
printf '[launcher]\nport = Bad-Code\n' > "$T/bad.profile"
expect_rc 1 "port key refuses a non-code value" "$G" --profile "$T/bad.profile" --target desktop
A2=$T/appdir; mkdir -p "$A2/usr/bin"; fake_bin "$A2/usr/bin/nxglue"
# a port's table stages only a unit of the app (owner 12-13: no package of a port alone)
A3=$T/portdir; mkdir -p "$A3/usr/bin" "$A3/usr/lib"; fake_bin "$A3/usr/bin/nxglue"
expect_rc 1 "--stage of a port's table without --unit is refused (no package of a port alone)" "$G" --profile "$P2" --stage "$A3" --probe-bin "$T/probe-bin"
[ ! -e "$A3/AppRun" ]; ok $? "the refused port stage wrote no AppRun"
expect_rc 1 "--unit must be the table's port" "$G" --profile "$P2" --stage "$A2" --binary nxglue --unit fake_b --probe-bin "$T/probe-bin"
expect_rc 2 "--unit goes with --stage" "$G" --profile "$P2" --target desktop --unit fake_a
expect_rc 0 "--stage of an app unit" "$G" --profile "$P2" --stage "$A2" --binary nxglue --unit fake_a --probe-bin "$T/probe-bin"
[ ! -e "$A2/AppRun" ] && grep -qx 'Exec=nxglue --port fake_a' "$A2/nxglue-fake_a.desktop" && grep -qx 'Icon=nxglue-fake_a' "$A2/nxglue-fake_a.desktop" &&
  [ -f "$A2/nxglue-fake_a.png" ]; ok $? "app unit stage: nxglue-<code>.desktop (Exec --port) + icon, no AppRun"
printf '[port]\nprefix = NXGLUE\n[launcher]\ntitle = nxglue\n' > "$T/app.profile"
expect_rc 0 "--stage of the app's own table (AppRun)" "$G" --profile "$T/app.profile" --stage "$A2" --probe-bin "$T/probe-bin"
FAKE_BIN_DATA=$T/pdata expect_rc 0 "app AppRun --check --port <code> (the unit's prefix and settings file)" "$A2/AppRun" --check --port fake_a
FAKE_BIN_DATA=$T/pdata expect_rc 0 "app AppRun --port <code> runs the unit" "$A2/AppRun" --port fake_a --fullscreen
has "fakegame ran: --port fake_a --fullscreen" "app AppRun passes --port <code> and the player's args"
# governors: the game sets them itself (owner 12-12, sys-host syshost_plat_governors_start); the template keeps no governor code
L=$(dirname "$0")/port-launcher.sh.in
! grep -Eq 'scaling_governor|devfreq|GOV_SAVED' "$L"; ok $? "launcher template sets no CPU / GPU governor (the game does)"
printf '[port]\nprefix = FAKE\n[launcher]\ncpu_governor = yes\n' > "$T/gov.profile"
expect_rc 1 "[launcher] cpu_governor is refused (removed 12-12)" "$G" --profile "$T/gov.profile" --target desktop
echo "launcher selftest: $pass/$n PASS"
[ "$pass" = "$n" ]
