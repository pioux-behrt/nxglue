#!/bin/sh
# tests/t0/test_t0.sh: T0, the native-reference block oracle (docs/oracle.md "T0"; make test-t0, in make test-native).
# SPDX-License-Identifier: MIT. No Python.
#   sh tests/t0/test_t0.sh GLGEN [VECTORS]
# Every committed vector (tests/t0/vectors.txt: blocks an AArch64 CPU ran natively, see record.sh) is lifted by
# `GLGEN lift-block` in both forms (mem, lazy) and run by t0run against the CPU's result:
#   x86 (--simd c) at -O1 and -O0; aarch64 (--simd asm and c, -O1) natively or under qemu-aarch64 when this
#   machine can run aarch64 code (skipped, and said so, otherwise).
# Self-test (must FAIL, else this test fails; first an unplanted baseline of the same arm must PASS): the planted generator bugs (--plant ge-gt: GE emitted as GT;
# --plant minnm-min: FMINNM as FMIN, a NaN-only difference) and one corrupted vector.
# Case floor (S0): a passing arm must have run every vector and passed at least
# T0_FLOOR_PCT percent of them (default 90; the rest are waived/known): fewer is a FAIL, never a pass. T0_NO_SKIP=1 (the
# gate form, make test-oracles) fails on a skipped arm.
# T0_KEEP=DIR keeps the work folder; T0_ARMS="x86-mem-O1 ..." picks arms; T0_JOBS=N parallel compiles (default 4).
set -eu
GLGEN=$1
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
VEC=${2:-$HERE/vectors.txt}
KNOWN=$HERE/known.txt
KNOWN_C=$HERE/known-c.txt  # extra waivers of the portable C FP/SIMD path (--simd c)
W=${T0_KEEP:-$(mktemp -d "${TMPDIR:-/tmp}/t0.XXXXXX")}
mkdir -p "$W"
[ -n "${T0_KEEP:-}" ] || trap 'rm -rf "$W"' EXIT
INC="-I$ROOT/include/guestlifter -I$HERE"
CF="-fno-strict-aliasing -w"
X86CC="clang --target=x86_64-linux-gnu ${T0_ARCH_X86:--march=x86-64-v3}"  # (T0_ARCH_*: other arch flags, cpumap-use 11-27)
A64CC="clang --target=aarch64-linux-gnu ${T0_ARCH_A64:--mcpu=generic} -static -fuse-ld=lld"
case $(uname -m) in
aarch64) A64RUN= ;;
*) if command -v qemu-aarch64 >/dev/null 2>&1; then A64RUN=qemu-aarch64; else A64RUN=none; fi ;;
esac
[ "$(uname -m)" = x86_64 ] || X86CC=none

fail=0
cc -O1 -o "$W/t0gen" "$HERE/t0gen.c"
"$W/t0gen" blocks "$VEC" > "$W/blocks.txt"
nv=$(wc -l < "$W/blocks.txt")
[ "$nv" -gt 0 ] || { echo "test_t0: no vectors in $VEC"; exit 1; }
grep -q 'synthetic' "$VEC" || { echo "test_t0: $VEC has no provenance header"; exit 1; }

# lift <tag> <glgen args...>: the lifted C of every block, split in 8 files (compile time)
lift() {
    tag=$1; shift
    "$GLGEN" lift-block "$@" < "$W/blocks.txt" > "$W/$tag.c"
}
# build <exe> <cc> <opt> <extra cflags> <lifted.c>
build() {
    $2 $3 $CF $4 $INC -o "$1" "$HERE/t0run.c" "$5" -lm
}
# arm <name> <cc> <opt> <simd> <form> <runner> [plant]
run_arm() {
    name=$1 cc=$2 opt=$3 simd=$4 form=$5 runner=$6 plant=${7:-}
    extra= kc=; [ "$simd" = c ] && extra=-DT0_SIMD_C kc="--known $KNOWN_C"
    lift "$name" --simd "$simd" --form "$form" ${plant:+--plant $plant}
    build "$W/$name" "$cc" "$opt" "$extra" "$W/$name.c" 2> "$W/$name.cc.log" || { echo "test_t0: $name: lifted C does not compile"; tail -5 "$W/$name.cc.log"; return 1; }
    $runner "$W/$name" "$VEC" --known "$KNOWN" $kc --quiet > "$W/$name.out" 2>&1
}

# floor_ok <t0run output>: "t0run: N vectors: P pass ..." with N = every vector and P >= T0_FLOOR_PCT % of N
floor_ok() {
    set -- $(sed -n 's/^t0run: \([0-9]*\) vectors: \([0-9]*\) pass.*/\1 \2/p' "$1" | tail -1)
    [ $# = 2 ] || { echo "FAIL floor: no t0run summary line"; return 1; }
    if [ "$1" -ne "$nv" ] || [ $(($2 * 100)) -lt $((nv * ${T0_FLOOR_PCT:-90})) ]; then
        echo "FAIL floor: $1 of $nv vectors run, $2 pass < ${T0_FLOOR_PCT:-90}% (the oracle compared too little)"; return 1
    fi
}
skip() { echo "SKIP $1"; [ -z "${T0_NO_SKIP:-}" ] || { echo "FAIL $1: skipped under T0_NO_SKIP"; fail=1; }; }
ARMS=${T0_ARMS:-"x86-mem-O1 x86-lazy-O1 x86-mem-O0 x86-lazy-O0 a64-mem-O1 a64-lazy-O1 a64c-mem-O1 a64c-lazy-O1"}
for a in $ARMS; do
    host=${a%%-*}; rest=${a#*-}; form=${rest%-*}; opt=-${rest#*-}
    case $host in
    x86) [ "$X86CC" != none ] || { skip "$a (not an x86_64 machine)"; continue; }
         cc=$X86CC simd=c runner= ;;
    a64|a64c) [ "$A64RUN" != none ] || { skip "$a (no aarch64 CPU or qemu-aarch64 here)"; continue; }
         cc=$A64CC; simd=asm; [ $host = a64c ] && simd=c; runner=$A64RUN ;;
    esac
    if run_arm "$a" "$cc" "$opt" $simd "$form" "$runner" && floor_ok "$W/$a.out"; then
        echo "PASS $a: $(tail -1 "$W/$a.out")"
    else
        echo "FAIL $a: $(tail -1 "$W/$a.out" 2>/dev/null)"
        grep '^FAIL' "$W/$a.out" | head -10
        fail=1
    fi
done

# self-test: each plant must be caught (exit 1 with FAIL lines of the expected classes) on the first x86 arm
st_cc=$X86CC st_runner= st_simd=c
if [ "$X86CC" = none ]; then st_cc=$A64CC st_runner=$A64RUN st_simd=c; fi
if [ "$st_cc" != none ] && [ "$st_runner" != none ] &&
   ! run_arm self-base "$st_cc" -O1 $st_simd mem "$st_runner"; then
    # a plant "caught" against a baseline that already fails proves nothing: the self-test needs a clean baseline
    echo "FAIL self-test: the unplanted baseline (same arm) is not clean: $(tail -1 "$W/self-base.out" 2>/dev/null)"; fail=1
elif [ "$st_cc" != none ] && [ "$st_runner" != none ]; then
    echo "PASS self-test: clean baseline ($(tail -1 "$W/self-base.out"))"
    for p in ge-gt:b_cmpsel minnm-min:b_vfp; do
        plant=${p%%:*} cls=${p#*:}
        if run_arm "self-$plant" "$st_cc" -O1 $st_simd mem "$st_runner" "$plant"; then
            echo "FAIL self-test: --plant $plant was not caught"; fail=1
        elif ! grep -q "^FAIL $cls" "$W/self-$plant.out"; then
            echo "FAIL self-test: --plant $plant: no FAIL in $cls ($(tail -1 "$W/self-$plant.out"))"; fail=1
        else
            echo "PASS self-test: --plant $plant caught ($(grep -c '^FAIL' "$W/self-$plant.out") cases, e.g. $(grep -m1 '^FAIL' "$W/self-$plant.out" | cut -c1-60))"
        fi
    done
    # a corrupted vector: the first b_carry vector's first result field gets one bit flipped
    awk 'BEGIN{d=0} /^b_carry/ && !d { split($0, h, " : "); n=split(h[2], f, " "); split(f[1], kv, "=");
         if (kv[2] == "") { print; next } v=kv[2]; last=substr(v, length(v)); x=index("0123456789abcdef", last);
         f[1]=kv[1] "=" substr(v,1,length(v)-1) substr("1032547698badcfe", x, 1);
         s=f[1]; for(i=2;i<=n;i++) s=s " " f[i]; print h[1] " : " s; d=1; next } {print}' "$VEC" > "$W/corrupt.txt"
    lift self-corrupt --simd $st_simd --form mem
    if build "$W/self-corrupt" "$st_cc" -O1 -DT0_SIMD_C "$W/self-corrupt.c" 2>/dev/null &&
       ! $st_runner "$W/self-corrupt" "$W/corrupt.txt" --known "$KNOWN" --known "$KNOWN_C" --quiet > "$W/self-corrupt.out" 2>&1 &&
       grep -q '^FAIL b_carry' "$W/self-corrupt.out" && [ "$(grep -c '^FAIL' "$W/self-corrupt.out")" = 1 ]; then
        echo "PASS self-test: a corrupted vector is caught"
    else
        echo "FAIL self-test: a corrupted vector was not caught"; fail=1
    fi
else
    echo "SKIP self-test (no runnable arm here)"
fi
[ $fail = 0 ] && echo "test_t0: PASS ($nv vectors)" || echo "test_t0: FAIL"
exit $fail
