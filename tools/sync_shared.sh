#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/sync_shared.sh [--check | --write]: the module copies of shared/ (shared/*/COPIES.tsv: sdk; shared/settings has no copies).
#   --check (default)  each synced copy is byte-identical to its source; each pending copy still has its recorded hash
#   --write            copy the source over every synced copy (then update the module's tools/vendored.sha256)
set -eu
cd "$(dirname "$0")/.."
mode=${1:---check}; bad=0; n=0; pend=0
for list in shared/*/COPIES.tsv; do
dir=${list%/COPIES.tsv}
while IFS='	' read -r src copy state; do
    case "$src" in ''|'#'*) continue;; esac
    n=$((n + 1)); s=$dir/$src
    [ -f "$s" ] || { echo "sync_shared: missing source $s"; bad=1; continue; }
    case "$state" in
    synced)
        if [ "$mode" = --write ]; then cmp -s "$s" "$copy" || { cp "$s" "$copy"; echo "sync_shared: wrote $copy (update that module's vendored.sha256)"; }
        elif ! cmp -s "$s" "$copy"; then echo "sync_shared: $copy differs from $s"; bad=1; fi;;
    pending\ *)
        want=${state#pending }; have=$(sha256sum "$copy" | cut -d' ' -f1)
        if cmp -s "$s" "$copy"; then echo "sync_shared: $copy now equals $s: set its COPIES.tsv state to synced"; bad=1
        elif [ "$have" != "$want" ]; then echo "sync_shared: pending copy $copy changed ($have) but is not the source"; bad=1
        else pend=$((pend + 1)); echo "sync_shared: PENDING $copy (behind $s; revendor series)"; fi;;
    *) echo "sync_shared: bad state '$state' for $copy"; bad=1;;
    esac
done < "$list"
done
[ $bad = 0 ] && echo "sync_shared: ok ($n copies, $pend pending)"
exit $bad
