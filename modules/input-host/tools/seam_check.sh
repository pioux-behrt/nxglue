#!/bin/sh
# tools/seam_check.sh [dir]: the core's seam (CONTRACTS r0 section 2, design 3.2). For every .c and .h in dir
# (default src/core) and for include/inputhost.h:
#   1. it compiles (.c: -fsyntax-only, C11, -Wall -Werror) with ONLY that dir and include/ on the include path, so no
#      SDL header, no back-end header and no other library's header can reach it;
#   2. no #include climbs out with a relative path ("../") or names a file outside the dir (or inputhost.h);
#   3. no identifier starts with SDL, and none of the words of tools/deny-words.txt appears (whole words,
#      case-sensitive; comments count too).
# `tools/seam_check.sh --selftest` runs it on tests/seam/bad_* (files built to break each rule) and expects each to
# be refused for its reason (the EXPECT file). Shape and wording follow sys-host's tools/seam_check.sh.
# SPDX-License-Identifier: MIT
set -u
CC=${CC:-cc}
DENY=${DENY:-tools/deny-words.txt}

check_files() {   # $1 dir (the include root), then the files
    dir=$1; shift; fail=0
    pat=$(grep -v '^#' "$DENY" | grep -v '^$' | sed 's/[][\.*^$/+?(){}|]/\\&/g' | paste -sd'|' -)
    for f in "$@"; do
        [ -e "$f" ] || continue
        if grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"[^"]*\.\./' "$f"; then
            echo "seam-check: $f: #include climbs out of $dir"; fail=1
        fi
        for inc in $(sed -nE 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*"([^"]+)".*/\1/p' "$f"); do
            [ -e "$dir/$inc" ] || case $inc in inputhost*.h|nxglue_abi.h) [ -e "include/$inc" ] ;; settings_desc.h) [ -e "${SETDESC_INC:-../../shared/settings}/$inc" ] ;; *) false ;; esac || { echo "seam-check: $f: #include \"$inc\" is not a file of $dir"; fail=1; }
        done
        hits=$(grep -nE '(^|[^A-Za-z0-9_])SDL' "$f")
        if [ -n "$hits" ]; then
            echo "seam-check: $f: names SDL (only the back end may):"; printf '%s\n' "$hits" | head -5; fail=1
        fi
        hits=$(grep -nE "(^|[^A-Za-z0-9_])($pat)(\$|[^A-Za-z0-9_])" "$f")
        if [ -n "$hits" ]; then
            echo "seam-check: $f: deny-listed word(s):"; printf '%s\n' "$hits" | head -5; fail=1
        fi
        case $f in
        *.c) $CC -std=c11 -Wall -Wextra -Werror -Wno-missing-field-initializers -pthread -fsyntax-only -Iinclude -I"$dir" "$f" 2>/tmp/seam.$$ || {
                 echo "seam-check: $f does not compile with only $dir and include/ on the include path:"; head -5 /tmp/seam.$$; fail=1; }
             rm -f /tmp/seam.$$ ;;
        esac
    done
    return $fail
}

if [ "${1:-}" = "--selftest" ]; then
    rc=0
    for bad in tests/seam/bad_*; do
        [ -d "$bad" ] || continue
        out=$(check_files "$bad" "$bad"/*.c "$bad"/*.h 2>&1) && { echo "seam-check selftest: $bad was accepted (it must be refused)"; rc=1; continue; }
        want=$(cat "$bad/EXPECT")
        printf '%s' "$out" | grep -q "$want" || { echo "seam-check selftest: $bad refused, but not for \"$want\":"; printf '%s\n' "$out" | head -5; rc=1; }
    done
    [ $rc = 0 ] && echo "seam-check selftest: every tests/seam/bad_* case refused for its reason"
    exit $rc
fi
d=${1:-src/core}
if check_files "$d" "$d"/*.c "$d"/*.h include/inputhost*.h; then
    echo "seam-check: $d + include/inputhost*.h ok (own include path only, no SDL, no deny-listed word: $(grep -v '^#' "$DENY" | grep -vc '^$') words)"
else exit 1; fi
