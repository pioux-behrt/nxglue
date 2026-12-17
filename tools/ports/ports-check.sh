#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/ports/ports-check.sh [--root DIR] [code...]: the port folder rules (ports-in-monorepo section 2, owner 12-08), seconds,
# no build. `make ports-check` and `make check` run it over every ports/<code>/; the gate PRE runs it for the ports a
# proposal touches. Rules, per port:
#   files     a port folder tracks no binary, archive or game file (.o .a .so .nso .nca .nsp .xci .nsz .xcz .npdm .nacp .keys,
#             icon_*.dat), no work folder (exefs/ romfs/ control/ extracted/ generated*/ build/), no file over 256 KB,
#             no nxglue.lock or .nxglue-deleted.tsv (the one table is ports/deny.tsv), no Makefile or *.mk at all (owner 12-13:
#             no standalone port build; the unit is built only inside the app, from the bundle's mk/nxglue-port.mk);
#             ports/ itself holds only README.md GAMES.md .gitignore deny.tsv budget.tsv ship.tsv games.tsv and the port folders
#   boundary  the unit build's input: nxglue.profile has a [unit] section with a name (a C name) and a game row (upper-case
#             tags), only the keys name game use extra_bases, use words of mk/nxglue.mk, extra_bases as module@0x<hex>;
#             each #include in its C/C++ sources names a file of the port or a bundle header (tools/sdk/mksdk.sh
#             --list-headers), never `..`, an absolute path, core/ modules/ shared/, or a library header the bundle lacks
#   deny      tools/dup_check.py --deny-only ports/<code> (ports/deny.tsv): code a library move deleted may not come back
#   setenv    no setenv/putenv of a library variable (NXGLUE_ GFXHOST_ SYSHOST_ INPUTHOST_ AUDIOHOST_ GUESTLIFTER_) outside
#             test files, but on a line marked `// GAP: <proposal-id>` (owner 12-06)
#   budget    the port's code lines (non-blank lines of *.c *.h *.cc *.cpp *.mm *.inc outside test/) <= its ports/budget.tsv row
#   variants  a ports/<code>/shader_variants.txt passes gfx-host tools/variant_list_check.sh (hash-only, the record format)
#   ship      the port has exactly one ports/ship.tsv row, status ship or held (held with a reason); no row without a folder
#   planned   a data-only folder (owner 12-14): port.profile with `status = planned` in [port], no nxglue.profile. It holds only
#             port.profile and README.md, and has no ports/ship.tsv row; the boundary, deny, setenv, budget and ship rules do not apply.
#             The app build reads ship.tsv, so a planned folder never enters it.
# The gap rule (a GAP id needs an open proposal) and the exports rule (needs a build) are the gate's (nxglue-ops), not here.
# --root DIR: the repo whose ports/ is checked (default this checkout; the self-test uses a fixture). The library side (bundle
# header list, library files, dup_check) is always this checkout. Output: `PASS|FAIL|INFO <rule> <code>: ...`; exit 1 on a FAIL.
set -u
LIB=$(cd "$(dirname "$0")/../.." && pwd)
ROOT=$LIB
if [ "${1:-}" = --root ]; then ROOT=$(cd "${2:?--root DIR}" && pwd) || exit 2; shift 2; fi
P=$ROOT/ports
[ -d "$P" ] || { echo "FAIL ports: no ports/ folder in $ROOT"; exit 1; }
PY=${PORTS_CHECK_PY:-python3}
T=$(mktemp -d "${TMPDIR:-/tmp}/ports-check.XXXXXX"); trap 'rm -rf "$T"' EXIT
rc=0
out() { echo "$1"; case $1 in FAIL*) rc=1;; esac; }
lsf() { git -C "$ROOT" ls-files -co --exclude-standard -- "$@" 2>/dev/null | while IFS= read -r f; do [ -e "$ROOT/$f" ] && echo "$f"; done; }   # tracked + new, not ignored, in the work tree

# ---- ports/ itself
codes=()
while IFS= read -r f; do
  case $f in
    ports/README.md|ports/.gitignore|ports/deny.tsv|ports/budget.tsv|ports/ship.tsv|ports/games.tsv|ports/GAMES.md) ;;
    ports/*/*) c=${f#ports/}; c=${c%%/*}; [[ " ${codes[*]-} " == *" $c "* ]] || codes+=("$c") ;;
    *) out "FAIL files ports: $f: only README.md GAMES.md .gitignore deny.tsv budget.tsv ship.tsv games.tsv and port folders live directly in ports/" ;;
  esac
done < <(lsf ports | sort)
for f in deny.tsv budget.tsv ship.tsv; do [ -f "$P/$f" ] || out "FAIL files ports: ports/$f missing"; done
want=("$@"); [ ${#want[@]} -gt 0 ] || want=(${codes[@]+"${codes[@]}"})

# ---- the library side: bundle headers, library files (outside ports/), the table rows
(cd "$LIB" && bash tools/sdk/mksdk.sh --list-headers) | sed 's|^include/||' | sort -u > "$T/bundle" \
  || { out "FAIL boundary ports: tools/sdk/mksdk.sh --list-headers failed"; }
git -C "$LIB" ls-files -- '*.h' '*.hpp' '*.inc' | grep -Ev '^ports/|(^|/)(tests?|third_party)/' > "$T/lib"
rows() { grep -v '^#' "$P/$1" 2>/dev/null | awk -F'\t' 'NR > 0 && $1 != "code" && NF >= 2'; }
# has <list> <path>: the list holds <path> or a file ending in /<path>
has() { awk -v p="$2" 'BEGIN{n=length(p)} $0==p || (length($0)>n && substr($0,length($0)-n)=="/"p) {f=1; exit} END{exit !f}' "$1"; }

# ship rows without a folder
while IFS=$'\t' read -r c st rest; do [ -d "$P/$c" ] || out "FAIL ship $c: ports/ship.tsv row without a ports/$c/ folder"; done < <(rows ship.tsv)

[ ${#want[@]} -gt 0 ] || { echo "ports-check: ok (0 ports)"; exit $rc; }
RE_ENV='(^|[^A-Za-z0-9_])(setenv|putenv)[[:space:]]*\([[:space:]]*"(NXGLUE|GFXHOST|SYSHOST|INPUTHOST|AUDIOHOST|GUESTLIFTER)_'
TESTS='(^|/)(tests?|port-tests)/|(^|/)(t_[^/]*\.c|test_[^/]*|[^/]*_test\.[^/]*|[^/]*_selftest\.sh)$'
SRC='\.(c|h|cc|cpp|mm|inc)$'
for c in "${want[@]}"; do
  d=$P/$c; n0=$rc
  [ -d "$d" ] || { out "FAIL files $c: no ports/$c/ folder"; continue; }
  lsf "ports/$c" | sed "s|^ports/$c/||" > "$T/files"
  # -- planned (owner 12-14): a data-only folder, port.profile `status = planned` and no nxglue.profile
  if [ ! -f "$d/nxglue.profile" ] && [ -f "$d/port.profile" ] \
     && awk '/^[ \t]*\[/ { s = $0; gsub(/[ \t\[\]]/, "", s); next } s == "port" { k = $0; sub(/=.*/, "", k); gsub(/[ \t]/, "", k); v = $0; sub(/^[^=]*=/, "", v); gsub(/^[ \t]+|[ \t]+$/, "", v); if (k == "status" && v == "planned") f = 1 } END { exit !f }' "$d/port.profile"; then
    bad=0
    while IFS= read -r f; do case $f in port.profile|README.md) ;; *) out "FAIL planned $c: $f: a planned folder holds only port.profile and README.md"; bad=1;; esac; done < "$T/files"
    [ -n "$(rows ship.tsv | awk -F'\t' -v c="$c" '$1 == c')" ] && { out "FAIL planned $c: has a ports/ship.tsv row (a planned port is not built or shipped; drop the row or the status)"; bad=1; }
    [ $bad = 0 ] && out "PASS planned $c (data only, no ship row)"
    [ $rc = $n0 ] && echo "ports-check $c: ok (planned)"
    continue
  fi
  # -- files
  bad=0
  while IFS= read -r f; do
    why=
    case $f in
      *.o|*.a|*.so|*.so.*|*.nso|*.nca|*.nsp|*.xci|*.nsz|*.xcz|*.npdm|*.nacp|*.keys|icon_*.dat|*/icon_*.dat) why="binary or game file";;
      nxglue.lock|*/nxglue.lock|.nxglue-deleted.tsv|*/.nxglue-deleted.tsv) why="per-repo file (ports/deny.tsv and the tree's own bundle replace it)";;
      exefs/*|*/exefs/*|romfs/*|*/romfs/*|control/*|*/control/*|extracted/*|generated*/*|build/*|*/build/*) why="work folder (game files or build output)";;
      Makefile|*/Makefile|GNUmakefile|*/GNUmakefile|makefile|*/makefile|*.mk) why="a make file (owner 12-13: no port build of its own; the unit's values are nxglue.profile [unit] rows)";;
    esac
    [ -z "$why" ] && [ -f "$d/$f" ] && [ "$(stat -c %s "$d/$f")" -gt 262144 ] && why="over 256 KB"
    [ -n "$why" ] && { out "FAIL files $c: $f: $why"; bad=1; }
  done < "$T/files"
  [ $bad = 0 ] && out "PASS files $c ($(wc -l < "$T/files") files)"
  # -- boundary: the unit build's values (nxglue.profile [unit]; mk/nxglue-port.mk reads them)
  pf=$d/nxglue.profile; bad=0
  if [ ! -f "$pf" ]; then out "FAIL boundary $c: no nxglue.profile"; bad=1
  else
    awk '/^[ \t]*\[/ { s = $0; gsub(/[ \t\[\]]/, "", s); next } s == "unit" && !/^[ \t]*(#|$)/ { print }' "$pf" > "$T/unit"
    grep -qE '^[[:space:]]*\[unit\][[:space:]]*$' "$pf" || { out "FAIL boundary $c: nxglue.profile has no [unit] section (name, game, use: the unit build's values)"; bad=1; }
    uv() { awk -v k="$1" '{ n = index($0, "="); kk = substr($0, 1, n - 1); gsub(/[ \t]/, "", kk); if (n && kk == k) { v = substr($0, n + 1); gsub(/^[ \t]+|[ \t]+$/, "", v); print v; exit } }' "$T/unit"; }
    while IFS= read -r l; do k=${l%%=*}; k=${k//[[:space:]]/}
      case $k in name|game|use|extra_bases) ;; *) out "FAIL boundary $c: nxglue.profile [unit] $k: unknown row (name game use extra_bases)"; bad=1;; esac
    done < "$T/unit"
    v=$(uv name); [[ $v =~ ^[a-z][a-z0-9_]*$ ]] || { out "FAIL boundary $c: [unit] name '${v}' is not a lower-case C name"; bad=1; }
    v=$(uv game); [[ $v =~ ^[A-Z][A-Z0-9_]*( [A-Z][A-Z0-9_]*)*$ ]] || { out "FAIL boundary $c: [unit] game '${v}' is not upper-case tag names"; bad=1; }
    for w in $(uv use); do case " core binders gfx-host sys-host sys-host-movie input-host guest-lifter rt rt-bridge audio-sdl input-sdl imgui port-config port " in
      *" $w "*) ;; *) out "FAIL boundary $c: [unit] use '$w' is not a mk/nxglue.mk part"; bad=1;; esac; done
    for w in $(uv extra_bases); do [[ $w =~ ^[a-z][a-z0-9_]*@0x[0-9a-fA-F]+$ ]] || { out "FAIL boundary $c: [unit] extra_bases '$w' is not module@0x<hex>"; bad=1; }; done
  fi
  # -- boundary: includes
  grep -E "$SRC" "$T/files" | grep -Ev '(^|/)third_party/' > "$T/src" || true
  : > "$T/inc"
  while IFS= read -r f; do
    grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"][^>"]+[>"]' "$d/$f" 2>/dev/null \
      | sed -E "s|^([0-9]+):[^<\"]*[<\"]([^>\"]+)[>\"].*|$f:\\1\t\\2|" >> "$T/inc"
  done < "$T/src"
  while IFS=$'\t' read -r loc inc; do
    case $inc in
      /*|../*|*/../*|..) out "FAIL boundary $c: $loc: #include $inc (a path outside the port)"; bad=1; continue;;
      core/*|modules/*|shared/*|*/core/*|*/modules/*|*/shared/*) out "FAIL boundary $c: $loc: #include $inc (a library source path; include the bundle header)"; bad=1; continue;;
    esac
    has "$T/files" "$inc" && continue
    has "$T/bundle" "$inc" && continue
    has "$T/lib" "$inc" || continue        # a system / SDL3 / Vulkan / dependency header
    out "FAIL boundary $c: $loc: #include $inc is a library header the SDK bundle does not ship ($(grep -m1 -E "(^|/)${inc//./\\.}\$" "$T/lib"))"; bad=1
  done < "$T/inc"
  [ $bad = 0 ] && out "PASS boundary $c ($(wc -l < "$T/inc") includes)"
  # -- deny
  o=$(cd "$LIB" && timeout "${PORTS_CHECK_TIMEOUT:-120}" $PY tools/dup_check.py --deny-only "$d" 2>&1); drc=$?
  last=$(printf '%s\n' "$o" | tail -1)
  if [ $drc = 0 ] && [[ $last == "dup-deny: ok"* ]]; then out "PASS deny $c (${last#dup-deny: })"
  else printf '%s\n' "$o" | grep -a 'is back at' | head -20 | sed -E "s|^dup-deny: [^ ]+ |FAIL deny $c: |" | while IFS= read -r l; do echo "$l"; done
    out "FAIL deny $c: ${last:0:200} (deleted library-copy code is back: call the library; revise the ports/deny.tsv row in the same commit only if the deletion turns out live)"; fi
  # -- setenv
  e=$(cd "$d" && grep -nHIE "$RE_ENV" $(grep -E "$SRC" "$T/files" | grep -Ev "$TESTS") /dev/null 2>/dev/null | grep -av 'GAP:' | head -5)
  if [ -n "$e" ]; then printf '%s\n' "$e" | cut -c1-200 | while IFS= read -r l; do echo "FAIL setenv $c: $l"; done
    out "FAIL setenv $c: a port states library settings in its port table / profile values, never by setenv/putenv (owner 12-06); a missing field is a library gap"
  else out "PASS setenv $c"; fi
  # -- budget
  lines=$(cd "$d" && grep -E "$SRC" "$T/files" | grep -Ev '(^|/)(test|tests)/' | while IFS= read -r f; do grep -cv '^[[:space:]]*$' "$f"; done | awk '{s += $1} END {print s + 0}')
  b=$(rows budget.tsv | awk -F'\t' -v c="$c" '$1 == c {print $2}')
  if [ -z "$b" ]; then out "FAIL budget $c: no ports/budget.tsv row ($lines code lines; the import writes it)"
  elif [ "$lines" -gt "$b" ]; then out "FAIL budget $c: $lines code lines > budget $b (generic code belongs in a library; a raise needs a note with the game-unique reason)"
  else out "PASS budget $c ($lines / $b lines)"; fi
  # -- variants (install-pipelines 12-11): a shipped shader variant list is hash-only (gfx-host docs/VARIANT-LISTS.md)
  if [ -f "$d/shader_variants.txt" ]; then
    if vl=$(sh "$LIB/modules/gfx-host/tools/variant_list_check.sh" "$d/shader_variants.txt" 2>&1); then out "PASS variants $c ($(printf '%s' "$vl" | sed 's/^.*: OK: //'))"
    else out "FAIL variants $c: $(printf '%s' "$vl" | head -1)"; fi
  fi
  # -- ship
  s=$(rows ship.tsv | awk -F'\t' -v c="$c" '$1 == c')
  case $(printf '%s' "$s" | grep -c .) in
    0) out "FAIL ship $c: no ports/ship.tsv row (an import adds the port as held)";;
    1) st=$(printf '%s' "$s" | cut -f2); why=$(printf '%s' "$s" | cut -f3)
       case $st in ship) out "PASS ship $c (ship)";;
         held) [ -n "$why" ] && [ "$why" != - ] && out "PASS ship $c (held: $why)" || out "FAIL ship $c: held without a reason";;
         *) out "FAIL ship $c: status '$st' (ship or held)";; esac;;
    *) out "FAIL ship $c: more than one ports/ship.tsv row";;
  esac
  [ $rc = $n0 ] && echo "ports-check $c: ok"
done
[ $rc = 0 ] && echo "ports-check: ok (${#want[@]} ports)" || echo "ports-check: FAIL"
exit $rc
