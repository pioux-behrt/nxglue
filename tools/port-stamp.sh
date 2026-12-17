#!/bin/sh
# tools/port-stamp.sh <binary|log|dir>...: which library commit was a port binary built from (and how far behind main)?
# The stamp is the gfx-host build id (tools/build_id.sh: X.Y.Z-dev.N+g<HASH>[.dirty]) that every port binary carries
# (src/api/version.c; logged at device creation as "gfx-host <id>: ..."). The hash is the monorepo HEAD of the tree the
# port built against. Prints "<file>\t<id>\t<hash>\t<behind main by N | AHEAD/UNRELATED | unknown>\t<dirty|clean>".
# Env: NXGLUE_REPO (default: the repo above this tool) names the monorepo whose "main" is the reference.
# SPDX-License-Identifier: MIT
R=${NXGLUE_REPO:-$(cd "$(dirname "$0")/.." && pwd)}
for f in "$@"; do
    id=$(grep -aoE '[0-9]+\.[0-9]+\.[0-9]+(-dev(\.[0-9]+)?)?\+g[0-9a-f]{7,12}(\.dirty)?' "$f" 2>/dev/null | head -1)
    if [ -z "$id" ]; then printf '%s\t-\t-\tno stamp\t-\n' "$f"; continue; fi
    h=${id#*+g}; h=${h%.dirty}; d=clean; case $id in *.dirty) d=dirty ;; esac
    if git -C "$R" cat-file -e "$h^{commit}" 2>/dev/null; then
        if git -C "$R" merge-base --is-ancestor "$h" main 2>/dev/null; then n="behind main by $(git -C "$R" rev-list --count "$h..main")"; else n="not on main (branch build)"; fi
    else n="unknown commit"; fi
    printf '%s\t%s\t%s\t%s\t%s\n' "$f" "$id" "$h" "$n" "$d"
done
