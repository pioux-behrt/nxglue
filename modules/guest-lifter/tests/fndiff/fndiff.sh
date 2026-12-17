#!/bin/bash
# tests/fndiff/fndiff.sh: per-function differential harness (research diffharness-20261201). SPDX-License-Identifier: MIT
#
# Runs the functions of one spec (specs/<family>.spec: SDK export names, argument generators, must-enter targets) on
# seeded typed inputs in up to four arms and compares them field by field:
#   native  the module's own AArch64 code on the CPU (src/nce through tests/difftest/harness.c -DDT_NATIVE): the oracle
#   a64     the lifted C (glgen --simd asm), aarch64        x86   the lifted C (glgen --simd c), x86-64
#   row     the -host library's SDK row (fd_row.c; unlift families only)
# Pairs: row~native (the unlift against the CPU), row~x86 (the unlift against the lifted twin: x86-only hosts),
# x86~native and a64~native (the lifter). aarch64 code runs natively on an aarch64 host, through FD_RUNNER_A64 (a board
# script), or under qemu-aarch64 (a black-box second opinion; a gate on real code takes a board, G3).
#
#   fndiff.sh --nso <module of the user's dump> --spec specs/<family>.spec --work <dir> [--arms row,x86,a64,native]
#             [--cases N] [--seed S] [--glgen <glgen>] [--regs lazy|mem] [--ratchet ratchet.tsv [--ratchet-write]]
#             [--no-skip] [--selftest]
# A spec line "keep span=<export name prefix>" keeps every lifted function inside the address span of those exports
# in the closure (code reached only through pointers, e.g. a library's method tables). The image carries the module's
# own relocations (fd_image), and the closure follows PLT self-imports to their definitions.
# The work folder holds the user's game code (lifted C, image, resolved addresses): keep it out of every repository.
# Exit: 0 pass, 1 a FAIL (or a SKIP with --no-skip, or the self-test plant not caught), 2 setup error.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
GL=$(cd "$here/../.." && pwd)            # modules/guest-lifter
ROOT=$(cd "$GL/../.." && pwd)            # the monorepo
nso= spec= work= arms=row,x86,a64,native cases=64 seed=1 glgen="$GL/build/glgen-cpp" regs=lazy ratchet= rwrite=0 noskip=0 selftest=0
while [ $# -gt 0 ]; do
    case $1 in
    --nso) nso=$2; shift ;; --spec) spec=$2; shift ;; --work) work=$2; shift ;; --arms) arms=$2; shift ;;
    --cases) cases=$2; shift ;; --seed) seed=$2; shift ;; --glgen) glgen=$2; shift ;; --regs) regs=$2; shift ;;
    --ratchet) ratchet=$2; shift ;; --ratchet-write) rwrite=1 ;; --no-skip) noskip=1 ;; --selftest) selftest=1 ;;
    *) echo "fndiff: unknown argument $1" >&2; exit 2 ;;
    esac
    shift
done
[ -n "$nso" ] && [ -n "$spec" ] && [ -n "$work" ] || { echo "usage: fndiff.sh --nso M --spec S --work D [...]" >&2; exit 2; }
[ -f "$nso" ] || { echo "fndiff: SKIP-SETUP no module $nso (the user's dump)" >&2; exit 2; }
family=$(basename "$spec" .spec)
mkdir -p "$work"
CC=${CC:-clang}
X86CC="$CC --target=x86_64-linux-gnu -march=x86-64-v3 -static"
A64CC="$CC --target=aarch64-linux-gnu -mcpu=generic -static -fuse-ld=lld -pthread"
CFLAGS="-O1 -fno-strict-aliasing -w"
has() { case ",$arms," in *",$1,"*) return 0 ;; esac; return 1; }
t0=$(date +%s)
log() { echo "fndiff: [$(( $(date +%s) - t0 ))s] $*" >&2; }
runner_a64() {   # how aarch64 code runs here
    if [ -n "${FD_RUNNER_A64:-}" ]; then echo "$FD_RUNNER_A64"; elif [ "$(uname -m)" = aarch64 ]; then echo ""; \
    elif command -v qemu-aarch64 > /dev/null; then echo qemu-aarch64; else echo NONE; fi
}

# 1. the dump side: image, resolved spec (addresses of this dump), skips
$CC -O1 -w -I "$ROOT/tools/sdkbind" -I "$ROOT/shared/sdk" -o "$work/fd_image" "$here/fd_image.c" "$ROOT/tools/sdkbind/nso_read.c"
text=$("$work/fd_image" "$nso" image "$work/image.bin" | awk '/^text/{print $2}')
"$work/fd_image" "$nso" resolve "$spec" "$work/resolved.tsv" > "$work/skips.txt"
"$work/fd_image" "$nso" spans "$spec" "$work/spans.txt"
# the row arm (built first: it also says which rows have a layout variant for this module's build)
if has row; then
    $X86CC $CFLAGS -I "$here" -I "$ROOT/shared/sdk" -I "$ROOT/modules/sys-host/include" -I "$ROOT/modules/sys-host/src/sdk" \
        -I "$ROOT/tools/sdkbind" -isystem "$ROOT/modules/sys-host/third_party/libjpeg" -I "$ROOT/modules/audio-host/include" -I "$ROOT/modules/audio-host/src/core" -isystem "$ROOT/modules/audio-host/third_party/opus/include" \
        -o "$work/row.exe" "$here/fd_row.c" "$ROOT/modules/sys-host/src/sdk/util.c" "$ROOT/modules/sys-host/src/sdk/os.c" "$ROOT/modules/audio-host/src/sdk/codec.c" \
        "$ROOT/modules/sys-host/src/sdk/image_jpeg.c" "$ROOT/modules/sys-host/src/sdk/image_jmem.c" "$ROOT"/modules/sys-host/third_party/libjpeg/j*.c
    # an L2 row binds only on the sdk builds its layout variant lists: on another build the row does not exist, so its
    # function is not tested there in any arm (a SKIP "not-exported:no-row-variant-...": uncovered, never a pass)
    bid=$("$work/fd_image" "$nso" buildid)
    "$work/row.exe" --variant "$bid" "$work/resolved.tsv" > "$work/novariant.txt"
    if [ -s "$work/novariant.txt" ]; then
        awk -v b="${bid:0:8}" 'FNR == NR { nv[$1] = 1; next } ($1 in nv) { printf "S %s %s not-exported:no-row-variant-for-build-%s\n", $1, $2, b > "/dev/stderr"; next } { print }' \
            "$work/novariant.txt" "$work/resolved.tsv" > "$work/resolved.tmp" 2>> "$work/skips.txt"
        mv "$work/resolved.tmp" "$work/resolved.tsv"
        log "build $bid: no row variant for $(grep -c . "$work/novariant.txt") function(s) (skipped in every arm)"
    fi
fi
nfn=$(grep -c . "$work/resolved.tsv" || true)
log "family $family: $nfn function(s) resolved, $(grep -c . "$work/skips.txt" || true) skipped (text 0x$(printf %x "$text"))"
[ "$nfn" -gt 0 ] || { cat "$work/skips.txt"; echo "fndiff: no function of the spec in this module" >&2; exit 2; }

# 2. lift the module once per form, cut out the closure of the functions under test (+ their must-enter targets)
gen() {   # gen <dir> <glgen args...>
    local d=$1; shift
    if [ ! -f "$d/.done" ] || [ "$(cat "$d/.done")" != "$*" ]; then
        rm -rf "$d"; mkdir -p "$d"
        "$glgen" main "$nso" 0x7000000000 "$d" "$@" > "$d/../$(basename "$d").log" 2>&1 || { tail -5 "$d/../$(basename "$d").log" >&2; exit 2; }
        echo "$*" > "$d/.done"
    fi
}
closure() {   # closure <gendir> <outdir>: the lifted functions reachable from the spec's functions
    local g=$1 o=$2
    rm -rf "$o"; mkdir -p "$o"
    awk -v mode=graph -f "$here/fd_extract.awk" "$g"/main_[0-9]*.c > "$o/graph.txt"
    awk '{print $2; print $5}' "$work/resolved.tsv" | tr ',' '\n' | grep -v '^-$' | sed 's/^/_/' > "$o/roots.txt"
    # roots: the spec's functions and must-enter targets, plus every function inside a "keep span=" (spans.txt:
    # code reached only through pointers the lifted C holds as constants, e.g. libjpeg's method tables). Edges: the
    # calls and function references of the graph, plus f_plt_<name>__<a> -> f_<name>__<def>: a PLT self-import goes
    # through the GOT, which fd_image's relocations point at this module's own definition.
    awk -v cap="${FD_CLOSURE_CAP:-400}" 'function pad(x) { while (length(x) < 16) x = "0" x; return x }
        FILENAME == ARGV[1] { want[$1] = 1; next }
        FILENAME == ARGV[2] { slo[++ns] = pad($1); shi[ns] = pad($2); next }
        { name[$1] = 1; file[$1] = $2; for (i = 3; i <= NF; i++) cal[$1] = cal[$1] " " $i
          a = $1; sub(/.*_/, "_", a); r = (a in want); x = pad(substr(a, 2))
          for (k = 1; k <= ns && !r; k++) if (x >= slo[k] && x < shi[k]) r = 1
          if (r) { q[++nq] = $1; inq[$1] = 1 }
          if ($1 !~ /^f_plt_/ && $1 ~ /__[0-9a-f]+$/) { b = $1; sub(/__[0-9a-f]+$/, "", b); def[b] = def[b] " " $1 } }
        END { for (h = 1; h <= nq; h++) {
                  e = cal[q[h]]
                  if (q[h] ~ /^f_plt_/) { b = q[h]; sub(/^f_plt_/, "f_", b); sub(/__[0-9a-f]+$/, "", b)
                                          if (b in def) { e = e def[b]; nplt++ } else noplt[q[h]] = 1 }
                  n = split(e, c, " "); for (i = 1; i <= n; i++) if ((c[i] in name) && !(c[i] in inq)) { q[++nq] = c[i]; inq[c[i]] = 1 } }
              for (h = 1; h <= nq; h++) print q[h], file[q[h]]; if (nq > cap) print "CAP", nq > "/dev/stderr"
              m = 0; for (p in noplt) m++
              if (nplt + m) printf "fndiff: PLT self-imports followed %d, no definition in this module %d\n", nplt, m > "/dev/stderr" }' \
        "$o/roots.txt" "$work/spans.txt" "$o/graph.txt" > "$o/keep.tsv"
    cut -d' ' -f1 "$o/keep.tsv" > "$o/keep.txt"
    for f in $(cut -d' ' -f2 "$o/keep.tsv" | sort -u); do
        awk -v mode=emit -v keep="$o/keep.txt" -f "$here/fd_extract.awk" "$f" > "$o/$(basename "$f")"
    done
    # functions referenced but not kept: leave the module through rt_dispatch (logged in trace; native runs them for
    # real, so a closure that misses a direct callee shows as a difference, never as a pass)
    cat "$o"/main_[0-9]*.c | grep -o 'f_[A-Za-z0-9_]*(Cpu \*c);' | sed 's/(Cpu \*c);//' | sort -u > "$o/decl.txt"
    { echo '#include "cpu.h"'; comm -23 "$o/decl.txt" <(sort "$o/keep.txt") | awk '{a = $1; sub(/.*_/, "", a); printf "void %s(Cpu *c) { c->pc = 0x%sull; rt_dispatch(c); }\n", $1, a}'; } > "$o/stubs.c"
    # the function table of the closure (sorted by address: harness fn_index bisects)
    awk '{a = $1; sub(/.*_/, "", a); print a, $1}' "$o/keep.tsv" | sort > "$o/addrs.txt"
    { echo '#include "cpu.h"'; awk '{print "void " $2 "(Cpu *c);"}' "$o/addrs.txt"
      printf 'const uint64_t main_fn_addrs[] = {'; awk '{printf "0x%sull,", $1}' "$o/addrs.txt"; echo '};'
      printf 'const GuestFn main_fn_ptrs[] = {'; awk '{printf "%s,", $2}' "$o/addrs.txt"; echo '};'
      echo "const uint64_t main_fn_count = $(grep -c . "$o/addrs.txt");"; } > "$o/table.c"
    log "closure $(basename "$o"): $(grep -c . "$o/keep.txt") function(s) from $(cut -d' ' -f2 "$o/keep.tsv" | sort -u | grep -c .) chunk(s), $(comm -23 "$o/decl.txt" <(sort "$o/keep.txt") | grep -c .) stub(s)"
}
HARN="$GL/tests/difftest/harness.c"
INC="-I $GL/include/guestlifter -I $ROOT/tools/sdkbind"   # (tools/sdkbind: sb_jpegw.h, the image.jpegdec generator)
build_lifted() {   # build_lifted <arm> <cc>
    local o=$work/cl-$1
    $2 $CFLAGS -DDT_FNDIFF $INC -o "$work/$1.exe" "$HARN" "$o"/main_[0-9]*.c "$o/stubs.c" "$o/table.c" -lm
}
if has x86; then gen "$work/gen-x86" --simd c --regs "$regs" --fnprof; closure "$work/gen-x86" "$work/cl-x86"; build_lifted x86 "$X86CC"; fi
RA=$(runner_a64)
if has a64 || has native; then
    if [ "$RA" = NONE ]; then
        echo "S * 0 no-aarch64-runner" > "$work/a64.skip"
        arms=$(echo ",$arms," | sed 's/,a64,/,/; s/,native,/,/; s/^,//; s/,$//')
        log "SKIP a64 + native: no aarch64 CPU, FD_RUNNER_A64 or qemu-aarch64 here"
    else
        gen "$work/gen-a64" --simd asm --regs "$regs" --fnprof --nce-table
        closure "$work/gen-a64" "$work/cl-a64"
        has a64 && build_lifted a64 "$A64CC"
        if has native; then
            o=$work/cl-a64
            { echo '#include <stdint.h>'; printf 'const uint64_t main_fn_addrs[] = {'; awk '{printf "0x%sull,", $1}' "$o/addrs.txt"; echo '};'
              echo "const uint64_t main_fn_count = $(grep -c . "$o/addrs.txt");"; } > "$work/native_addrs.c"
            printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "nce_impl.h"\n' > "$work/nce_rt.c"
            $A64CC $CFLAGS -DDT_FNDIFF -DDT_NATIVE -DDT_TEXT_SIZE="${text}ull" $INC -I "$GL/include/guestlifter/rt/nce" -o "$work/native.exe" \
                "$HARN" "$work/nce_rt.c" "$GL/src/nce/nce_a64.S" "$work/native_addrs.c" "$work/gen-a64/main_nce.c" -lm
        fi
    fi
fi
log "built: $arms (aarch64 runner: ${RA:-native})"

# 3. run every arm on the same seeded cases
run() {   # run <arm>
    local exe=$work/$1.exe r=""
    case $1 in a64|native) r=$RA ;; esac
    if [ "$1" = row ]; then "$exe" "$work/resolved.tsv" "$cases" "$seed" > "$work/$1.out"
    # trace: the call events fold x0-x7, v0-v7 and sp, not x8 (DT_TRACEMASK, default 3feff here): x8 is a scratch
    # register for every callee in the specs (none returns a large struct), and a lifted callee need not write back a
    # dead scratch register (libc sinf/cosf -> scalbn, once PLT self-imports reach their definitions, 12-11)
    else DT_TRACEMASK=${DT_TRACEMASK:-3feff} FD_SPEC="$work/resolved.tsv" $r "$exe" "$work/image.bin" "$cases" "$seed" > "$work/$1.out"; fi
    cat "$work/skips.txt" >> "$work/$1.out"
}
for a in $(echo "$arms" | tr ',' ' '); do run "$a"; done
log "ran $cases case(s) per function in: $arms"

# 4. compare, must-enter, self-test, ratchet
: > "$work/results.txt"
cmp_pair() {   # cmp_pair <A> <B> <fields>
    has "$1" && has "$2" || return 0
    awk -v pair="$1~$2" -v fields="$3" -v floor="$cases" -f "$here/fd_cmp.awk" "$work/$1.out" "$work/$2.out" >> "$work/results.txt"
}
ALL="outcome ret heap chg stk img abi trace"
cmp_pair row native "outcome ret heap chg"
cmp_pair row x86 "outcome ret heap chg"
cmp_pair x86 native "$ALL"
cmp_pair a64 native "$ALL"
for a in x86 a64; do   # must-enter: every target entered in at least one case of the lifted arm
    has $a || continue
    awk -v arm=$a '$1 == "M" { split($4, h, "/"); if (h[1] == 0) printf "R %s must-enter:%s FAIL 0/%s not-entered:%s\n", $2, arm, h[2], $3;
                               else printf "R %s must-enter:%s PASS %s entered:%s\n", $2, arm, $4, $3 }' "$work/$a.out" >> "$work/results.txt"
done
if [ "$selftest" = 1 ] && has row; then   # the plant must be caught (the harness can fail)
    pl=$(awk '$4 ~ /cap:|len:|^jdec,jout|^thr,ics$|^opkt/ {print $1; exit}' "$work/resolved.tsv")   # (jdec: x1 = the output, one byte low; os ics / codec opkt: the object 4 bytes off)
    ref=native; has native || ref=x86
    if [ -n "$pl" ] && has $ref; then
        FD_PLANT=$pl "$work/row.exe" "$work/resolved.tsv" "$cases" "$seed" > "$work/row-plant.out"
        if awk -v pair="row-PLANT~$ref" -v fields="outcome ret heap chg" -v floor="$cases" -f "$here/fd_cmp.awk" "$work/row-plant.out" "$work/$ref.out" | grep -q "^R $pl .* FAIL "; then
            echo "R $pl selftest-plant PASS caught -" >> "$work/results.txt"
        else echo "R $pl selftest-plant FAIL not-caught -" >> "$work/results.txt"; fi
    else echo "R - selftest-plant SKIP 0/0 no-length-arg-or-reference" >> "$work/results.txt"; fi
fi
grep '^D ' "$work/results.txt" | head -20 >&2 || true
grep '^R ' "$work/results.txt" | sort > "$work/r.txt"
if [ -n "$ratchet" ]; then
    [ -f "$ratchet" ] || : > "$ratchet"
    rm -f "$work/ratchet.new"
    awk -v fam="$family" -v write="$rwrite" -v out="$work/ratchet.new" -f "$here/fd_ratchet.awk" "$ratchet" "$work/r.txt" > "$work/r2.txt"
    mv "$work/r2.txt" "$work/r.txt"
    if [ "$rwrite" = 1 ] && [ -f "$work/ratchet.new" ]; then sort -u "$work/ratchet.new" | grep -v '^#' > "$work/ratchet.body" || true
        { grep '^#' "$ratchet" || true; cat "$work/ratchet.body"; } > "$work/ratchet.tmp"; cp "$work/ratchet.tmp" "$ratchet"; fi
fi
cat "$work/r.txt"
p=$(grep -c ' PASS ' "$work/r.txt" || true); f=$(grep -c ' FAIL ' "$work/r.txt" || true)
s=$(grep -c ' SKIP ' "$work/r.txt" || true); k=$(grep -c ' KNOWN ' "$work/r.txt" || true)
log "family $family: PASS $p FAIL $f KNOWN $k SKIP $s (SKIP is never a pass) cases=$cases seed=$seed arms=$arms"
[ "$f" -gt 0 ] && exit 1
[ "$noskip" = 1 ] && [ "$s" -gt 0 ] && exit 1
exit 0
