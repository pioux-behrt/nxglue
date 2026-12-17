#!/bin/sh
# tools/seam_check.sh [dir]: the front end / back end seam (CONTRACTS section 5). For every .c and .h in dir
# (default src/back):
#   1. it compiles (.c: -fsyntax-only, C11, -Wall -Werror) with ONLY that dir on the include path: no include/, no
#      src/front/, so no Horizon-facing header can reach it;
#   2. no #include climbs out with a relative path ("../") or names a file outside the dir;
#   3. none of the words of tools/deny-words.txt appears (whole words, case-sensitive; comments count too).
# `tools/seam_check.sh --selftest` runs it on tests/seam/ (files built to break each rule) and expects each to be refused.
# SPDX-License-Identifier: MIT
set -u
CC=${CC:-cc}
DENY=${DENY:-tools/deny-words.txt}
# shared/plat (the OS primitives, header-only) travels with every module: a seam file may include its nxplat_*.h too
NXPLAT=${NXPLAT_INC:-../../shared/plat}

check_dir() {   # $1 dir, $2 "quiet" to print only the verdict lines
    dir=$1; fail=0
    pat=$(grep -v '^#' "$DENY" | grep -v '^$' | sed 's/[][\.*^$/+?(){}|]/\\&/g' | paste -sd'|' -)
    for f in "$dir"/*.c "$dir"/*.h; do
        [ -e "$f" ] || continue
        if grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"[^"]*\.\./' "$f"; then
            echo "seam-check: $f: #include climbs out of $dir"; fail=1
        fi
        for inc in $(sed -nE 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*"([^"]+)".*/\1/p' "$f"); do
            [ -e "$dir/$inc" ] || { case $inc in nxplat*.h) [ -e "$NXPLAT/$inc" ] && continue ;; esac
                                    echo "seam-check: $f: #include \"$inc\" is not a file of $dir"; fail=1; }
        done
        hits=$(grep -nE "(^|[^A-Za-z0-9_])($pat)(\$|[^A-Za-z0-9_])" "$f")
        if [ -n "$hits" ]; then
            echo "seam-check: $f: deny-listed word(s):"; printf '%s\n' "$hits" | head -5; fail=1
        fi
        case $f in
        *.c) $CC -std=c11 -Wall -Wextra -Werror -fsyntax-only -I"$dir" -I"$NXPLAT" "$f" 2>/tmp/seam.$$ || {
                 echo "seam-check: $f does not compile with only $dir (+ shared/plat) on the include path:"; head -5 /tmp/seam.$$; fail=1; }
             rm -f /tmp/seam.$$ ;;
        esac
    done
    return $fail
}

if [ "${1:-}" = "--selftest" ]; then
    rc=0
    for bad in tests/seam/bad_*; do
        [ -d "$bad" ] || continue
        out=$(check_dir "$bad" 2>&1) && { echo "seam-check selftest: $bad was accepted (it must be refused)"; rc=1; continue; }
        want=$(cat "$bad/EXPECT")
        printf '%s' "$out" | grep -q "$want" || { echo "seam-check selftest: $bad refused, but not for \"$want\":"; printf '%s\n' "$out" | head -5; rc=1; }
    done
    [ $rc = 0 ] && echo "seam-check selftest: every tests/seam/bad_* case refused for its reason"
    exit $rc
fi
d=${1:-src/back}
if check_dir "$d"; then echo "seam-check: $d ok (own include path only, no deny-listed word: $(grep -vc '^#' "$DENY") words)"; else exit 1; fi
