#!/bin/sh
# tools/seam_check.sh: the layer seams of audio-host (CONTRACTS section 2). SPDX-License-Identifier: MIT
#   seam_check.sh <layer> <dir> "<include flags>" <deny list>
#     For every .c and .h under dir: (1) a .c compiles (-fsyntax-only, C11, -Werror) with only the layer's include flags;
#     (2) core and back: no #include climbs out with "../"; (3) none of the deny list's words appears (whole words,
#     case-sensitive, comments count too; a line "re:<ERE>" is a pattern instead of a word).
#   seam_check.sh --one-way <paths...>
#     Calls go one way: the service library that dispatches to audio-host is never named, included or called from here.
#     No file under the paths may contain its name in any spelling (the pattern is built below; tests/seam/ is the
#     rule's own selftest and is skipped, and so is the vendored tests/th.h).
#   seam_check.sh --selftest   every tests/seam/<case> (EXPECT = the reason it must be refused) is refused.
set -u
CC=${CC:-cc}
SVC=sys; LIB="${SVC}host"   # lib-rename S1 (owner 11-30): the renamed service library
ONEWAY="${LIB}|S${LIB#s}|$(echo "$LIB" | tr a-z A-Z)|${SVC}-host|${SVC}_host"
# the pre-rename spellings stay denied (nothing may name them again) (built, never written whole: this file is scanned too)
OSVC=hos; OLIB="${OSVC}host"; ONEWAY="$ONEWAY|${OLIB}|H${OLIB#h}|$(echo "$OLIB" | tr a-z A-Z)|${OSVC}-host"

# A private overlay list may add words (names that are not the library's to publish): $NXGLUE_DENY_OVERLAY/audio-host/<list
# name> (default ~/.config/nxglue/deny-overlay), read when present; none = the public list only.
OVERLAY=${NXGLUE_DENY_OVERLAY:-$HOME/.config/nxglue/deny-overlay}/audio-host
deny_pat() {   # words -> one ERE alternation; re: lines as they are
    set -- "$1" "$OVERLAY/$(basename "$1")"; [ -f "$2" ] || set -- "$1"
    words=$(cat "$@" | grep -v '^#' | grep -v '^$' | grep -v '^re:' | sed 's/[][\.*^$/+?(){}|]/\\&/g' | paste -sd'|' -)
    res=$(cat "$@" | grep '^re:' | sed 's/^re://' | paste -sd'|' -)
    if [ -n "$res" ]; then echo "$words|$res"; else echo "$words"; fi
}

check_layer() {   # $1 layer $2 dir $3 incflags $4 deny
    layer=$1 dir=$2 inc=$3 deny=$4 fail=0
    pat=$(deny_pat "$deny")
    for f in $(find "$dir" -name '*.c' -o -name '*.h' | sort); do
        case $layer in core|back)
            if grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"[^"]*\.\./' "$f"; then
                echo "seam-check: $f: #include climbs out of $dir"; fail=1
            fi ;;
        esac
        hits=$(grep -nE "(^|[^A-Za-z0-9_])($pat)(\$|[^A-Za-z0-9_])" "$f")
        if [ -n "$hits" ]; then echo "seam-check: $f: deny-listed word(s):"; printf '%s\n' "$hits" | head -5; fail=1; fi
        case $f in *.c)
            # shellcheck disable=SC2086
            $CC -std=c11 -Wall -Wextra -Werror -fsyntax-only -D_POSIX_C_SOURCE=200809L $inc "$f" 2>/tmp/seam.$$ || {
                echo "seam-check: $f does not compile with only $inc on the include path:"; head -5 /tmp/seam.$$; fail=1; }
            rm -f /tmp/seam.$$ ;;
        esac
    done
    return $fail
}

one_way() {
    # (tests/th.h is the framework's test harness and tools/gen_settings.sh its settings generator, both vendored
    # byte-identical: tools/vendored.sha256, make vendor-check)
    hits=$(grep -rnE "$ONEWAY" "$@" 2>/dev/null | grep -v '^tests/seam/' | grep -v '^tests/th\.h:' | grep -v '^tools/gen_settings\.sh:')
    [ -z "$hits" ] && return 0
    echo "seam-check: one-way rule: these lines name the library that embeds audio-host:"; printf '%s\n' "$hits" | head -10
    return 1
}

case ${1:-} in
--selftest)
    rc=0
    for bad in tests/seam/*/; do
        bad=${bad%/}; want=$(cat "$bad/EXPECT")
        case ${bad##*/} in
        one_way) out=$(cd "$bad" && one_way . 2>&1) ;;
        bad_core_*) out=$(check_layer core "$bad" "-I$bad -Iinclude" tools/deny-words-core.txt 2>&1) ;;
        bad_back_*) out=$(check_layer back "$bad" "-I$bad -Iinclude" tools/deny-words-back.txt 2>&1) ;;
        bad_front_*) out=$(check_layer front "$bad" "-I$bad -Iinclude" tools/deny-words-front.txt 2>&1) ;;
        *) echo "seam-check selftest: $bad: unknown case"; rc=1; continue ;;
        esac
        [ $? = 0 ] && { echo "seam-check selftest: $bad was accepted (it must be refused)"; rc=1; continue; }
        printf '%s' "$out" | grep -q "$want" || { echo "seam-check selftest: $bad refused, but not for \"$want\":"; printf '%s\n' "$out" | head -5; rc=1; }
    done
    [ $rc = 0 ] && echo "seam-check selftest: every tests/seam case refused for its reason"
    exit $rc ;;
--one-way)
    shift
    if one_way "$@"; then echo "seam-check: one-way ok ($*: the embedding library is not named)"; else exit 1; fi ;;
*)
    if check_layer "$1" "$2" "$3" "$4"; then echo "seam-check: $1 ($2) ok (own include path only, no deny-listed word of $4)"; else exit 1; fi ;;
esac
