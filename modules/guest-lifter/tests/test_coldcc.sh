#!/bin/sh
# tests/test_coldcc.sh: coldmode (proposal b3). tools/coldcc.sh compiles a marked file on the licm path and logs it; with
# the licm attempt starved (COLDCC_MB=1) it falls back to the file as written; mk GUESTLIFTER_GEN_CC picks coldcc.sh only
# for marked files under coldmode = licm; profile.py takes optnone / licm and refuses anything else. SPDX-License-Identifier: MIT
set -u
unset MAKEFLAGS MAKELEVEL MFLAGS   # run from `make test`, the child makes would print "Entering directory" lines into the captured output
here=$(cd "$(dirname "$0")/.." && pwd)
t=${TEST_COLDCC_DIR:-$(mktemp -d)}; [ -n "${TEST_COLDCC_DIR:-}" ] || trap 'rm -rf "$t"' EXIT
cc=${CC:-clang}; command -v "$cc" >/dev/null || { echo "test_coldcc: SKIP (no $cc)"; exit 0; }
fails=0
ok() { echo "test_coldcc: $1 ok"; }
bad() { echo "test_coldcc: $1 FAIL ($2)"; fails=$((fails + 1)); }
printf '__attribute__((optnone, noinline)) int big(int x) { int s = 0; for (int i = 0; i < x; i++) s += i * x; return s; }\nint big(int x);\n' > "$t/m.c"
printf 'int small(int x) { return x + 1; }\n' > "$t/p.c"
COLDCC_LOG=$t/l1 sh "$here/tools/coldcc.sh" "$t/m.c" "$t/m.o" "$cc" -O1 && [ -s "$t/m.o" ] && grep -q '^m.c licm ' "$t/l1" && ok "licm path" || bad "licm path" "$(cat "$t/l1" 2>/dev/null)"
COLDCC_MB=1 COLDCC_LOG=$t/l2 sh "$here/tools/coldcc.sh" "$t/m.c" "$t/m2.o" "$cc" -O1 && [ -s "$t/m2.o" ] && grep -q '^m.c optnone-fallback ' "$t/l2" && ok "optnone fallback" || bad "optnone fallback" "$(cat "$t/l2" 2>/dev/null)"
cp "$here/tests/profiles/ref-a64.profile" "$t/guestlifter.profile"
cat > "$t/Makefile" <<MK
GUESTLIFTER_ROOT := $here
include \$(GUESTLIFTER_ROOT)/mk/guestlifter.mk
show:
	@echo "mode=\$(GUESTLIFTER_COLDMODE)"; echo "srcs=\$(filter %coldcc.sh,\$(GUESTLIFTER_GAMELIB_SRCS))"
cc-%:
	@\$(call GUESTLIFTER_GEN_CC,$cc,-O1,$t/\$*.c,$t/\$*.mk.o,$t/l3)
MK
[ "$(make -s --no-print-directory -C "$t" show | head -1)" = mode=optnone ] && ok "default optnone" || bad "default optnone" "$(make -s --no-print-directory -C "$t" show 2>&1)"
make -s --no-print-directory -C "$t" cc-m >/dev/null 2>&1 && [ -s "$t/m.mk.o" ] && [ ! -e "$t/l3" ] && ok "optnone: plain compile, no log" || bad "optnone: plain compile" "log $(cat "$t/l3" 2>/dev/null)"
make -s --no-print-directory -C "$t" COLDMODE=licm cc-m cc-p >/dev/null 2>&1 && grep -q '^m.c licm ' "$t/l3" && ! grep -q '^p.c' "$t/l3" && [ -s "$t/p.mk.o" ] && ok "licm: marked file only" || bad "licm: marked file only" "$(cat "$t/l3" 2>/dev/null)"
make -s --no-print-directory -C "$t" COLDMODE=licm show | grep -q 'srcs=.*tools/coldcc.sh' && ok "licm: coldcc.sh in GAMELIB_SRCS" || bad "licm srcs" "$(make -s --no-print-directory -C "$t" COLDMODE=licm show 2>&1)"
make -s --no-print-directory -C "$t" COLDMODE=fast show >/dev/null 2>&1 && bad "COLDMODE=fast refused" "accepted" || ok "COLDMODE=fast refused"
echo "coldmode = licm" >> "$t/guestlifter.profile"
[ "$(make -s --no-print-directory -C "$t" show | head -1)" = mode=licm ] && ok "profile coldmode licm" || bad "profile coldmode" "$(make -s --no-print-directory -C "$t" show 2>&1)"
echo "coldmode = fast" > "$t/p2.profile"; echo "prefix = X" >> "$t/p2.profile"; echo "modules = main@0x7000000000" >> "$t/p2.profile"
G="$t/build/guestlifter/glgen"; if [ ! -x "$G" ]; then bad "profile refuses fast" "no $G (the mk builds it)"; elif "$G" profile "$t/p2.profile" check >/dev/null 2>&1; then bad "profile refuses fast" "accepted"; else ok "profile refuses fast"; fi
[ $fails = 0 ] && echo "test_coldcc: all ok" || { echo "test_coldcc: $fails failure(s)"; exit 1; }
