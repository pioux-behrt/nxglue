#!/bin/sh
# tools/sdk/lifter_rt_check.sh [port tree ...]: the G0 rule "lifter-rt-impl" (owner O1 11-21; guest-lifter CONTRACTS r13).
# The lifter runtime is header-only (include/guestlifter/guestlifter_rt.h) and every port that uses the header has EXACTLY
# ONE source file that defines GUESTLIFTER_RT_IMPLEMENTATION (its globals exist once). r13 transition (11-22): the only
# runtime .c in modules/guest-lifter/src is src/guestlifter_rt.c, the library's implementing file, and mk/guestlifter.mk names
# it as GUESTLIFTER_RT_SRCS for ports not switched yet (their pre-r13 rule compiles it); a switched port (own implementing
# file) must not also list GUESTLIFTER_RT_SRCS (two definitions at link). Ports: the arguments, else column 2 of
# $NXGLUE_DUP_PORTS (default ~/.config/nxglue/dup-ports.tsv; private, names ports). SPDX-License-Identifier: MIT
cd "$(dirname "$0")/../.." || exit 2
fail=0; n=0; sw=0; tr=0; sk=0
S=modules/guest-lifter/src/guestlifter_rt.c
m=$(grep -n 'GUESTLIFTER_RT_SRCS *:\?=' modules/guest-lifter/mk/guestlifter.mk | grep -v 'GUESTLIFTER_RT_SRCS := $(wildcard $(GUESTLIFTER_ROOT)/src/guestlifter_rt.c)$')
[ -z "$m" ] || { echo "lifter-rt-impl: mk/guestlifter.mk sets GUESTLIFTER_RT_SRCS to more than the transition file: $m"; fail=1; }
c=$(find modules/guest-lifter/src -name '*.c' 2>/dev/null | grep -v "^$S\$" | head -3)
[ -z "$c" ] || { echo "lifter-rt-impl: runtime sources are back in modules/guest-lifter/src: $c"; fail=1; }
if [ -f $S ]; then
    code=$(grep -v '^\s*//' $S | grep -v '^\s*$')
    want=$(printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "../include/guestlifter/guestlifter_rt.h"')
    [ "$code" = "$want" ] || { echo "lifter-rt-impl: $S must be only the define + the umbrella include"; fail=1; }
fi
[ -f modules/guest-lifter/include/guestlifter/guestlifter_rt.h ] || { echo "lifter-rt-impl: guestlifter_rt.h missing"; fail=1; }
# the port skeleton's implementing file (core/port/skeleton, the bundle's src/port/; mk/nxglue-port.mk compiles it for a port without its own)
K=core/port/skeleton/guestlifter_rt.c
if [ -f $K ]; then
    code=$(grep -v '^\s*//' $K | grep -v '^\s*$')
    [ "$code" = "$(printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "guestlifter_rt.h"')" ] || { echo "lifter-rt-impl: $K must be only the define + the umbrella include"; fail=1; }
fi
if [ $# = 0 ]; then
    L=${NXGLUE_DUP_PORTS:-$HOME/.config/nxglue/dup-ports.tsv}
    [ -f "$L" ] && set -- $(grep -v '^#' "$L" | cut -f2 | sed "s|\$HOME|$HOME|g; s|^~|$HOME|")
fi
X="--exclude-dir=third_party --exclude-dir=build --exclude-dir=generated* --exclude-dir=.git"
for t in "$@"; do
    [ -d "$t" ] || continue; n=$((n + 1))
    lists=$(grep -l '\$(GUESTLIFTER_RT_SRCS)' "$t"/Makefile "$t"/*.mk "$t"/mk/*.mk 2>/dev/null | head -1)
    users=$(grep -rlE '#\s*include\s*[<"](guestlifter/)?guestlifter_rt\.h[>"]' $X --include='*.c' --include='*.cc' --include='*.cpp' --include='*.h' "$t" 2>/dev/null | wc -l)
    skel=$(grep -l 'mk/nxglue-port\.mk' "$t"/Makefile 2>/dev/null)
    if [ "$users" = 0 ] && [ -n "$skel" ]; then sk=$((sk + 1))   # (the skeleton's unit is its one implementing file)
        [ -z "$lists" ] || { echo "lifter-rt-impl: $t is on mk/nxglue-port.mk and still lists \$(GUESTLIFTER_RT_SRCS) (the runtime twice at link): drop it"; fail=1; }; continue; fi
    if [ "$users" = 0 ]; then [ -z "$lists" ] || tr=$((tr + 1)); continue; fi
    sw=$((sw + 1))
    impl=$(grep -rlE '^\s*#\s*define\s+GUESTLIFTER_RT_IMPLEMENTATION\b' $X --include='*.c' --include='*.cc' --include='*.cpp' "$t" 2>/dev/null)
    k=$(printf '%s' "$impl" | grep -c .)
    [ "$k" = 1 ] || { echo "lifter-rt-impl: $t has $k files defining GUESTLIFTER_RT_IMPLEMENTATION (need exactly 1): $impl"; fail=1; }
    [ -z "$lists" ] || { echo "lifter-rt-impl: $t has its own implementing file and $lists still lists \$(GUESTLIFTER_RT_SRCS) (the runtime twice at link): drop it"; fail=1; }
done
[ $fail = 0 ] && echo "lifter-rt-impl: ok (header-only runtime; $n port tree(s), $sw switched with one implementing file each, $tr on the transition file $S, $sk on the port skeleton's unit)"
exit $fail
