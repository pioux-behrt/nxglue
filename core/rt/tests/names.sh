#!/bin/sh
# SPDX-License-Identifier: MIT
# core/rt/tests/names.sh: the library code (src, include, bridge, binders; not the tests) names no game, title id or
# port. Port-specific behaviour is profile configuration (CONTRACTS 3). Patterns: game series names and title ids
# here; port code names from the files in NXGLUE_PORT_WORDS (colon-separated, one regex per line, # comments; kept
# outside the repository). `make check` row rt-names.
set -u
cd "$(dirname "$0")/.."
files=$(find src include bridge binders -type f \( -name '*.c' -o -name '*.h' \) ! -path '*/tests/*' | sort)
pat='\b0100[0-9a-f]{12}\b|mario|zelda|kirby|luigi|pok[eé]mon|metroid|splatoon|xenoblade|smash ?bros|odyssey|donkey ?kong|yoshi|\btoad\b'
nw=0
for f in $(echo "${NXGLUE_PORT_WORDS:-}" | tr ':' ' '); do
    [ -r "$f" ] || { echo "rt-names: cannot read $f"; exit 2; }
    w=$(grep -v '^[[:space:]]*\(#\|$\)' "$f" | paste -sd'|' -)
    [ -n "$w" ] && pat="$pat|$w" && nw=$((nw + $(grep -cv '^[[:space:]]*\(#\|$\)' "$f")))
done
hits=$(grep -niE "$pat" $files)
if [ -n "$hits" ]; then printf '%s\n' "$hits" | head -20; echo "rt-names: FAIL"; exit 1; fi
echo "rt-names: ok ($(echo "$files" | wc -l) files; $nw port words$( [ $nw = 0 ] && echo ', NXGLUE_PORT_WORDS not set'))"
