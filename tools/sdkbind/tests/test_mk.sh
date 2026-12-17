#!/bin/sh
# tools/sdkbind/tests/test_mk.sh <build dir>: modules/guest-lifter/mk/sdkbind.mk (CONTRACTS r19) with the real sdkbind tool
# and sys-host's real rows: a fixture dump (tests/mkfix.py), a stub makefile that sets what mk/guestlifter.mk sets, the
# include, and `make guestlifter-gen` / the thunks object. SPDX-License-Identifier: MIT
set -u
B=$(cd "$1" && pwd); here=$(cd "$(dirname "$0")" && pwd); fails=0
MK=$here/../../../modules/guest-lifter/mk/sdkbind.mk
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
CC=${SDKBIND_TEST_CC:-clang}
unset MAKEFLAGS MAKELEVEL MFLAGS
check() { if sh -c "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
mkdir -p "$T/p/exefs"
python3 "$here/mkfix.py" "$T/p/exefs/sdk" _ZN2nn4util11ReferSymbolEPKv _ZN2nn4util5OtherEv
mkp() { printf 'prefix = X\nmodules = sdk@0x7004000000\nexefs = exefs\n%s\n' "$1" > "$T/p/$2.profile"; }
# the stub: the variables guestlifter.mk / nxglue-sdk.mk give (GL_GET is the profile reader; here a sed)
cat > "$T/p/Makefile" <<MKEOF
B := $T/p/build
GUESTLIFTER_PROFILE ?= g.profile
GL_GET = \$(shell sed -n 's/^\$(1) *= *//p' \$(GUESTLIFTER_PROFILE))
GL_EXEFS := \$(call GL_GET,exefs)
NXGLUE_SDKBIND ?= $B/sdkbind
NXGLUE_CC := $CC
GUESTLIFTER_CFLAGS := -I$here/../../../modules/guest-lifter/include/guestlifter
NXGLUE_RT_INC := -I$here/../../../core/rt/include
NXGLUE_GEN_CSTD := -std=c11
NXGLUE_GUARD_CFLAGS := -MMD -MP
all:
guestlifter-gen:
	@echo gen-ran
include $MK
show:
	@echo "obj=\$(GUESTLIFTER_SDKBIND_OBJ)"
MKEOF
# 1. sdk_bind unset / off: no rule, no object, the build unchanged
mkp "" g; mkp "sdk_bind = off" off
check "unset: empty object, gen is the stub's only" "[ \"\$(make -s -C $T/p show)\" = obj= ] && [ \"\$(make -s -C $T/p guestlifter-gen)\" = gen-ran ] && [ ! -e $T/p/build ]"
check "off: same" "[ \"\$(make -s -C $T/p GUESTLIFTER_PROFILE=off.profile show)\" = obj= ] && [ ! -e $T/p/build ]"
# 2. util bound through the include
mkp "sdk_bind = util" g
make -s -C "$T/p" guestlifter-gen > "$T/gen.log" 2>&1; rc=$?; [ $rc = 0 ] || tail -5 "$T/gen.log"
check "gen: exit 0, sdkbind ran before the generator step" "[ $rc = 0 ] && [ -f $T/p/build/sdkbind.local/thunks.c ] && tail -1 $T/gen.log | grep -qx gen-ran"
check "gen echoes the bound family" "grep -q 'family util .*bound: 1 of' $T/gen.log"
check "hle-sdk.txt lists the bound name" "grep -qx _ZN2nn4util11ReferSymbolEPKv $T/p/build/sdkbind.local/hle-sdk.txt"
make -s -C "$T/p" "$T/p/build/obj/sdkbind/thunks.o" > "$T/obj.log" 2>&1
[ -f "$T/p/build/obj/sdkbind/thunks.o" ] || tail -5 "$T/obj.log"
check "thunks object compiled, exports the plan" "nm -g $T/p/build/obj/sdkbind/thunks.o | grep -q ' D nxglue_sdk_plan'"
check "dependency file written (guard layer 2 reads it)" "[ -f $T/p/build/obj/sdkbind/thunks.d ]"
# 3. up to date: a second gen does not rerun sdkbind; a profile change does
make -s -C "$T/p" guestlifter-gen > "$T/gen2.log" 2>&1
check "second gen: sdkbind not rerun" "! grep -q bound $T/gen2.log"
sleep 1; mkp "sdk_bind = util
sdk_bind_deny = util" g
make -s -C "$T/p" guestlifter-gen > "$T/gen3.log" 2>&1
check "profile change reruns it; sdk_bind_deny honoured" "grep -q 'family util .*refused: denied' $T/gen3.log"
# 4. dual build: --keep
sleep 1; mkp "sdk_bind = util" g
make -s -C "$T/p" GUESTLIFTER_SDKBIND_KEEP=1 guestlifter-gen > /dev/null 2>&1
check "GUESTLIFTER_SDKBIND_KEEP=1 passes --keep (twin slots)" "grep -q '{0, 0, 0, 1}' $T/p/build/sdkbind.local/thunks.c"
# 5. missing tool: a clear error, not a silent skip
check "missing tool refused with its name" "make -s -C $T/p NXGLUE_SDKBIND=$T/none show 2>&1 | grep -q 'sdkbind.mk: sdk_bind = util but .*none'"
echo "sdkbind mk: $fails failure(s)"; [ $fails = 0 ]
