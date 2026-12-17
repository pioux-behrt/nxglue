#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/launcher/gen-launcher.sh: the nxglue launcher template's generator (owner 12-07: "every port's launcher should be nearly
# identical, hence a template"). Shipped in the SDK bundle as tools/launcher/gen-launcher.sh with port-launcher.sh.in and the
# display + Vulkan probe tools/launcher/nxlprobe. A port keeps NO launcher file of its own: the app package gets its AppRun and
# each unit's .desktop entry from this template at `make app-stage` (tools/ports/app.sh, mk/nxglue.mk nxglue-unit-stage), the
# app writes per-game launchers from it (`nxglue --write-launchers`), and test / board / bench launchers come from the same
# generator (nxglue-ops launch/launcher-gen.sh). The executable is always the app's one `nxglue` (owner 12-13: no port
# executable of its own). A port's only input is the typed [launcher] table of its nxglue.profile (plus [port] prefix):
#
#   [launcher]          key = value; "#" starts a comment; all optional but port
#   port          the app's port unit code (ports-in-monorepo U2): the launcher runs `nxglue --port <port>`; names default
#                 to it (title, gamedir; ini and game_log to the env prefix in lower case, as the runtime names them). Only
#                 the app's own table (its AppRun, the game list) has no port.
#   title         the player-facing name: .desktop Name=, board launcher file "<title>.sh"   default = port
#   comment       .desktop Comment= (one line)                                             default none
#   icon          the package icon, a PNG path relative to the profile's folder              default none (no icon staged)
#   gamedir       the port's folder under the board ports folder                           default = port
#   bindir        binaries under gamedir                    default bin
#   data          data root under gamedir                   default data
#   arg           game files argument, under data ("" none) default extracted
#   ini           the settings file name                    default <prefix>.ini (lower case)
#   game_log      the game's log under the data root        default logs/<prefix>.log (nxglue log policy)
#   caches        per-OS driver cache files under data/cache   default "vk_pipelines.bin vk_pipelines.bin.tag"
#   core_dumps    yes | no                                  default no
#   keep_logs     per-run launcher logs kept                default 20
# No key sets an environment variable: library settings live in the port's profile / ini (owner 12-06 "no setenv to configure
# a library"); the launcher sets only launcher / player env (display socket, Vulkan device choice, settings file path, saves, font).
#
# usage: gen-launcher.sh --profile P --target desktop|rocknix|batocera|board [--kind play|test|bench] [options] [-o OUT]
#        gen-launcher.sh --profile P --stage APPDIR [--exe-dir usr/bin] [--probe-bin FILE] [--unit CODE] [--binary NAME]
#   --stage APPDIR  the app package's launchers, from the app's table (no port): APPDIR/AppRun (appimage kind, with --check;
#                   the caller names the port: `AppRun --port <code>`), APPDIR/nxglue.desktop, the icon (APPDIR/nxglue.png +
#                   .DirIcon) and the probe next to the binary (APPDIR/usr/bin/nxlprobe). A port's table needs --unit.
#   --unit CODE     (with --stage) one unit of the app package (U2): only APPDIR/nxglue-CODE.desktop (Exec=nxglue --port
#                   CODE) + nxglue-CODE.png and the probe. CODE must be the table's [launcher] port.
#   --binary NAME   the executable's file name (default nxglue, the app's one executable; tests name a stand-in)
#   board = a board launcher (ROCKNIX and Batocera are told apart at run time; the values are those of --target rocknix)
#   Per-run options (not port facts): --gamedir D --bindir D --data D --arg A --ini NAME --ini-file F (launcher points the game
#   at F) --save D (scratch saves) --gpu NAME|vvvv:dddd (MESA_VK_DEVICE_SELECT, never an ICD path) --font F --libmali yes|no
#   --probe P --tag T --keep-logs N --game-log L --caches "F ..." --core-dumps yes|no
#   --game-list yes  the app's game list launcher (runs the binary alone, no port): --check asks the list (--games) instead of a port's settings
#   --body FILE (bench kind: inserted after the values) -o OUT (mode 755, written by rename; default stdout)
# Env NXGLUE_LAUNCHER_REV: the revision named in the header (default: the bundle VERSION, else the git commit of this folder).
# Exit 0 written; 1 bad input (profile, field, body); 2 usage. bash + POSIX tools, no Python.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tpl=${NXGLUE_LAUNCHER_TEMPLATE:-$here/port-launcher.sh.in}
die() { echo "gen-launcher: $*" >&2; exit "${2:-1}"; }
profile= target= kind=play stage= exe_dir=usr/bin probe_bin= body= out=
o_glist=no o_binary= o_unit= o_gamedir= o_bindir= o_data= o_arg= arg_set=0 o_ini= ini_file= save= gpu= font= libmali= probe= tag= o_keep= o_glog= o_caches= o_core=
argv=("$@")
while [ $# -gt 0 ]; do
  case $1 in -h|--help) sed -n '2,/^set -euo/p' "$0" | sed '$d'; exit 0 ;; esac
  [ $# -ge 2 ] || die "option $1 needs a value" 2
  case $1 in
    --profile) profile=$2 ;; --target) target=$2 ;; --kind) kind=$2 ;; --stage) stage=$2 ;; --exe-dir) exe_dir=$2 ;;
    --probe-bin) probe_bin=$2 ;; --gamedir) o_gamedir=$2 ;; --bindir) o_bindir=$2 ;; --data) o_data=$2 ;;
    --arg) o_arg=$2; arg_set=1 ;; --ini) o_ini=$2 ;; --ini-file) ini_file=$2 ;; --save) save=$2 ;; --gpu) gpu=$2 ;;
    --font) font=$2 ;; --libmali) libmali=$2 ;; --probe) probe=$2 ;; --tag) tag=$2 ;; --keep-logs) o_keep=$2 ;;
    --game-log) o_glog=$2 ;; --caches) o_caches=$2 ;; --core-dumps) o_core=$2 ;; --game-list) o_glist=$2 ;;
    --body) body=$2 ;; -o) out=$2 ;; --binary) o_binary=$2 ;; --unit) o_unit=$2 ;;
    *) die "unknown option $1 (see -h)" 2 ;;
  esac
  shift 2
done
[ -n "$profile" ] || die "need --profile <the port's nxglue.profile> (see -h)" 2
[ -f "$profile" ] || die "no profile $profile"
[ -n "$stage" ] || [ -n "$target" ] || die "need --target or --stage (see -h)" 2
[ -z "$o_unit" ] || [ -n "$stage" ] || die "--unit goes with --stage (an app unit's package launchers)" 2

# ---- the port's table: [port] prefix + [launcher] keys -> "section.key<TAB>value"
kv=$(awk '
  { sub(/[ \t]+#.*$/, ""); sub(/^[ \t]*#.*$/, "") }
  /^[ \t]*\[/ { s = $0; gsub(/[ \t\[\]]/, "", s); sec = tolower(s); next }
  /=/ { i = index($0, "="); k = substr($0, 1, i - 1); v = substr($0, i + 1)
        gsub(/^[ \t]+|[ \t]+$/, "", k); gsub(/^[ \t]+|[ \t]+$/, "", v)
        if (v ~ /^".*"$/) v = substr(v, 2, length(v) - 2)
        key = sec "." tolower(k); if (!(key in seen)) { seen[key] = 1; print key "\t" v } }
' "$profile")
get() { printf '%s\n' "$kv" | awk -F'\t' -v k="$1" -v d="$2" 'BEGIN { r = d } $1 == k { r = $2 } END { print r }'; }
has() { printf '%s\n' "$kv" | awk -F'\t' -v k="$1" '$1 == k { f = 1 } END { exit !f }'; }
KNOWN=" port title comment icon gamedir bindir data arg ini game_log caches core_dumps keep_logs "
for k in $(printf '%s\n' "$kv" | awk -F'\t' '$1 ~ /^launcher\./ { sub(/^launcher\./, "", $1); print $1 }'); do
  case $k in cpu_governor)
    die "$profile [launcher] cpu_governor: removed (owner 12-12: the game sets the CPU and GPU governors itself, sys-host syshost_plat_governors_start; NXGLUE_GOVERNOR)" ;; esac
  case $k in binary)
    die "$profile [launcher] binary: removed (owner 12-13: every port runs in the one app executable, nxglue --port <port>)" ;; esac
  case $k in prefixed_env|env|turnip_autotune|log|tag|gptokeyb)
    die "$profile [launcher] $k: removed (owner 12-06: no setenv to configure a library; per-run log/tag are generator flags)" ;; esac
  case $KNOWN in *" $k "*) ;; *) die "$profile [launcher] $k: unknown key (keys:$KNOWN)" ;; esac
done
has port.prefix || die "$profile has no [port] prefix"
pfx=$(get port.prefix ""); exe=${o_binary:-nxglue}
case $exe in ''|*/*|*' '*) die "--binary '$exe' is not a plain file name" ;; esac
pcode=$(get launcher.port "")
case $pcode in *[!a-z0-9_]*) die "$profile [launcher] port '$pcode' is not a port code (a-z 0-9 _)" ;; esac
name=${pcode:-$exe}   # (the names that default to the binary default to the port code in an app)
case $pfx in ''|*[!A-Z0-9_]*) die "$profile [port] prefix '$pfx' is not an upper-case name" ;; esac
title=$(get launcher.title "$name"); comment=$(get launcher.comment ""); icon=$(get launcher.icon "")
case $title in */*|.*) die "$profile [launcher] title '$title' may not hold / or start with ." ;; esac
yn() { case $2 in yes|no) ;; *) die "$1 must be yes or no (is '$2')" ;; esac; }
gamedir=${o_gamedir:-$(get launcher.gamedir "$name")}
bindir=${o_bindir:-$(get launcher.bindir bin)}
data=${o_data:-$(get launcher.data data)}
if [ $arg_set = 1 ]; then arg=$o_arg; else arg=$(get launcher.arg extracted); fi
lpfx=$(printf "%s" "$pfx" | tr "A-Z" "a-z")   # (an app port: the runtime names its ini and log after the env prefix in lower case)
lname=$exe; [ -z "$pcode" ] || lname=$lpfx
ini=${o_ini:-$(get launcher.ini "$lname.ini")}
game_log=${o_glog:-$(get launcher.game_log "logs/$lname.log")}
core=${o_core:-$(get launcher.core_dumps no)}; yn core_dumps "$core"; yn --game-list "$o_glist"
caches=${o_caches:-$(get launcher.caches "vk_pipelines.bin vk_pipelines.bin.tag")}
keep=${o_keep:-$(get launcher.keep_logs 20)}
case $keep in ''|*[!0-9]*) die "keep_logs must be a number" 2 ;; esac
case $gpu in *ICD*|*icd*|*.json|/*) die "--gpu takes a device name or vendor:device, not a driver file ($gpu)" ;; esac

q() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }
rev=${NXGLUE_LAUNCHER_REV:-}
if [ -z "$rev" ] && [ -f "$here/../../VERSION" ]; then rev="SDK $(cat "$here/../../VERSION")"; fi
[ -n "$rev" ] || rev=$(git -C "$here" log -1 --format=%h -- . 2>/dev/null || true)
[ -n "$rev" ] || rev=uncommitted

# ---- one launcher: values block + template.  emit TARGET KIND GAMEDIR PORTS_REL PROBE CMD
emit() {
  local t=$1 k=$2 gd=$3 prel=$4 pr=$5 cmd=$6 lm=$libmali bodyname= src values
  [ -n "$lm" ] || { [ "$t" = desktop ] && lm=no || lm=yes; }
  yn --libmali "$lm"
  values=$(
    echo "L_PORT=$(q "$name")"
    echo "L_PORT_CODE=$(q "$pcode")"
    echo "L_PREFIX=$(q "$pfx")"
    echo "L_EXE=$(q "$exe")"
    echo "L_TARGET=$t"
    echo "L_KIND=$k"
    echo "L_PORTS=$(q "$prel")"
    echo "L_GAMEDIR=$(q "$gd")"
    if [ "$k" = appimage ]; then echo "L_BINDIR='.'"; echo "L_DATA=''"; echo "L_ARG=''"
    else echo "L_BINDIR=$(q "$bindir")"; echo "L_DATA=$(q "$data")"; echo "L_ARG=$(q "$arg")"; fi
    echo "L_INI=$(q "$ini")"
    echo "L_INI_FILE=$(q "$ini_file")"
    echo "L_SAVE=$(q "$save")"
    echo "L_GPU=$(q "$gpu")"
    echo "L_FONT=$(q "$font")"
    echo "L_LIBMALI=$lm"
    echo "L_PROBE=$(q "$pr")"
    echo "L_TAG=$(q "${tag:-$k}")"
    echo "L_KEEP_LOGS=$keep"
    echo "L_GAME_LOG=$(q "$game_log")"
    echo "L_CACHES=$(q "$caches")"
    echo "L_CORE_DUMPS=$core"
    echo "L_GAME_LIST=$o_glist"
  )
  [ -z "$body" ] || bodyname=$(basename "$body")
  src="template tools/launcher/port-launcher.sh.in${bodyname:+, body $bodyname}"
  awk -v vals="$values" -v hdr="generated by nxglue tools/launcher/gen-launcher.sh ($rev, $src) from: $cmd" -v bodyf="$body" '
    /^# @@GENERATED@@$/ { print "# " hdr; next }
    /^@@VALUES@@$/ { print vals; next }
    /^@@BENCH_BODY@@$/ {
      if (bodyf != "") { first = 1
        while ((getline l < bodyf) > 0) { if (first && l ~ /^#!/) { first = 0; continue } first = 0; print l } close(bodyf) }
      else print "  :"
      next }
    { print }' "$tpl"
}
# the command line in the header: profile and body by file name, no -o / --stage / --probe-bin (same inputs -> same bytes
# wherever the files are)
cmdline() {
  local c="gen-launcher.sh" skip= a
  for a in "${argv[@]}"; do
    case $skip in o) skip=; continue ;; f) skip=; a=$(basename "$a") ;; esac
    case $a in -o|--stage|--probe-bin) skip=o; continue ;; --profile|--body) skip=f ;; esac
    case $a in *[[:space:]]*|'') c="$c $(q "$a")" ;; *) c="$c $a" ;; esac
  done
  printf '%s' "$c"
}
# write DEST from stdin by rename (never over a running launcher), checked with bash -n when $2 = sh
put() { local t=$1.gen.$$; cat > "$t"; if [ "${2:-}" = sh ] && ! bash -n "$t"; then rm -f "$t"; die "generated $1 does not parse (bash -n)"; fi
        chmod "${3:-755}" "$t"; mv -f "$t" "$1"; }

if [ -n "$stage" ]; then
  # ---- package mode: AppRun + .desktop + icon + probe
  [ -z "$target$body" ] || die "--stage takes no --target / --body" 2
  [ -d "$stage" ] || die "--stage $stage is not a folder (stage the package first)"
  [ -x "$stage/$exe_dir/$exe" ] || die "--stage: no executable $stage/$exe_dir/$exe"
  [ -n "$o_unit" ] || [ -z "$pcode" ] || die "--stage: $profile is a port's table ([launcher] port $pcode): it stages one unit of the app (--unit $pcode); a package of a port alone is gone (owner 12-13)"
  [ -n "$probe_bin" ] || probe_bin=$here/nxlprobe
  [ -x "$probe_bin" ] || die "no probe $probe_bin (the SDK bundle's tools/launcher/nxlprobe; --probe-bin FILE)"
  [ -z "$o_unit" ] || [ "$o_unit" = "$pcode" ] || die "--unit $o_unit: $profile [launcher] port is '${pcode:-<none>}' (an app unit's table names its code)"
  dn=$exe ex=$exe; [ -z "$o_unit" ] || dn=nxglue-$pcode ex="$exe --port $pcode"
  [ -n "$o_unit" ] || emit desktop appimage "$exe_dir" . "nxlprobe" "$(cmdline)" | put "$stage/AppRun" sh 755
  put "$stage/$exe_dir/nxlprobe" bin 755 < "$probe_bin"
  { echo "[Desktop Entry]"; echo "Type=Application"; echo "Name=$title"; [ -z "$comment" ] || echo "Comment=$comment"
    echo "Exec=$ex"; echo "Icon=$dn"; echo "Categories=Game;"; echo "Terminal=false"
    echo "X-nxglue-Generated=gen-launcher.sh ($rev) from $(basename "$profile") [launcher]"; } | put "$stage/$dn.desktop" txt 644
  if [ -n "$icon" ]; then
    case $icon in /*) ip=$icon ;; *) ip=$(dirname "$profile")/$icon ;; esac
    [ -f "$ip" ] || die "$profile [launcher] icon $icon: no file $ip"
    put "$stage/$dn.png" bin 644 < "$ip"; [ -n "$o_unit" ] || ln -sfn "$dn.png" "$stage/.DirIcon"
  fi
  echo "gen-launcher: staged ${o_unit:+(unit $o_unit) }$([ -n "$o_unit" ] || echo "AppRun, ")$dn.desktop${icon:+, $dn.png}, $exe_dir/nxlprobe in $stage ($rev)"
  exit 0
fi

case $target in desktop|rocknix|batocera) ;; board) target=rocknix ;; *) die "--target must be desktop, rocknix, batocera or board" 2 ;; esac
case $kind in play|test|bench) ;; appimage) die "the appimage kind comes from --stage" 2 ;; *) die "--kind must be play, test or bench" 2 ;; esac
if [ "$kind" = bench ]; then
  [ -n "$body" ] && [ -f "$body" ] || die "bench kind needs --body FILE"
else
  [ -z "$body" ] || die "--body is for --kind bench only" 2
fi
# desktop and bench launchers sit in their game folder; board play/test launchers in the ports folder next to <gamedir>/
if [ -z "$o_gamedir" ] && { [ "$kind" = bench ] || [ "$target" = desktop ]; }; then gamedir=.; fi
if [ -z "$probe" ]; then
  if [ "$target" = desktop ]; then probe=nxlprobe
  elif [ "$kind" = bench ] || [ "$gamedir" != . ]; then probe=../.rock5/nxlprobe
  else probe=.rock5/nxlprobe; fi
fi
prel=.; [ "$kind" = bench ] && prel=..
if [ -n "$out" ]; then emit "$target" "$kind" "$gamedir" "$prel" "$probe" "$(cmdline)" | put "$out" sh 755
else emit "$target" "$kind" "$gamedir" "$prel" "$probe" "$(cmdline)"; fi
