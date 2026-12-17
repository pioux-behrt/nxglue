#!/bin/sh
# tools/vendor-vs-main.sh <port-tree> [<nxglue tree>]: does any library file vendored into a port tree differ from
# the library's current main? ("never local copies in ports, all ports get the latest libraries")
#   MUST  copies that have no reason to differ (config.c/h, imgui, smaa, gen_settings.sh): a difference FAILS (rc 1);
#         the cure is to delete the copy (build from the library) or re-copy it from main in the same change.
#   PIN   the guest-lifter copy (third_party/guest-lifter, pinned by the lifted code's generation): a difference is
#         only reported (the port re-vendors with tools/vendor.sh when it regenerates).
#   HASH  the port's tools/vendored.sha256 records: a record whose library file in <nxglue tree> no longer has the
#         recorded sha256 is reported ("record stale": the port's pin of settings_desc.h etc. is behind main).
# <nxglue tree> defaults to $NXGLUE_DIR, else the directory above this tool. Output: one line per file, then a summary.
# SPDX-License-Identifier: MIT
set -u
P=${1:?usage: vendor-vs-main.sh <port-tree> [<nxglue tree>]}
M=$(cd "${2:-${NXGLUE_DIR:-$(dirname "$0")/..}}" && pwd)
N=$M/modules/gfx-host
rc=0; same=0; diff=0; warn=0; portonly=0
chk() { # <class> <port rel> <lib abs>
    [ -f "$P/$2" ] || return 0
    if [ ! -f "$3" ]; then portonly=$((portonly+1)); [ "${VVM_VERBOSE:-0}" = 1 ] && echo "PORT-ONLY $2"; return 0; fi   # (fonts, extra backends: not library files)
    if cmp -s "$P/$2" "$3"; then same=$((same+1)); return 0; fi
    echo "DIFF $1 $2 (main: ${3#$M/})"
    if [ "$1" = MUST ]; then diff=$((diff+1)); rc=1; else warn=$((warn+1)); fi
}
for f in config.c config.h; do chk MUST runtime/config/$f "$M/core/port/config/$f"; done
chk MUST tools/gen_settings.sh "$M/modules/input-host/tools/gen_settings.sh"
for d in third_party/imgui third_party/smaa; do
    [ -d "$P/$d" ] || continue
    ( cd "$P/$d" && find . -type f ! -name '*.o' ) | sed 's|^\./||' | while read -r f; do echo "$d/$f"; done > "${TMPDIR:-/tmp}/vvm.$$"
    while read -r r; do chk MUST "$r" "$N/$r"; done < "${TMPDIR:-/tmp}/vvm.$$"; rm -f "${TMPDIR:-/tmp}/vvm.$$"
done
for f in simd_c.py coldmark.py; do chk PIN tools/$f "$M/modules/guest-lifter/guestlifter/$f"; done
if [ -d "$P/third_party/guest-lifter/guestlifter" ]; then
    for f in "$P"/third_party/guest-lifter/guestlifter/*.py; do b=$(basename "$f"); chk PIN "third_party/guest-lifter/guestlifter/$b" "$M/modules/guest-lifter/guestlifter/$b"; done
fi
# the port's own records (tools/vendored.sha256): "<sha256>  <path>  <origin lib>:<path in lib>"; @gfx-host/ paths are pins of the library file
if [ -f "$P/tools/vendored.sha256" ]; then
    while read -r sum path origin; do
        case $sum in ''|'#'*) continue ;; esac
        lib=${origin#*:}; case $origin in gfx-host:*) base=$N ;; sys-host:*) base=$M/modules/sys-host ;; input-host:*) base=$M/modules/input-host ;; *) continue ;; esac
        [ -f "$base/$lib" ] || continue
        got=$(sha256sum "$base/$lib" | cut -d' ' -f1)
        [ "$got" = "$sum" ] || { echo "HASH $path record stale: main $lib is $got, port records $sum"; warn=$((warn+1)); }
    done < "$P/tools/vendored.sha256"
fi
echo "vendor-vs-main: $(basename "$(dirname "$P")")/$(basename "$P") main=$(git -C "$M" rev-parse --short=12 HEAD 2>/dev/null): must-copies same=$same, MUST differ=$diff, warnings=$warn, port-only=$portonly"
exit $rc
