#!/bin/sh
# SPDX-License-Identifier: MIT
# gfx-host: record a port's shipped shader variant list with a warp tour (docs/VARIANT-LISTS.md). Dev tool, never
# shipped. The port supplies only its warp points (its primary warp method, sys-host syshost_warp: <PREFIX>_WARP) and a
# runner that starts one game run; this script arms the points, has the library record every variant the game builds
# (NXGLUE_DEBUG_TEST=record_keys), merges the runs, writes the header and checks the result (tools/variant_list_check.sh).
#
# variant_tour.sh -p <PREFIX> -w <points> -r <runner> -o <out list> -d <work dir> [-n <points per run>] [-a <first frame>]
#                 [-g <frames between points>] [-m <old list to merge>]
#   <points>  a file (one point per line, '#' comments; the first column is used) or a comma list: what
#             <PREFIX>_WARP takes (a table id, <a>:<b>, the backend's raw form)
#   <runner>  runner <run name> <run dir> VAR=value...: runs the game once with those variables set, writes the game's
#             log to <run dir>/game.log and returns when the run ends (the port's harness: gamerun, timeout, scratch
#             save, audio off). Its exit status is logged, not fatal: a run that crashes after it recorded still counts.
#   -n        points per run (default 1: a warp that needs the title screen cannot chain); at most 16 (syshost_warp)
#   -a / -g   the first point's earliest frame (default 0: a backend that redirects the game's first stage load, e.g.
#             a port whose backend redirects that load, must be armed before it) and the gap to the next one of the same run (default 1800)
#   -m        an earlier list of the same port: its records are kept (the merge is a sorted union)
# Out: <out list> (header + sorted unique records), <work dir>/tour.tsv (point, run, rc, arrived, new records).
# Exit 0 when every point arrived, the list passes the check and holds at least one record. A point that did not
# arrive fails the tour (its records would be only the boot path), with the list still written.
set -u
pfx= pts= run= out= wd= per=1 at=0 gap=1800 old=
while getopts p:w:r:o:d:n:a:g:m: o; do
    case $o in
        p) pfx=$OPTARG ;; w) pts=$OPTARG ;; r) run=$OPTARG ;; o) out=$OPTARG ;; d) wd=$OPTARG ;;
        n) per=$OPTARG ;; a) at=$OPTARG ;; g) gap=$OPTARG ;; m) old=$OPTARG ;;
        *) sed -n '2,20p' "$0" >&2; exit 2 ;;
    esac
done
[ -n "$pfx" ] && [ -n "$pts" ] && [ -n "$run" ] && [ -n "$out" ] && [ -n "$wd" ] || { sed -n '2,20p' "$0" >&2; exit 2; }
[ "$per" -ge 1 ] && [ "$per" -le 16 ] || { echo "variant_tour: -n 1..16" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$wd" || exit 1
if [ -f "$pts" ]; then sed -e 's/#.*//' -e 's/[[:space:]].*//' "$pts" | grep . > "$wd/points.txt"
else printf '%s\n' "$pts" | tr ',' '\n' | grep . > "$wd/points.txt"; fi
np=$(wc -l < "$wd/points.txt")
[ "$np" -ge 1 ] || { echo "variant_tour: no points" >&2; exit 2; }
echo "[tour] $np points, $per per run" >&2
printf 'point\trun\trc\tarrived\tnew_records\n' > "$wd/tour.tsv"
: > "$wd/all.txt"
[ -n "$old" ] && [ -f "$old" ] && grep -E '^[GC] ' "$old" >> "$wd/all.txt"
k=0 miss=0
split -l "$per" "$wd/points.txt" "$wd/chunk." || exit 1
for c in "$wd"/chunk.*; do
    k=$((k + 1)); name=tour$k; rd="$wd/$name"
    rm -rf "$rd"; mkdir -p "$rd"
    spec= f=$at
    while read -r p; do spec="${spec:+$spec;}$p@$f"; f=$((f + gap)); done < "$c"
    before=$(sort -u "$wd/all.txt" | wc -l)
    "$run" "$name" "$rd" "${pfx}_WARP=$spec" "NXGLUE_DEBUG_TEST=record_keys=$rd/keys.txt" "NXGLUE_DEBUG_FEATURE=shader_seen=0" > "$rd/runner.out" 2>&1
    rc=$?
    [ -f "$rd/keys.txt" ] && grep -E '^[GC] ' "$rd/keys.txt" >> "$wd/all.txt"
    new=$(( $(sort -u "$wd/all.txt" | wc -l) - before ))
    while read -r p; do
        arr=no
        [ -f "$rd/game.log" ] && grep -q -E "^\[(warp|route)\] (arrived|scene changed:) ?$p( |$)|\[warp\] scene changed: $p -> " "$rd/game.log" && arr=yes
        [ $arr = yes ] || { miss=$((miss + 1)); echo "[tour] $name: point $p did not arrive" >&2; }
        printf '%s\t%s\t%s\t%s\t%s\n' "$p" "$name" "$rc" "$arr" "$new" >> "$wd/tour.tsv"
    done < "$c"
    echo "[tour] $name: rc=$rc new records $new (total $(sort -u "$wd/all.txt" | wc -l))" >&2
done
# the header: the record format, then what the run-ident line of the first run with one says (ids and versions only)
id=$(cat "$wd"/tour*/game.log 2>/dev/null | grep -m1 '^\[run-ident\] v1 ')
val() { printf '%s\n' "$id" | tr ' ' '\n' | sed -n "s/^$1=//p" | head -1 | tr 'A-Z' 'a-z' | tr -cd '0-9a-z.+-'; }
tmp="$out.tmp.$$"
{
    echo "# gfxhost-variants 1"
    t=$(val title); [ -n "$t" ] && echo "# title $t"
    e=$(val exe_bid); [ -n "$e" ] && echo "# exe $(printf '%s' "$e" | cut -c1-16)"
    l=$(val gfx-host); [ -n "$l" ] && echo "# lib $l"
    echo "# records $(sort -u "$wd/all.txt" | wc -l)"
    echo "# tour $np"
    LC_ALL=C sort -u "$wd/all.txt"
} > "$tmp" || exit 1
sh "$here/variant_list_check.sh" "$tmp" || { echo "variant_tour: the list fails the check: kept as $tmp" >&2; exit 1; }
[ "$(grep -c -E '^[GC] ' "$tmp")" -ge 1 ] || { echo "variant_tour: no records" >&2; rm -f "$tmp"; exit 1; }
mv "$tmp" "$out" && echo "[tour] wrote $out" >&2 || exit 1
[ $miss -eq 0 ] || { echo "variant_tour: FAIL: $miss of $np points did not arrive (see $wd/tour.tsv)" >&2; exit 1; }
