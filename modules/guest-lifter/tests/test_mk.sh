#!/bin/sh
# tests/test_mk.sh: mk/guestlifter.mk variables on a scratch port with tests/profiles/ref-a64.profile (CONTRACTS.md
# section 4). Each case runs make with some command-line variables and compares the values the mk gives with the
# expected ones. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
host=$(uname -m | sed 's/arm64/aarch64/')
[ "$(uname -s)" = Linux ] && [ "$host" = x86_64 ] || { echo "test_mk: SKIP (expectations are for Linux x86_64)"; exit 0; }
cp "$here/tests/profiles/ref-a64.profile" "$t/guestlifter.profile"
cat > "$t/Makefile" <<MK
GUESTLIFTER_ROOT := $here
include \$(GUESTLIFTER_ROOT)/mk/guestlifter.mk
show:
	@echo "arch_origin=\$(origin ARCH)"; echo "arch=\$(GUESTLIFTER_ARCH)"; echo "gen=\$(GUESTLIFTER_GEN)"
	@echo "simd=\$(GUESTLIFTER_SIMD)"; echo "vlocal=\$(GUESTLIFTER_VLOCAL)"
	@echo "preempt=\$(GUESTLIFTER_PREEMPT)"; echo "pin=\$(GUESTLIFTER_PIN_GENARGS)"; echo "args=\$(strip \$(GL_GENARGS))"
	@echo "gencmd=\$(strip \$(GL_GEN_CMD))"; echo "patcharg=\$(GL_PATCH_ARG)"; echo "gendep=\$(GL_GEN_DEP)"; echo "refuse=\$(GL_GEN_REFUSE)"
	@echo "tool=\$(GUESTLIFTER_TOOL)"; echo "modules=\$(GUESTLIFTER_MODULES)"; echo "genarch=\$(GUESTLIFTER_GENARCH)"
MK
fails=0
case_() {  # case_ <name> <expected lines, ';'-separated> -- <make args>: every expected line is in the output
    name=$1; want=$2; shift 3
    got=$(make -s -C "$t" "$@" show 2>&1)
    bad=$(echo "$want" | tr ';' '\n' | while read -r w; do echo "$got" | grep -qFx -- "$w" || printf ' [%s]' "$w"; done)
    if [ -z "$bad" ]; then echo "test_mk: $name ok"; else echo "test_mk: $name FAIL (missing$bad; got: $(echo $got))"; fails=$((fails + 1)); fi
}
# the profile reader is glgen (no Python in a build): the first make builds build/guestlifter/glgen
case_ "profile reader built at parse time" "tool=build/guestlifter/glgen;modules=sdk main subsdk0" --
# a stale local glgen (another rev than the source: a key added without a rebuild) is rebuilt at parse time
printf '#!/bin/sh\necho 1\n' > "$t/build/guestlifter/glgen"; chmod +x "$t/build/guestlifter/glgen"
srcrev=$(sed -n 's/^constexpr int PROFILE_REV = \([0-9][0-9]*\);.*/\1/p' "$here"/glgen/profile.cpp "$here"/../../modules/guest-lifter/glgen/profile.cpp 2>/dev/null | head -1)
case_ "stale local glgen is rebuilt" "tool=build/guestlifter/glgen;modules=sdk main subsdk0" --
now=$("$t/build/guestlifter/glgen" profile --rev 2>/dev/null)
if [ -n "$srcrev" ] && [ "$now" = "$srcrev" ]; then echo "test_mk: stale local glgen rebuilt to r$now ok"
else echo "test_mk: stale local glgen FAIL (source r$srcrev, binary answers '$now')"; fails=$((fails + 1)); fi
case_ "profile reader: an SDK glgen that is absent falls back" "tool=build/guestlifter/glgen;gencmd=/sdk/tools/glgen/glgen a64" -- NXGLUE_SDK_HOST=/sdk
case_ "ARCH unset stays unset" "arch_origin=undefined;arch=x86_64;gen=generated-lazy-vl;simd=c;vlocal=1" --
case_ "ARCH=aarch64 cross" "arch_origin=command line;arch=aarch64;gen=generated-aarch64-lazy;simd=asm;vlocal=0" -- ARCH=aarch64
case_ "ARCH empty = host" "arch=x86_64;gen=generated-lazy-vl" -- ARCH=
case_ "floor flags: x86_64 genarch = x86-64-v3 (cpuprobe.h)" "genarch=-march=x86-64-v3" --
case_ "floor flags: aarch64 genarch = armv8.2-a floor without rcpc" "genarch=-march=armv8.2-a+lse+crc+rdm+dotprod+fp16" -- ARCH=aarch64
case_ "floor flags: zig cc spelling (aarch64, x86_64)" "genarch=-mcpu=generic+v8_2a+lse+crc+rdm+dotprod+fullfp16" -- ARCH=aarch64 "CC=/z/zig cc"
case_ "floor flags: zig cc spelling x86_64" "genarch=-mcpu=x86_64_v3" -- "CC=/z/zig cc"
case_ "preempt from profile" "preempt=entry;pin=--no-adr-table --jt-window 16 --adr-window 12 --mod0-seeds --excl idiom" --
case_ "PREEMPT=loop_edge override" "preempt=loop_edge;pin=--no-adr-table --jt-window 16 --adr-window 12 --mod0-seeds --preempt loop_edge --excl idiom;args=--simd c --regs lazy --vlocal --preempt loop_edge --cold-lines 3000 --cold-split 20000 --no-adr-table --jt-window 16 --adr-window 12 --mod0-seeds --excl idiom" -- PREEMPT=loop_edge
case_ "REGS=mem drops preempt" "pin=--no-adr-table --jt-window 16 --adr-window 12 --mod0-seeds --excl idiom;gen=generated" -- REGS=mem PREEMPT=loop_edge
case_ "EXEC=native aarch64 (NCE)" "gen=generated-aarch64-lazy-nce;args=--simd asm --regs lazy --cold-lines 3000 --cold-split 20000 --no-adr-table --jt-window 16 --adr-window 12 --mod0-seeds --nce-table --excl idiom" -- ARCH=aarch64 EXEC=native
case_ "EXEC=lifted default: no site table" "gen=generated-aarch64-lazy;args=--simd asm --regs lazy --cold-lines 3000 --cold-split 20000 --no-adr-table --jt-window 16 --adr-window 12 --mod0-seeds --excl idiom" -- ARCH=aarch64
# the generator (P3): glgen by default, patches as data or none; a .py table needs the py oracle; glgen refuses at gen time
case_ "glgen default, .py patches refused at gen" "gencmd=build/guestlifter/glgen a64;gendep=build/guestlifter/glgen;patcharg=" --
case_ "glgen from an SDK bundle" "gencmd=/sdk/tools/glgen/glgen a64;gendep=" -- NXGLUE_SDK_HOST=/sdk
sed 's|^patches .*|patches     = tools/game_patches.tsv|' "$t/guestlifter.profile" > "$t/tsv.profile"
case_ "patches .tsv" "patcharg=--patches $t/tools/game_patches.tsv;refuse=" -- GUESTLIFTER_PROFILE=tsv.profile
mkdir -p "$t/tools"; : > "$t/tools/game_patches_local.tsv"
case_ "patches .tsv + local table" "patcharg=--patches $t/tools/game_patches.tsv --patches $t/tools/game_patches_local.tsv" -- GUESTLIFTER_PROFILE=tsv.profile
rm -f "$t/tools/game_patches_local.tsv"
sed 's|^patches .*|patches     = none|' "$t/guestlifter.profile" > "$t/none.profile"
case_ "patches none" "patcharg=--no-patches;refuse=" -- GUESTLIFTER_PROFILE=none.profile
got=$(make -s -C "$t" guestlifter-gen 2>&1); rc=$?
if [ $rc != 0 ] && echo "$got" | grep -q "glgen reads the data form"; then echo "test_mk: glgen + .py patches refused ok"
else echo "test_mk: glgen + .py patches refused FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
for g in bogus py; do
    got=$(make -s -C "$t" GUESTLIFTER_GENERATOR=$g show 2>&1); rc=$?
    if [ $rc != 0 ] && echo "$got" | grep -q "glgen only"; then echo "test_mk: GUESTLIFTER_GENERATOR=$g rejected ok"
    else echo "test_mk: GUESTLIFTER_GENERATOR=$g rejected FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
done
got=$(make -s -C "$t" EXEC=native show 2>&1); rc=$?
if [ $rc != 0 ] && echo "$got" | grep -q "EXEC=native needs an aarch64 Linux target"; then echo "test_mk: EXEC=native on x86_64 rejected ok"
else echo "test_mk: EXEC=native on x86_64 rejected FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
got=$(make -s -C "$t" PREEMPT=bogus show 2>&1); rc=$?
if [ $rc != 0 ] && echo "$got" | grep -q "PREEMPT=bogus: entry or loop_edge"; then echo "test_mk: PREEMPT=bogus rejected ok"
else echo "test_mk: PREEMPT=bogus rejected FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
# arch = a32 (r4 draft): a scratch port with tests/profiles/ref-a32.profile
a=$(mktemp -d); trap 'rm -rf "$t" "$a"' EXIT
cp "$here/tests/profiles/ref-a32.profile" "$a/guestlifter.profile"
sed 's/^show:/show:\n\t@echo "guest=$(GUESTLIFTER_GUEST_ARCH)"; echo "cflags=$(GUESTLIFTER_CFLAGS)"; echo "rt=$(GUESTLIFTER_RT_HEADER)"; echo "rtcflags=$(GUESTLIFTER_RT_CFLAGS)"; echo "a32cflags=$(GUESTLIFTER_A32_CFLAGS)"; echo "a32hle=$(GUESTLIFTER_A32_HLE)"; echo "gamelibpy=$(filter %.py,$(GUESTLIFTER_GAMELIB_SRCS))"; echo "glgensrc=$(words $(filter %gen.cpp,$(GUESTLIFTER_GAMELIB_SRCS)))"; echo "hle=$(GL_HLE)"/' "$t/Makefile" > "$a/Makefile"
t0=$t; t=$a
case_ "a32 profile" "guest=a32;gen=generated;args=--cold-lines 3000;pin=;cflags=-I$here/include/guestlifter/a32;rt=guestlifter_rt.h;rtcflags=-I$here/include/guestlifter -I$here/include/guestlifter/a32 -I$here/include/guestlifter/rt/a32;a32cflags=-DGUESTLIFTER_A32=1;a32hle=$here/include/guestlifter/rt/a32/hle32_symbols.txt;vlocal=0" --
case_ "a32 ARCH=aarch64 cross" "gen=generated-aarch64;args=--cold-lines 3000" -- ARCH=aarch64
# the A32 generator (P4): glgen a32 only (glgen/a32; gen32.py deleted 11-25)
case_ "a32 glgen a32 default" "gencmd=build/guestlifter/glgen a32;gendep=build/guestlifter/glgen" --
case_ "a32 glgen a32 from an SDK bundle" "gencmd=/sdk/tools/glgen/glgen a32;gendep=" -- NXGLUE_SDK_HOST=/sdk
# GAMELIB_ID of an a32 port names glgen's sources, not the retired Python frontend (an SDK bundle ships no .py)
case_ "a32 gamelib id hashes glgen, no Python" "gamelibpy=;glgensrc=1" --
# hle = lib:include/<p> is under GUESTLIFTER_INCDIR (an SDK bundle keeps the headers in its include/, not under tools/guest-lifter)
b=$(mktemp -d); trap 'rm -rf "$t" "$a" "$b"' EXIT
sed 's|^hle = .*|hle = lib:include/guestlifter/rt/a32/hle32_symbols.txt|' "$a/guestlifter.profile" > "$b/guestlifter.profile"; cp "$a/Makefile" "$b/Makefile"
tsave=$t; t=$b
case_ "a32 hle lib:include/ in the monorepo" "hle=$here/include/guestlifter/rt/a32/hle32_symbols.txt" --
case_ "a32 hle lib:include/ in an SDK bundle" "hle=/sdk/include/guestlifter/rt/a32/hle32_symbols.txt" -- GUESTLIFTER_INCDIR=/sdk/include
t=$tsave
for bad in "REGS=lazy|arch = a32 has regs = mem only" "EXEC=native|EXEC=native is AArch64 only" "GUESTLIFTER_GENERATOR=py|glgen only"; do
    got=$(make -s -C "$t" "${bad%%|*}" show 2>&1); rc=$?
    if [ $rc != 0 ] && echo "$got" | grep -qF "${bad#*|}"; then echo "test_mk: a32 ${bad%%|*} rejected ok"
    else echo "test_mk: a32 ${bad%%|*} rejected FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
done
t=$t0
case_ "a64: the neutral rt cflags, no A32 cflags, no Python in GAMELIB_ID" "rtcflags=-I$here/include/guestlifter -I$here/include/guestlifter/a32 -I$here/include/guestlifter/rt/a32;a32cflags=;rt=guestlifter_rt.h;gamelibpy=;glgensrc=1" -- -f "$a/Makefile" GUESTLIFTER_PROFILE="$t/guestlifter.profile"
# r13 transition (11-22): GUESTLIFTER_RT_SRCS is the library's one implementing file, for ports not switched yet
got=$(make -s -C "$t" --eval 'rtsrcs: ; @echo "$(GUESTLIFTER_RT_SRCS)"' rtsrcs 2>&1); rc=$?
if [ $rc = 0 ] && [ "$got" = "$(cd "$here" && pwd)/src/guestlifter_rt.c" -o "$got" = "$here/src/guestlifter_rt.c" ] && [ -f "$got" ]; then echo "test_mk: GUESTLIFTER_RT_SRCS = src/guestlifter_rt.c ok"
else echo "test_mk: GUESTLIFTER_RT_SRCS = src/guestlifter_rt.c FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
# a profile hle file that does not exist fails guestlifter-gen (was: the list dropped silently)
sed "s|^hle .*|hle         = no-such-hle-list.txt|; s|^patches .*|patches     = none|; s|^exefs .*|exefs       = nohle-exefs|" "$t/guestlifter.profile" > "$t/nohle.profile"; mkdir -p "$t/nohle-exefs"; : > "$t/nohle-exefs/sdk"
got=$(make -s -C "$t" GUESTLIFTER_PROFILE=nohle.profile guestlifter-gen 2>&1); rc=$?
if [ $rc != 0 ] && echo "$got" | grep -q "no-such-hle-list.txt: no such file"; then echo "test_mk: missing hle file rejected ok"
else echo "test_mk: missing hle file rejected FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
got=$(make -s -C "$t" guestlifter-check 2>&1); rc=$?   # (GUESTLIFTER_ROOT here is this checkout: no vendored copy)
if [ $rc = 0 ] && echo "$got" | grep -q "the library checkout"; then echo "test_mk: checkout guestlifter-check ok"
else echo "test_mk: checkout guestlifter-check FAIL (rc $rc: $got)"; fails=$((fails + 1)); fi
# no Python: python / python3 on PATH only leave a mark; make show and make guestlifter-gen (no game files: every
# module skipped, the profile still read and checked) must not run them
mkdir -p "$t/nopy"; for p in python python3; do printf '#!/bin/sh\necho "$0 $*" >> %s/nopy/ran\nexit 1\n' "$t" > "$t/nopy/$p"; chmod +x "$t/nopy/$p"; done
got=$(PATH="$t/nopy:$PATH" make -s -C "$t" GUESTLIFTER_PROFILE=none.profile show guestlifter-gen 2>&1); rc=$?
if [ $rc = 0 ] && [ ! -f "$t/nopy/ran" ] && echo "$got" | grep -q "absent, skipped"; then echo "test_mk: no Python in show + guestlifter-gen ok"
else echo "test_mk: no Python in show + guestlifter-gen FAIL (rc $rc; ran: $(cat "$t/nopy/ran" 2>/dev/null | tr '\n' ' '); $got)"; fails=$((fails + 1)); fi
# GAMELIB_ID inputs: the id is the hash of $(GUESTLIFTER_GAMELIB_SRCS) contents, as a port computes it. It
# names glgen's sources (glgen/ of a bundle-shaped library folder here); one changed byte of a glgen source changes it, a copy of the library
# at another path does not, the patch table does.
gid_lib() {  # gid_lib <dir>: a library folder whose glgen/ is a copy of modules/guest-lifter/glgen (the rest linked); prints the sha256 of the hashed files
    d=$1; mkdir -p "$d"; for x in mk include tools; do ln -sfn "$here/$x" "$d/$x"; done
    rm -rf "$d/glgen"; cp -R "$here/glgen" "$d/glgen"
}
gid() {  # gid <dir> [make args]
    d=$1; shift
    make -s -C "$t" GUESTLIFTER_ROOT="$d" GUESTLIFTER_TOOL="$t/build/guestlifter/glgen" "$@" gid 2>&1 | tail -1
}
printf 'gid:\n\t@cat $(GUESTLIFTER_GAMELIB_SRCS) | sha256sum | cut -c1-16\n' >> "$t/Makefile"
sed -i 's|^GUESTLIFTER_ROOT := .*|GUESTLIFTER_ROOT ?= '"$here"'|' "$t/Makefile"
gid_lib "$t/libA"; mkdir -p "$t/p2"; gid_lib "$t/p2/libB"
a1=$(gid "$t/libA"); a2=$(gid "$t/libA"); b1=$(gid "$t/p2/libB")
echo "x" >> "$t/libA/glgen/gen.cpp"; a3=$(gid "$t/libA")
if [ -n "$a1" ] && [ "$a1" = "$a2" ] && [ "$a1" = "$b1" ] && [ "$a1" != "$a3" ]; then echo "test_mk: GAMELIB_ID: stable, path-independent, moved by a glgen source byte ok"
else echo "test_mk: GAMELIB_ID FAIL (same dir $a1/$a2, other path $b1, edited $a3)"; fails=$((fails + 1)); fi
# the layer folders (glgen rewrite step 3: glgen/ir, a64, emit) are generator sources too: a byte in a subfolder
# file, or a new file there, moves the id
gid_lib "$t/libD"; s1=$(gid "$t/libD"); sub=$(ls "$t/libD"/glgen/*/*.cpp 2>/dev/null | head -1)
[ -n "$sub" ] && echo "x" >> "$sub"; s2=$(gid "$t/libD")
mkdir -p "$t/libD/glgen/ir"; printf '// new\n' > "$t/libD/glgen/ir/zz_new.hpp"; s3=$(gid "$t/libD")
if [ -n "$sub" ] && [ -n "$s1" ] && [ "$s1" = "$a1" ] && [ "$s1" != "$s2" ] && [ "$s2" != "$s3" ]; then echo "test_mk: GAMELIB_ID: a glgen/*/ source byte and a new glgen/*/ file move it ok"
else echo "test_mk: GAMELIB_ID subfolder FAIL (file ${sub:-none}: $s1 / edited $s2 / new file $s3; base $a1)"; fails=$((fails + 1)); fi
printf 'tools/game_patches.tsv\n' > /dev/null; mkdir -p "$t/tools"; printf 'x\n' > "$t/tools/game_patches.tsv"
d1=$(gid "$t/libA" GUESTLIFTER_PROFILE=tsv.profile); printf 'y\n' >> "$t/tools/game_patches.tsv"; d2=$(gid "$t/libA" GUESTLIFTER_PROFILE=tsv.profile)
if [ -n "$d1" ] && [ "$d1" != "$d2" ]; then echo "test_mk: GAMELIB_ID: the patch table moves it ok"
else echo "test_mk: GAMELIB_ID patch table FAIL ($d1 $d2)"; fails=$((fails + 1)); fi
echo "test_mk: $fails failure(s)"
[ $fails = 0 ]
