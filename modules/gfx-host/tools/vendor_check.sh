#!/bin/sh
# tools/vendor_check.sh (make vendor-check): files shared byte for byte between our libraries stay identical to
# their recorded hash (tools/vendored.sha256: "<sha256>  <path here>  <origin>"), as input-host checks sys-host's
# tests/th.h. The rule: one copy kept identical by hash,
# changed in every repo in the same change, never included across libraries.
#   origin "canonical"        this repo holds the canonical copy (gfx-host: include/host_notice.h). The
#                             hash pins it, so an edit is never silent: change
#                             the copies in every repo, then the hashes (--record).
#   origin "<repo>:<path>"    a copy of <path> in sibling repo <repo>. With that checkout present (directory
#                             modules/<repo> next to this module, or $NXGLUE_MODULES/<repo>) a drift from the live
#                             file is reported as a warning.
# For a canonical file it also reads each sibling module's tools/vendored.sha256 (input-host, sys-host, net-host;
# absent ones skipped) and warns when a sibling's copy of it differs.
# Usage: tools/vendor_check.sh              check (exit 1 on a hash mismatch or a missing file)
#        tools/vendor_check.sh --record     rewrite the recorded hashes from the files here (an intended change)
#        tools/vendor_check.sh --same F...  the given files are byte-identical (a port's build: every library's copy)
# SPDX-License-Identifier: MIT
set -u
LIST=${VENDOR_LIST:-tools/vendored.sha256}
SELF=${VENDOR_SELF:-gfx-host}
repo_dir() {  # repo name -> its checkout directory
    echo "${NXGLUE_MODULES:-$(cd "$(dirname "$0")/../.." && pwd)}/$1"
}
case ${1:-} in
--same)
    shift
    [ $# -ge 2 ] || { echo "vendor-check: --same needs two or more files"; exit 1; }
    first=$1; rc=0
    for f in "$@"; do
        [ -f "$f" ] || { echo "vendor-check: $f missing"; rc=1; continue; }
        cmp -s "$first" "$f" || { echo "vendor-check: $f differs from $first ($(sha256sum "$f" | cut -c1-12) vs $(sha256sum "$first" | cut -c1-12))"; rc=1; }
    done
    [ $rc = 0 ] && echo "vendor-check: $# copies identical ($(sha256sum "$first" | cut -c1-16))"
    exit $rc ;;
--record)
    tmp=$LIST.tmp.$$
    while IFS= read -r line; do
        case $line in ''|'#'*) echo "$line"; continue ;; esac
        set -- $line
        printf '%s  %s  %s\n' "$(sha256sum "$2" | cut -d' ' -f1)" "$2" "$3"
    done < "$LIST" > "$tmp" && mv "$tmp" "$LIST" && echo "vendor-check: hashes recorded in $LIST"
    exit 0 ;;
esac
rc=0; n=0
while read -r sum path origin; do
    case $sum in ''|'#'*) continue ;; esac
    n=$((n + 1))
    if [ ! -f "$path" ]; then echo "vendor-check: $path missing"; rc=1; continue; fi
    got=$(sha256sum "$path" | cut -d' ' -f1)
    [ "$got" = "$sum" ] || { echo "vendor-check: $path changed (sha256 $got, recorded $sum): change it in every repo, then the hash (--record)"; rc=1; }
    case $origin in
    canonical)
        for sib in input-host sys-host net-host; do
            d=$(repo_dir "$sib"); [ -f "$d/tools/vendored.sha256" ] || continue
            grep -v '^#' "$d/tools/vendored.sha256" | while read -r s2 p2 o2; do
                [ "$o2" = "$SELF:$path" ] || continue
                cmp -s "$d/$p2" "$path" || echo "vendor-check: warning: $sib's $p2 differs from canonical $path"
            done
        done ;;
    *:*)
        live="$(repo_dir "${origin%%:*}")/${origin#*:}"
        if [ -f "$live" ] && ! cmp -s "$live" "$path"; then echo "vendor-check: warning: $path differs from $live (origin moved on?)"; fi ;;
    *) echo "vendor-check: $path: origin '$origin' is neither canonical nor <repo>:<path>"; rc=1 ;;
    esac
done < "$LIST"
[ $rc = 0 ] && echo "vendor-check: $n vendored file(s) match their recorded hash"
exit $rc
