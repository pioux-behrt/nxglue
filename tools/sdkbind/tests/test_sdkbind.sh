#!/bin/sh
# tools/sdkbind/tests/test_sdkbind.sh <build dir>: sdkbind on fixture NSOs (tests/mkfix.py, our own names) with a fake
# table (closure, tiers, blocking rows, selection, deny, GNU hash, LZ4) and with sys-host's real table (the thunks
# run the rows: tests/harness.c, player and dual build). SPDX-License-Identifier: MIT
set -u
B=$1; here=$(cd "$(dirname "$0")" && pwd); fails=0
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
CC=${SDKBIND_TEST_CC:-clang}   # (generated code needs clang: cpu.h builtins)
GLINC=$here/../../../modules/guest-lifter/include/guestlifter
check() { if sh -c "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
mkdir -p "$T/x/exefs"
python3 "$here/mkfix.py" "$T/x/exefs/sdk" _ZN2zz4pure3addEii _ZN2zz4pure4halfEf _ZN2zz4wait5sleepEl \
  _ZN2zz4file4OpenEPNS_10FileHandleEPKc _ZN2zz4file5CloseENS_10FileHandleE _ZN2zz4file4SeekENS_10FileHandleEl \
  _ZN2zz4lock4LockEPNS_8LockTypeE _ZN2zz3dir4OpenEPNS_9DirHandleE _ZN2zz5other1fEv _ZN2zz2ev4WaitEPNS_6EvTypeE
printf 'prefix = X\nmodules = sdk@0x7004000000 main@0x7000000000\nexefs = exefs\nsdk_bind = auto\n' > "$T/x/p.profile"
"$B/sdkbind-fake" --profile "$T/x/p.profile" --out "$T/o1" > "$T/o1.log" 2>&1; rc=$?
check "auto: exit 0, main absent is fine" "[ $rc = 0 ]"
R=$T/o1/report.txt
check "report: module line with build id and sdk version" "grep -q '^module sdk .*build 5db1fa, NintendoSdk_nnSdk-99_1_0-Test, 10 exported functions' $R"
check "L0 family bound, absent row counted" "grep -q 'family zz.pure .*bound: 2 of 3 row(s) (2 in this dump), 32 guest bytes' $R"
check "blocking row (B) bound: no thunk code of its own" "grep -q 'family zz.wait .*bound: 1 of 1' $R && grep -q 'void hle__ZN2zz4wait5sleepEl(Cpu \*c)' $T/o1/thunks.c"
check "L1 closure: a member without a row refuses the family" "grep -q 'family zz.file .*refused: 1 exported member(s) without a row (first: _ZN2zz4file4SeekENS_10FileHandleEl)' $R"
check "L2 off its verified build list refused" "grep -q 'family zz.lock .*refused: L2: sdk build 5db1fa is not on the layout variant' $R"
check "L2 on its verified build list bound" "grep -q 'family zz.ev .*bound: 1 of 1' $R"
check "L1 complete family bound" "grep -q 'family zz.dir .*bound: 1 of 1' $R"
check "hle-sdk.txt lists exactly the 5 bound names" "[ \$(grep -vc '^#' $T/o1/hle-sdk.txt) = 5 ] && grep -qx _ZN2zz4pure4halfEf $T/o1/hle-sdk.txt && ! grep -q Seek $T/o1/hle-sdk.txt"
check "no hle-main.txt for an absent module" "[ ! -e $T/o1/hle-main.txt ]"
check "bind.tsv: address = base + value" "grep -q '^sdk	0x7004000200	16	_ZN2zz4pure3addEii	zz.pure	L0	0	lib-a$' $T/o1/bind.tsv"
check "thunk: float argument and result through v0" "grep -q 'sb_set_v0f(c, f(s->env, sb_vf(c, 0)))' $T/o1/thunks.c"
check "thunk: int32 result zero-extended" "grep -q 'c->x\[0\] = (uint32_t)f(s->env, (int32_t)c->x\[0\], (int32_t)c->x\[1\])' $T/o1/thunks.c"
check "thunks.c compiles without core/rt headers" "$CC -std=c11 -Wall -Wextra -Werror -c -I$GLINC $T/o1/thunks.c -o $T/t1.o"
check "thunks.c compiles against nxglue_rt.h (the same plan layout)" "$CC -std=c11 -Wall -Wextra -Werror -c -I$GLINC -I$here/../../../core/rt/include $T/o1/thunks.c -o $T/t2.o"
check "the plan is exported" "nm -g $T/t1.o | grep -q ' D nxglue_sdk_plan'"
"$B/sdkbind-fake" --profile "$T/x/p.profile" --out "$T/o2" --sdk-bind zz.pure,zz.file --deny zz.file > /dev/null 2>&1
check "--sdk-bind list + --deny" "grep -q 'family zz.dir .*refused: not selected' $T/o2/report.txt && grep -q 'family zz.file .*refused: denied' $T/o2/report.txt && grep -q 'family zz.pure .*bound' $T/o2/report.txt"
"$B/sdkbind-fake" --profile "$T/x/p.profile" --out "$T/o3" --sdk-bind off > /dev/null 2>&1
check "off: no plan, empty lists" "! grep -q nxglue_sdk_plan $T/o3/thunks.c && [ \$(grep -vc '^#' $T/o3/hle.txt) = 0 ] && $CC -std=c11 -Wall -Werror -c -I$GLINC $T/o3/thunks.c -o $T/t3.o"
mkdir -p "$T/g/exefs"; python3 "$here/mkfix.py" --gnu "$T/g/exefs/sdk" _ZN2zz4pure3addEii _ZN2zz5other1fEv
printf 'prefix = X\nmodules = sdk@0x7004000000\nexefs = exefs\nsdk_bind = auto\n' > "$T/g/p.profile"
"$B/sdkbind-fake" --profile "$T/g/p.profile" --out "$T/o4" > /dev/null 2>&1
check "GNU hash only: symbols counted" "grep -q 'module sdk .*2 exported functions' $T/o4/report.txt && grep -qx _ZN2zz4pure3addEii $T/o4/hle-sdk.txt"
printf 'prefix = X\nmodules = sdk@0x7004000000\nexefs = exefs\narch = a32\nsdk_bind = auto\n' > "$T/g/a.profile"
"$B/sdkbind-fake" --profile "$T/g/a.profile" --out "$T/o5" > /dev/null 2>&1; rc=$?
check "arch = a32 refused" "[ $rc = 3 ]"
# the real table: sys-host's util rows end to end
mkdir -p "$T/r/exefs"; python3 "$here/mkfix.py" "$T/r/exefs/sdk" _ZN2nn4util11ReferSymbolEPKv _ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc _ZN2nn4util15RelocationTable8RelocateEv _ZN2nn4util5OtherEv
printf 'prefix = X\nmodules = sdk@0x7004000000\nexefs = exefs\nsdk_bind = util\n' > "$T/r/p.profile"
"$B/sdkbind" --profile "$T/r/p.profile" --out "$T/r/o" > /dev/null 2>&1
check "real table: util bound" "grep -q 'family util .*sys-host  bound: 3 of [0-9]* row(s) (3 in this dump)' $T/r/o/report.txt"
HH=$here/../../../modules/sys-host
CCH="$CC -std=c11 -Wall -Wextra -Werror -I$GLINC -I$here/../../../core/rt/include -I$HH/include -I$here/.."
check "harness (player build): thunks call the rows" "$CCH $T/r/o/thunks.c $here/harness.c $here/../thunk_gen.c $HH/build/libsyshost.a -lpthread -lm -o $T/h1 && $T/h1"
"$B/sdkbind" --profile "$T/r/p.profile" --out "$T/r/k" --keep > /dev/null 2>&1
check "dual build: every slot carries twin = 1, a player build none" "grep -q '{0, 0, 0, 1}' $T/r/k/thunks.c && ! grep -q '{0, 0, 0, 1}' $T/r/o/thunks.c"
check "harness (dual build): skip runs the __lifted twin" "$CCH -DKEEP $T/r/k/thunks.c $here/harness.c $here/../thunk_gen.c $HH/build/libsyshost.a -lpthread -lm -o $T/h2 && $T/h2 2> $T/h2.err"
check "mode F: 50 synthetic inputs agree" "grep -q 'F synthetic _ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc: 50 input(s), 0 mismatch' $T/h2.err"
check "mode F: a wrong twin result is a mismatch" "grep -q 'F mismatch _ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc: .*result 0, lifted 0x4d' $T/h2.err"
check "mode F: a twin write next to the row's is a mismatch" "grep -q 'next to the row.s writes: lifted wrote ff' $T/h2.err"
check "mode F: Relocate, 3000 synthetic inputs (overlapping structs) agree, all comparable" "grep -q 'F synthetic _ZN2nn4util15RelocationTable8RelocateEv: 3000 input(s), 0 mismatch(es), 0 not comparable' $T/h2.err"
check "mode F: exit summary" "grep -q 'F total: 3054 compared, 2 mismatch(es), 0 not comparable' $T/h2.err"
# image.jpegdec (L2, on its verified build list): synthetic inputs from our own JPEG writer (sb_jpegw.h) and the
# recorded-stream replay (X_SDKDIFF_JPEG), the twin = the row on real memory (tests/harness_jpeg.c)
mkdir -p "$T/j/exefs"; python3 "$here/mkfix.py" --bid 3ae34e689d7a35f13cbf42bfd672af8b5eb64a9d "$T/j/exefs/sdk" _ZN2nn4util11ReferSymbolEPKv _ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m
printf 'prefix = X\nmodules = sdk@0x7004000000\nexefs = exefs\nsdk_bind = util,image.jpegdec\n' > "$T/j/p.profile"
"$B/sdkbind" --profile "$T/j/p.profile" --out "$T/j/k" --keep > /dev/null 2>&1
check "image.jpegdec: bound on its verified build (L2); the dual thunk never diffs a live call" "grep -q 'family image.jpegdec .*bound: 1 of 1' $T/j/k/report.txt && ! grep -q 'sb_diff([0-9]*, \"_ZN2nn5image' $T/j/k/thunks.c"
check "harness_jpeg (dual build) builds and runs" "$CCH $T/j/k/thunks.c $here/harness_jpeg.c $here/../thunk_gen.c $HH/build/libsyshost.a -lpthread -lm -o $T/hj && $T/hj $T/j/corpus.bin > $T/hj.out 2> $T/hj.err"
check "mode F: Decode, 2000 synthetic inputs agree, all comparable" "grep -q 'F synthetic _ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m: 2000 input(s), 0 mismatch(es), 0 not comparable' $T/hj.err"
check "mode F: JPEG replay, 22 records (2 skipped: no SOFn, too large at 1/8), 80 calls agree" "grep -q 'F jpeg: 22 record(s) (2 skipped), 80 call(s) compared both sides ([0-9]* status 0), 0 mismatch(es), 0 not comparable' $T/hj.err"
check "mode F: the Decode inputs reach status 0, -32 and -64" "grep -q 'harness_jpeg: ok' $T/hj.out"
# the codec.opus PCM tolerance (10 LSB per sample by default, per-stream overrides, global guards, corrupt packets)
check "mode F: codec.opus rule (10 ok/11 fail, override, version void, guards, corrupt)" "$CC -std=c11 -Wall -Wextra -Werror -Wno-unused-function -I$GLINC $here/t_modef_tol.c -lpthread -o $T/tol && $T/tol > $T/tol.out 2> $T/tol.err && ! grep -q FAIL $T/tol.out"
# the corpus half (opusgate) and rule 5: tiny PCM pairs, a local overrides tsv, a scratch status dir
python3 -I - "$T" <<'PYEOF'
import array, os, sys
t = sys.argv[1]
for d in ("ref", "ok", "bad"): os.makedirs(os.path.join(t, "pcm", d), exist_ok=True)
base = array.array("h", [(i * 37) % 2000 - 1000 for i in range(4000)])
def w(d, name, f):
    a = array.array("h", base)
    for i in range(len(a)): a[i] += f(i)
    open(os.path.join(t, "pcm", d, name + ".pcm"), "wb").write(a.tobytes())
for n in ("S1", "S2"): w("ref", n, lambda i: 0)
w("ok", "S1", lambda i: 10 if i == 5 else 0); w("ok", "S2", lambda i: 0)
w("bad", "S1", lambda i: 21 if i == 5 else 0); w("bad", "S2", lambda i: 11 if i == 7 else 0)
open(os.path.join(t, "ov.tsv"), "w").write("S1\tlibopus 1.5.2\t21\t#171\nS2\tlibopus 1.1.2\t30\t#171\n")
PYEOF
check "opusgate: 10 LSB passes" "$B/opusgate -v 'libopus 1.5.2-fixed' $T/pcm/ref $T/pcm/ok"
check "opusgate: 21 LSB fails without an override, passes with it; a version-mismatched override is void" "! $B/opusgate -v 'libopus 1.5.2-fixed' $T/pcm/ref $T/pcm/bad > $T/og1.out && grep -q 'FAIL stream S1: max |diff| 21' $T/og1.out && ! $B/opusgate -v 'libopus 1.5.2-fixed' -o $T/ov.tsv -f $T/fails.tsv $T/pcm/ref $T/pcm/bad > $T/og2.out && ! grep -q 'FAIL stream S1' $T/og2.out && grep -q 'FAIL stream S2: max |diff| 11' $T/og2.out"
[ $fails = 0 ] || { grep -h "\[sdkdiff\]\|harness_jpeg" $T/h2.err $T/hj.err $T/hj.out 2>/dev/null | grep -v "F summary" | head -12; }
[ $fails = 0 ] && echo "test_sdkbind: ok" || echo "test_sdkbind: $fails failure(s)"
[ $fails = 0 ]
