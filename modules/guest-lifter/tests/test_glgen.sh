#!/bin/sh
# tests/test_glgen.sh GLGEN [--bless]: the generator tests on glgen itself, no Python (glgen rewrite step 2).
# SPDX-License-Identifier: MIT. Inputs are our own assembly fixtures, committed as NSOs (tests/fixtures/nso/, built once
# by tests/mknso.py: no game bytes). Parts (each prints its lines and a count):
#   golden    every tests/fixtures/f*.s in 4 configs: the whole output folder equals tests/golden/<fixture>/<config>/
#             byte for byte; each chunk compiles (clang -fsyntax-only, the config's target) when clang is here.
#             --bless rewrites the goldens from GLGEN (an intended generated-C change re-blesses them in the same commit).
#   preempt   --preempt loop_edge on x86-lazy-vl / a64-lazy: only each back-edge barrier becomes LOOP_EDGE(), plus
#             preempt.txt = loop_edge; at least one site.
#   lean      --preempt lean: the .c files are the golden minus FN_ENTER_L lines only, at least one dropped.
#   patchgoto a data patch (--patches TSV) that jumps inside its own function gets its label (x86-mem, x86-lazy-vl,
#             a64-lazy; the result compiles); a target outside the function stops the generator.
#   hlekeep   --hle twice = once, --hle-keep adds exactly hle_d07_hook_target__lifted (baseline form, compiles) and
#             nothing else, --hle-keep twice joins the lists (an empty one + the name = the name alone),
#             --prune / --prune-keep change nothing (reserved); regs mem + lazy.
#   libsig    --libsig-names TSV names two unnamed functions <lib>_<name> + comment, skips low rows; nothing else changes.
#   coldsplit --cold-lines 4 --cold-split 4 on every fixture: pieces counted in cold.txt, each output compiles;
#             --cold-split 0 = the golden.
#   asmflags  fixture f14: the asm batch NZCV temp is x8 where the 8th operand is on x16, x16 otherwise, in the struct form
#             (--simd asm) and the register-local form (a64-lazy); both outputs compile (clang -c) for aarch64.
# Exit 1 on any failure.
set -u
G=$(readlink -f "${1:?usage: test_glgen.sh GLGEN [--bless]}"); BLESS=${2:-}
here=$(cd "$(dirname "$0")/.." && pwd); FX=$here/tests/fixtures; NSO=$FX/nso; GOLD=$here/tests/golden
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
fails=0 B=0x7000000000
CC=$(command -v clang || true)
fail() { echo "test_glgen: FAIL $*"; fails=$((fails + 1)); }
cfg_args() {
    case $1 in
    x86-lazy-vl) echo "--simd c --regs lazy --vlocal --cold-lines 3000" ;;
    a64-lazy) echo "--simd asm --regs lazy --cold-lines 3000" ;;
    x86-mem) echo "--simd c" ;;
    x86-lazy-vl-ipa) echo "--simd c --regs lazy --vlocal --cold-lines 3000 --ipa-masks" ;;
    esac
}
cfg_target() { case $1 in a64-*) echo --target=aarch64-linux-gnu ;; *) echo --target=x86_64-linux-gnu ;; esac; }
gen() {  # gen NSO OUT args...: run glgen, stderr to OUT.err; rc
    gn=$1 go=$2; shift 2
    "$G" main "$gn" $B "$go" "$@" > "$go.err" 2>&1 < /dev/null
}
syntax() {  # syntax TARGET FILE...
    [ -n "$CC" ] || return 0
    tg=$1; shift
    "$CC" -fsyntax-only -O1 -fno-strict-aliasing -Wno-return-type -Wno-unused-label -I "$here/include/guestlifter" $tg "$@" 2> "$t/cc.err" \
        || { head -c 2000 "$t/cc.err"; return 1; }
}

# ---------------------------------------------------------------- golden
n=0 gfail=0
for s in "$FX"/f*.s; do
    x=$(basename "$s" .s)
    [ -f "$NSO/$x.nsofx" ] || { fail "golden $x: no $NSO/$x.nsofx"; continue; }
    for cfg in x86-lazy-vl a64-lazy x86-mem x86-lazy-vl-ipa; do
        o=$t/g/$x/$cfg; mkdir -p "$t/g/$x"; n=$((n + 1))
        # shellcheck disable=SC2046
        gen "$NSO/$x.nsofx" "$o" $(cfg_args $cfg) || { fail "golden $x $cfg: glgen rc $? ($(tail -1 "$o.err"))"; gfail=1; continue; }
        if [ "$BLESS" = --bless ]; then rm -rf "$GOLD/$x/$cfg"; mkdir -p "$GOLD/$x"; cp -r "$o" "$GOLD/$x/$cfg"; st=blessed
        elif diff -r "$GOLD/$x/$cfg" "$o" > "$t/d.txt" 2>&1; then st=ok
        else st=DIFF; head -20 "$t/d.txt"; gfail=1; fails=$((fails + 1)); fi
        # shellcheck disable=SC2046
        syntax "$(cfg_target $cfg)" "$o"/*.c || { st="$st COMPILE-FAIL"; fails=$((fails + 1)); gfail=1; }
        printf 'test_glgen: golden %-20s %-16s %s\n' "$x" "$cfg" "$st"
    done
done
echo "test_glgen: golden $n fixture runs$( [ $gfail = 0 ] && echo ', all ok' || echo ', FAILURES')$( [ -n "$CC" ] || echo ' (no clang: compile check skipped)')"

# ---------------------------------------------------------------- preempt
sites=0
for s in "$FX"/f*.s; do
    x=$(basename "$s" .s)
    for cfg in x86-lazy-vl a64-lazy; do
        o=$t/p/$x/$cfg; mkdir -p "$t/p/$x"
        # shellcheck disable=SC2046
        gen "$NSO/$x.nsofx" "$o" $(cfg_args $cfg) --preempt loop_edge || { fail "preempt $x $cfg: glgen rc"; continue; }
        bad=
        [ "$(cat "$o/preempt.txt" 2>/dev/null)" = loop_edge ] || bad="$bad preempt.txt"
        [ ! -e "$GOLD/$x/$cfg/preempt.txt" ] || bad="$bad golden-has-preempt.txt"
        for f in $( (ls "$GOLD/$x/$cfg"; ls "$o") | sort -u); do
            [ "$f" = preempt.txt ] && continue
            [ -f "$GOLD/$x/$cfg/$f" ] && [ -f "$o/$f" ] || { bad="$bad $f"; continue; }
            case $f in
            *.c) sites=$((sites + $(grep -o '{ LOOP_EDGE(); goto L_' "$o/$f" | wc -l)))
                 sed 's/{ __asm__ volatile("" ::: "memory"); goto L_/{ LOOP_EDGE(); goto L_/g' "$GOLD/$x/$cfg/$f" | cmp -s - "$o/$f" || bad="$bad $f" ;;
            *) cmp -s "$GOLD/$x/$cfg/$f" "$o/$f" || bad="$bad $f" ;;
            esac
        done
        [ -z "$bad" ] || fail "preempt $x $cfg: DIFF$bad"
    done
done
[ $sites -gt 0 ] || fail "preempt: no LOOP_EDGE site in any fixture"
echo "test_glgen: preempt $sites LOOP_EDGE site(s)"

# ---------------------------------------------------------------- preempt lean (12-02): the .c files are the golden minus some
# FN_ENTER_L lines (functions that call and do not leave by a jump), nothing else; preempt.txt = lean; at least one dropped.
dropped=0
for s in "$FX"/f*.s; do
    x=$(basename "$s" .s)
    for cfg in x86-lazy-vl a64-lazy; do
        o=$t/pl/$x/$cfg; mkdir -p "$t/pl/$x"
        # shellcheck disable=SC2046
        gen "$NSO/$x.nsofx" "$o" $(cfg_args $cfg) --preempt lean || { fail "preempt lean $x $cfg: glgen rc"; continue; }
        bad=
        [ "$(cat "$o/preempt.txt" 2>/dev/null)" = lean ] || bad="$bad preempt.txt"
        for f in $( (cd "$GOLD/$x/$cfg" && ls ./*.c; cd "$o" && ls ./*.c) 2>/dev/null | sort -u); do
            [ -f "$GOLD/$x/$cfg/$f" ] && [ -f "$o/$f" ] || { bad="$bad $f"; continue; }
            grep -v '^    FN_ENTER_L(' "$o/$f" > "$t/pl.c"; grep -v '^    FN_ENTER_L(' "$GOLD/$x/$cfg/$f" | cmp -s - "$t/pl.c" || bad="$bad $f"
            dropped=$((dropped + $(grep -c '^    FN_ENTER_L(' "$GOLD/$x/$cfg/$f") - $(grep -c '^    FN_ENTER_L(' "$o/$f")))
        done
        [ -z "$bad" ] || fail "preempt lean $x $cfg: DIFF$bad"
    done
done
[ $dropped -gt 0 ] || fail "preempt lean: no entry check dropped in any fixture"
echo "test_glgen: preempt lean $dropped entry check(s) dropped"

# ---------------------------------------------------------------- patch goto (fixture f02_calls: caller 0x7000000018..30;
# the patch replaces `mov x29, sp` at 0x700000001c with a jump over the first `bl leaf` to the second, 0x7000000024)
gen "$NSO/f02_calls.nsofx" "$t/probe" --simd c || fail "patchgoto: probe rc"
build=$(sed -n 's/.*main: build \([0-9a-f]\{16\}\).*/\1/p' "$t/probe.err" | head -1)
[ -n "$build" ] || fail "patchgoto: no build id in the probe's stderr"
printf '# test\n%s\t0x700000001c\t0x910003fd\t{ c->x[29] = c->sp; goto L_7000000024; }\n' "$build" > "$t/in.tsv"
printf '# test\n%s\t0x700000001c\t0x910003fd\t{ c->x[29] = c->sp; goto L_7000000030; }\n' "$build" > "$t/out.tsv"
for cfg in x86-mem x86-lazy-vl a64-lazy; do
    o=$t/pg-$cfg bad=
    # shellcheck disable=SC2046
    if gen "$NSO/f02_calls.nsofx" "$o" $(cfg_args $cfg) --patches "$t/in.tsv"; then
        grep -qF 'L_7000000024:;' "$o/main_000.c" || bad="$bad no-label"
        [ "$(grep -oF 'goto L_7000000024;' "$o/main_000.c" | wc -l)" = 1 ] || bad="$bad patch-not-once"
        syntax "$(cfg_target $cfg)" "$o/main_000.c" || bad="$bad compile"
    else bad="$bad gen-rc"; fi
    # shellcheck disable=SC2046
    if gen "$NSO/f02_calls.nsofx" "$t/pgo-$cfg" $(cfg_args $cfg) --patches "$t/out.tsv" || ! grep -q 'is outside its function' "$t/pgo-$cfg.err"; then
        bad="$bad outside-target-accepted"; fi
    [ -z "$bad" ] && echo "test_glgen: patchgoto $cfg ok" || fail "patchgoto $cfg:$bad"
done

# ---------------------------------------------------------------- hle keep (fixture d07_hle: one exported function)
hook=$here/tests/difftest/hle_hook.txt
printf '# sdkbind list (test)\nd07_hook_target\nnot_in_this_module\n' > "$t/hle-main.txt"; : > "$t/none.txt"
noproto() { grep -v -E '^void f_[A-Za-z0-9_]+\(Cpu \*c\);$' "$1"; }
for regs in mem lazy; do
    d=$t/h-$regs; a="--simd c --regs $regs"
    # shellcheck disable=SC2086
    { gen "$NSO/d07_hle.nsofx" "$d-one" $a --hle "$hook" && gen "$NSO/d07_hle.nsofx" "$d-two" $a --hle "$hook" --hle "$t/hle-main.txt" &&
      gen "$NSO/d07_hle.nsofx" "$d-keep" $a --hle "$hook" --hle "$t/hle-main.txt" --hle-keep "$t/hle-main.txt" &&
      gen "$NSO/d07_hle.nsofx" "$d-keep2" $a --hle "$hook" --hle "$t/hle-main.txt" --hle-keep "$t/none.txt" --hle-keep "$t/hle-main.txt" &&
      gen "$NSO/d07_hle.nsofx" "$d-prune" $a --hle "$hook" --prune "$t/none.txt" --prune-keep "$t/none.txt"; } || { fail "hlekeep $regs: glgen rc"; continue; }
    diff -r "$d-one" "$d-two" > /dev/null || fail "hlekeep $regs: --hle twice differs from once"
    diff -r "$d-one" "$d-prune" > /dev/null || fail "hlekeep $regs: --prune changed the output"
    diff -r "$d-keep" "$d-keep2" > /dev/null || fail "hlekeep $regs: --hle-keep twice (empty + the name) differs from the name alone"
    grep -q '1 bound function(s) keep their lifted body' "$d-keep.err" || fail "hlekeep $regs: --hle-keep message missing"
    [ "$(ls "$d-one")" = "$(ls "$d-keep")" ] || fail "hlekeep $regs: --hle-keep changed the file set"
    changed=0
    for f in $(ls "$d-one"); do
        cmp -s "$d-one/$f" "$d-keep/$f" && continue
        changed=1
        grep -qx 'void hle_d07_hook_target__lifted(Cpu \*c) {' "$d-keep/$f" || { fail "hlekeep $regs: $f: no hle_d07_hook_target__lifted"; continue; }
        awk '/^void hle_d07_hook_target__lifted\(Cpu \*c\) \{$/ {skip=1; next} skip && /^}$/ {skip=0; next} !skip' "$d-keep/$f" > "$t/rest"
        awk '/^void hle_d07_hook_target__lifted\(Cpu \*c\) \{$/ {on=1} on {print} on && /^}$/ {exit}' "$d-keep/$f" > "$t/twin"
        noproto "$t/rest" > "$t/rest.np"; noproto "$d-one/$f" > "$t/one.np"
        cmp -s "$t/rest.np" "$t/one.np" || fail "hlekeep $regs: $f: --hle-keep changed more than the twin"
        grep -q 'FN_ENTER(' "$t/twin" || fail "hlekeep $regs: $f: the twin is not the baseline form"
        if [ -n "$CC" ]; then
            { printf '#include "cpu.h"\nvoid hle_d07_hook_target(Cpu *c) { (void)c; }\n'; cat "$d-keep/$f"; } > "$t/keep.c"
            "$CC" -fsyntax-only -w --target=x86_64-linux-gnu -I "$here/include/guestlifter" -I "$d-keep" "$t/keep.c" > "$t/cc.err" 2>&1 \
                || { fail "hlekeep $regs: the kept output does not compile"; head -c 2000 "$t/cc.err"; }
        fi
    done
    [ $changed = 1 ] || fail "hlekeep $regs: --hle-keep wrote nothing"
done
echo "test_glgen: hlekeep regs mem + lazy done"

# ---------------------------------------------------------------- libsig names (fixture f02_calls: --libsig-names TSV)
# A TSV row (addr relative to the module base, lib, version, name, method, confidence, evidence) names an unnamed
# function <lib>_<name> (a name that already starts with lib is kept) and adds its comment; low-confidence rows and the
# header are skipped. Apart from those names, the comment lines and guest_syms.tsv, the output equals the run without it.
ls_norm() { sed -E -e '/^\/\* zlib 1\.2\.13: [a-z_0-9]+ \(libsig [a-z]+, (high|med)\) \*\/$/d' -e 's/\bf_[A-Za-z0-9_]+__([0-9a-f]+)\b/f_\1/g' "$1"; }
fa=$(sed -n '/fn_addrs\[\] = {/,/};/p' "$t/probe/main_table.c" | grep -o '0x[0-9a-fA-F]*' | head -2)
f0=$(echo "$fa" | sed -n 1p) f1=$(echo "$fa" | sed -n 2p)
if [ -z "$f1" ]; then fail "libsig: fewer than 2 functions in the probe table"; else
    r0=$(printf '%x' $((f0 - B))) r1=$(printf '%x' $((f1 - B)))
    printf 'addr\tlib\tversion\tname\tmethod\tconfidence\tevidence\n%s\tzlib\t1.2.13\tinflate\tstring\thigh\tanchors 3\n%s\tzlib\t1.2.13\tzlib_crc32\ttable\tmed\t-\n%s\tzlib\t1.2.13\tlowconf\tstring\tlow\t-\nzz\tzlib\t1.2.13\tbadaddr\tstring\thigh\t-\n' \
        "$r1" "0x$r0" "$r0" > "$t/ls.tsv"
    for cfg in x86-mem a64-lazy; do
        a=$t/ls-$cfg-off b=$t/ls-$cfg-on
        # shellcheck disable=SC2046
        { gen "$NSO/f02_calls.nsofx" "$a" $(cfg_args $cfg) && gen "$NSO/f02_calls.nsofx" "$b" $(cfg_args $cfg) --libsig-names "$t/ls.tsv"; } \
            || { fail "libsig $cfg: glgen rc"; continue; }
        n1=f_zlib_inflate__${f1#0x} n0=f_zlib_crc32__${f0#0x}
        grep -qw "$n1" "$b"/main_*.c || fail "libsig $cfg: no $n1"
        grep -qw "$n0" "$b"/main_*.c || fail "libsig $cfg: no $n0 (a name that starts with its lib keeps it)"
        grep -q 'zlib_zlib_crc32\|lowconf\|badaddr' "$b"/main_*.c && fail "libsig $cfg: a skipped row named a function"
        grep -qxF '/* zlib 1.2.13: inflate (libsig string, high) */' "$b"/main_0*.c || fail "libsig $cfg: comment line missing"
        grep -q -- '--libsig-names: 2 named, 0 skipped' "$b.err" || fail "libsig $cfg: stderr count line"
        [ "$(grep -c '	libsig$' "$b/main_guest_syms.tsv")" = 2 ] || fail "libsig $cfg: guest_syms.tsv libsig rows"
        [ "$(ls "$a")" = "$(ls "$b")" ] || fail "libsig $cfg: the file set changed"
        for f in $(ls "$a"); do
            [ "$f" = main_guest_syms.tsv ] && continue
            ls_norm "$a/$f" > "$t/ls.a"; ls_norm "$b/$f" > "$t/ls.b"
            cmp -s "$t/ls.a" "$t/ls.b" || fail "libsig $cfg: $f differs beyond names and comments"
        done
        # shellcheck disable=SC2046
        syntax $(cfg_target $cfg) "$b"/main_0*.c || fail "libsig $cfg: the named output does not compile"
    done
    gen "$NSO/f02_calls.nsofx" "$t/ls-missing" --simd c --libsig-names "$t/none.tsv" && fail "libsig: a missing TSV did not stop glgen"
fi
echo "test_glgen: libsig x86-mem + a64-lazy done"

# --census (S0 item 6): the census report of the relaxation keys; the lifted output must not change with it
if gen "$NSO/f06_excl.nsofx" "$t/cs0" --simd c && gen "$NSO/f06_excl.nsofx" "$t/cs1" --simd c --census "$t/cs1.tsv"; then
    for f in $(ls "$t/cs0"); do cmp -s "$t/cs0/$f" "$t/cs1/$f" || fail "census: $f changed with --census"; done
    tl=$(grep '^#total' "$t/cs1.tsv")
    [ "$(echo "$tl" | cut -f7)" -gt 0 ] && [ "$(echo "$tl" | cut -f8)" -gt 0 ] || fail "census: f06_excl: no exclusives counted ($tl)"
    grep -q '^#functions' "$t/cs1.tsv" && grep -q '^#unwind_imports' "$t/cs1.tsv" || fail "census: f06_excl: summary rows missing"
else
    fail "census: f06_excl did not generate ($(tail -1 "$t/cs1.err"))"
fi
if gen "$NSO/f08_sys_misc.nsofx" "$t/cs2" --simd c --census "$t/cs2.tsv"; then
    tl=$(grep '^#total' "$t/cs2.tsv")
    [ $(( $(echo "$tl" | cut -f5) + $(echo "$tl" | cut -f6) )) -gt 0 ] || fail "census: f08_sys_misc: no fpcr site counted ($tl)"
else
    fail "census: f08_sys_misc did not generate ($(tail -1 "$t/cs2.err"))"
fi
if gen "$NSO/f02_calls.nsofx" "$t/cs3" --simd c --census "$t/cs3.tsv"; then
    [ "$(grep '^#total' "$t/cs3.tsv" | cut -f2)" = 0 ] || fail "census: f02_calls: frame saves of x30 counted as LR reads"
else
    fail "census: f02_calls did not generate ($(tail -1 "$t/cs3.err"))"
fi
for fx in d05_masks; do  # an LR-reader fixture of difftest.py LR_READERS (d09_callpath has no committed NSO): the census must see it
    if gen "$NSO/$fx.nsofx" "$t/cs-$fx" --simd c --census "$t/cs-$fx.tsv"; then
        [ "$(grep '^#total' "$t/cs-$fx.tsv" | cut -f2)" -gt 0 ] || fail "census: $fx: its LR read as data not counted"
    else
        fail "census: $fx did not generate ($(tail -1 "$t/cs-$fx.err"))"
    fi
done
echo "test_glgen: census done"


# ---------------------------------------------------------------- coldsplit (tu-mem-cap): --cold-lines 4 --cold-split 4
# marks and cuts nearly every function (pieces join through c->pc + musttail); cold.txt counts the pieces; each output
# compiles. --cold-split 0 equals no --cold-split. Behaviour: difftest arms *-coldsplit (make test).
pieces=0
for s in "$FX"/f*.s "$FX"/d*.s; do
    x=$(basename "$s" .s)
    [ -f "$NSO/$x.nsofx" ] || continue
    for cfg in x86-lazy-vl a64-lazy; do
        o=$t/csp/$x/$cfg; mkdir -p "$t/csp/$x"
        a=$(cfg_args $cfg | sed 's/--cold-lines 3000/--cold-lines 4/')
        # shellcheck disable=SC2086
        gen "$NSO/$x.nsofx" "$o" $a --cold-split 4 || { fail "coldsplit $x $cfg: glgen rc ($(tail -1 "$o.err"))"; continue; }
        np=$(sed -n 's/.* split 4 functions [0-9]* pieces \([0-9]*\)$/\1/p' "$o/cold.txt")
        [ -n "$np" ] || { fail "coldsplit $x $cfg: cold.txt has no split count ($(cat "$o/cold.txt"))"; continue; }
        pieces=$((pieces + np))
        if [ "$np" -gt 0 ]; then
            grep -q '__p2(Cpu \*c) {$' "$o"/main_0*.c || fail "coldsplit $x $cfg: pieces counted, no __p2 function"
            # shellcheck disable=SC2046
            syntax "$(cfg_target $cfg)" "$o"/main_0*.c || fail "coldsplit $x $cfg: split output does not compile"
        fi
    done
done
[ $pieces -gt 20 ] || fail "coldsplit: only $pieces piece(s) over all fixtures"
# shellcheck disable=SC2046
gen "$NSO/f09_cold_giant.nsofx" "$t/csz" $(cfg_args a64-lazy) --cold-split 0 && diff -r "$GOLD/f09_cold_giant/a64-lazy" "$t/csz" > /dev/null ||
    fail "coldsplit: --cold-split 0 changed the output"
echo "test_glgen: coldsplit $pieces piece(s)"
# --cuts stable (stable-chunk-cuts): same functions in the same order as size cuts, whatever the chunk bounds; repeatable
cuts_body() { for f in $(ls "$1" | grep '_[0-9][0-9][0-9]\.c$' | sort); do grep -v -E '^(#include|#define|#ifdef|#endif|#pragma|(__attribute__\(\(optnone, noinline\)\) )?void [A-Za-z0-9_]+\(Cpu \*c\);$)' "$1/$f"; done; }
ncuts=0
for x in f01_int_flags f02_calls f04_jumptable f09_cold_giant; do
    for cb in 3000 12000; do
        # shellcheck disable=SC2046
        gen "$NSO/$x.nsofx" "$t/cs-a" $(cfg_args a64-lazy) --chunk-bytes $cb --cuts size && gen "$NSO/$x.nsofx" "$t/cs-b" $(cfg_args a64-lazy) --chunk-bytes $cb --cuts stable &&
            gen "$NSO/$x.nsofx" "$t/cs-c" $(cfg_args a64-lazy) --chunk-bytes $cb --cuts stable || { fail "cuts $x $cb: generator rc"; continue; }
        [ "$(cuts_body "$t/cs-a" | sha256sum)" = "$(cuts_body "$t/cs-b" | sha256sum)" ] || fail "cuts $x $cb: stable cuts changed the function text"
        diff -r "$t/cs-b" "$t/cs-c" > /dev/null || fail "cuts $x $cb: stable cuts not repeatable"
        ncuts=$((ncuts + 1))
        rm -rf "$t/cs-a" "$t/cs-b" "$t/cs-c"
    done
done
gen "$NSO/f01_int_flags.nsofx" "$t/cs-bad" --cuts bogus && fail "cuts: a bad --cuts value was accepted"
echo "test_glgen: cuts $ncuts case(s)"

# ---------------------------------------------------------------- asmflags (glgen-flags-reg): fixture f14 holds asm batches
# with 7, 8 and 9 operands plus fccmp/fcsel. In both batch forms (struct: --simd asm, regs mem; register-local: a64-lazy)
# the NZCV temp is x8 where the 8th operand is on x16 (batch8, batch9) and x16 in batch7; each output compiles (aarch64).
af=0
for cfg in a64-mem a64-lazy; do
    o=$t/af/$cfg; mkdir -p "$t/af"
    case $cfg in a64-mem) a="--simd asm" ;; *) a=$(cfg_args a64-lazy) ;; esac
    # shellcheck disable=SC2086
    gen "$NSO/f14_asm_flags_x16.nsofx" "$o" $a || { fail "asmflags $cfg: glgen rc ($(tail -1 "$o.err"))"; continue; }
    for fn in 0x7000000010:x16 0x700000003c:x8 0x700000006c:x8; do
        at=${fn%%:*} want=${fn##*:}
        b=$(awk -v f="f_${at#0x}(" 'index($0, f) && /\{$/ {on = 1} on && /__asm__ volatile\("/ {print; exit}' "$o"/main_0*.c)
        [ -n "$b" ] || { fail "asmflags $cfg $at: no asm batch"; continue; }
        case $cfg in
        a64-mem) printf "%s\n" "$b" | grep -q "ldr $want, \[%0, #272\]\\\\n\\\\tmsr nzcv, $want" && printf "%s\n" "$b" | grep -q "mrs $want, nzcv\\\\n\\\\tstr $want, \[%0, #272\]" ;;
        *) printf "%s\n" "$b" | grep -q "fl __asm__(\"$want\")" && printf "%s\n" "$b" | grep -q "mrs $want, nzcv" ;;
        esac || { fail "asmflags $cfg $at: NZCV temp is not $want"; continue; }
        if [ "$want" = x8 ]; then
            printf "%s\n" "$b" | grep -q 'nzcv, x16\|x16, nzcv\|fl __asm__("x16")' && { fail "asmflags $cfg $at: flags still on x16"; continue; }
        fi
        af=$((af + 1))
    done
    # (a full compile: clang checks asm register bindings in code generation, -fsyntax-only does not see two outputs on x16)
    for c in "$o"/*.c; do
        [ -z "$CC" ] || "$CC" -c -o /dev/null -O1 -fno-strict-aliasing -Wno-return-type -Wno-unused-label -I "$here/include/guestlifter" \
            --target=aarch64-linux-gnu "$c" 2> "$t/cc.err" || { head -c 600 "$t/cc.err"; fail "asmflags $cfg: $(basename "$c") does not compile"; }
    done
done
[ $af = 6 ] || fail "asmflags: $af of 6 batches checked"
echo "test_glgen: asmflags $af batch(es)"
echo "test_glgen: $( [ $fails = 0 ] && echo ok || echo "FAIL ($fails failure(s))") (glgen $G)"
[ $fails = 0 ]
