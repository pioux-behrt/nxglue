#!/bin/sh
# tools/vendor_check.sh: files vendored from a sibling library stay byte-identical to their recorded hash
# (tools/vendored.sha256: "<sha256>  <path here>  <origin>"). With the origin checkout present (the monorepo modules/sys-host, default
# <this module>/../sys-host) it also reports drift from the live copy, as a warning: the rule is one copy kept identical
# by hash, updated in every repo in the same change. The settings generator (tools/gen_settings.sh) is on the list.
# SPDX-License-Identifier: MIT
set -u
rc=0
SYSHOST=${SYSHOST:-$(cd "$(dirname "$0")/../.." && pwd)/sys-host}
while read -r sum path origin; do
    case $sum in ''|'#'*) continue ;; esac
    got=$(sha256sum "$path" | cut -d' ' -f1)
    [ "$got" = "$sum" ] || { echo "vendor-check: $path changed (sha256 $got, recorded $sum): change it in every repo, then the hash"; rc=1; }
    live=$(echo "$origin" | sed -e "s|^sys-host:|$SYSHOST/|")
    if [ -f "$live" ] && ! cmp -s "$live" "$path"; then echo "vendor-check: warning: $path differs from $live (origin moved on?)"; fi
done < tools/vendored.sha256
[ $rc = 0 ] && echo "vendor-check: $(grep -vc '^#' tools/vendored.sha256) vendored file(s) match their recorded hash"
exit $rc
