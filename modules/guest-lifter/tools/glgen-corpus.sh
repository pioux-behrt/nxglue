#!/bin/bash
# tools/glgen-corpus.sh BASE TIP WORK [MANIFEST...]: glgen against glgen. SPDX-License-Identifier: MIT
#
# The oracle of the generator is its own earlier output (owner 11-21, glgen rewrite step 1; gen.py is retired). BASE and
# TIP are two glgen binaries (e.g. main's and a branch's build, or a plain and a sanitizer build of the same tree). Each
# run hashes every output file (sha256) of BASE and of TIP; the run passes when the lists are equal. Generated C is
# deleted after hashing, so a module manifest that names a user's own dump leaves nothing game-derived in WORK.
#
#   fixtures    every tests/fixtures/[fdc]*.s in the forms below (the generator's options: mem, names, lazy/strict,
#               vlocal, ipa masks, preempt, ret-regs, small chunks, jobs). NSO from tests/fixtures/nso/<f>.nsofx when
#               committed, else tests/mknso.py (a developer tool, our own assembly). When tests/fixtures/nso/<f>.patches.tsv
#               and <f>.keep.txt exist, the --patches / --cold-keep forms run too.
#   jobs        TIP again with --jobs 8 on every fixture form and every module: the same files as TIP at --jobs 1
#               (output order is address order, never thread order: design 1.9).
#   MANIFEST    one module per line: TAG<TAB>MODULE<TAB>NSO<TAB>BASE-ADDRESS<TAB>glgen arguments (`~/` = $HOME; # comments).
#               Manifests name game files, so they stay local (never commit one; keep it in a local work folder outside the repo).
#
# WORK/times.tsv: tag, arm, rc, wall s, max RSS kB per run (/usr/bin/time when present). WORK/summary.txt: one line per
# run and the verdict. Exit 0 = every run identical, 1 = a difference or a failed run, 2 = usage.
# GLGEN_CORPUS_ONLY=modules|fixtures limits the run; GLGEN_CORPUS_NOJOBS=1 skips the jobs arm.
# GLGEN_CORPUS_DECISIONS=DIR: TIP also writes --decisions DIR/<tag>.json (and the jobs arm <tag>.j8.json, which must be
# the same bytes); with DIR/ref/<tag>.json present (an earlier frozen dump), the new dump must equal it. Local only.
set -u
[ $# -ge 3 ] || { sed -n 2,22p "$0"; exit 2; }
HERE=$(cd "$(dirname "$0")/.." && pwd)
A=$(readlink -f "$1") B=$(readlink -f "$2") W=$3; shift 3
[ -x "$A" ] && [ -x "$B" ] || { echo "glgen-corpus: BASE and TIP must be glgen binaries ($A, $B)"; exit 2; }
mkdir -p "$W"; W=$(cd "$W" && pwd); TIMES=$W/times.tsv; SUM=$W/summary.txt; : > "$TIMES"; : > "$SUM"
fail=0 n=0 FX=$HERE/tests/fixtures
say() { echo "$*" | tee -a "$SUM"; }

run1() {  # run1 TAG ARM BIN OUT NAME NSO BASEADDR args...: one generator run, its file list hashed into OUT.sha256
    local tag=$1 arm=$2 bin=$3 out=$4 name=$5 nso=$6 base=$7 rc t; shift 7
    rm -rf "$out"; mkdir -p "$(dirname "$out")"
    if [ -x /usr/bin/time ]; then /usr/bin/time -f "%e %M" -o "$out.time" "$bin" "$name" "$nso" "$base" "$out" "$@" > "$out.log" 2>&1 < /dev/null; rc=$?
        t=$(tail -1 "$out.time" | tr ' ' '\t')
    else "$bin" "$name" "$nso" "$base" "$out" "$@" > "$out.log" 2>&1 < /dev/null; rc=$?; t="-	-"; fi
    printf '%s\t%s\t%s\t%s\n' "$tag" "$arm" "$rc" "$t" >> "$TIMES"
    if [ -d "$out" ]; then (cd "$out" && find . -type f | LC_ALL=C sort | xargs -r sha256sum) > "$out.sha256"; rm -rf "$out"
    else : > "$out.sha256"; fi
    return $rc
}

pair() {  # pair TAG NAME NSO BASEADDR args...: BASE and TIP (and TIP --jobs 8) on one input
    local tag=$1 d=$W/runs/$1 ra rb rj; shift
    n=$((n + 1))
    run1 "$tag" base "$A" "$d/base" "$@"; ra=$?
    local dj= dj8= dn=${tag//\//_}
    [ -n "${GLGEN_CORPUS_DECISIONS:-}" ] && dj="--decisions $GLGEN_CORPUS_DECISIONS/$dn.json" dj8="--decisions $GLGEN_CORPUS_DECISIONS/$dn.j8.json"
    # shellcheck disable=SC2086
    run1 "$tag" tip "$B" "$d/tip" "$@" $dj; rb=$?
    if [ $ra != $rb ]; then say "$tag: DIFF rc base $ra tip $rb ($d/tip.log)"; tail -3 "$d/tip.log" | sed 's/^/    /' | tee -a "$SUM"; fail=1; return; fi
    if ! cmp -s "$d/base.sha256" "$d/tip.sha256"; then
        say "$tag: DIFF $(diff "$d/base.sha256" "$d/tip.sha256" | grep -c '^>') file(s) differ"
        diff "$d/base.sha256" "$d/tip.sha256" | head -6 | sed 's/^/    /' | tee -a "$SUM"; fail=1; return
    fi
    if [ "${GLGEN_CORPUS_NOJOBS:-0}" != 1 ]; then
        # shellcheck disable=SC2086
        run1 "$tag" tip-j8 "$B" "$d/tipj8" "$@" --jobs 8 $dj8; rj=$?
        if [ $rj != $rb ] || ! cmp -s "$d/tip.sha256" "$d/tipj8.sha256"; then say "$tag: DIFF --jobs 8 vs --jobs 1 (rc $rj)"; fail=1; return; fi
        if [ -n "$dj" ] && ! cmp -s "$GLGEN_CORPUS_DECISIONS/$dn.json" "$GLGEN_CORPUS_DECISIONS/$dn.j8.json"; then say "$tag: DIFF decisions --jobs 8 vs 1"; fail=1; return; fi
        [ -n "$dj" ] && rm -f "$GLGEN_CORPUS_DECISIONS/$dn.j8.json"
    fi
    if [ -n "$dj" ] && [ -f "$GLGEN_CORPUS_DECISIONS/ref/$dn.json" ] && ! cmp -s "$GLGEN_CORPUS_DECISIONS/ref/$dn.json" "$GLGEN_CORPUS_DECISIONS/$dn.json"; then
        say "$tag: DIFF decisions vs the frozen dump (ref/$dn.json)"; fail=1; return; fi
    say "$tag: ok ($(wc -l < "$d/tip.sha256") files, rc $rb$( [ "${GLGEN_CORPUS_NOJOBS:-0}" = 1 ] || echo ', jobs 8 =' ))"
}

FORMS=("x86-mem:--simd c" "a64-mem:--simd asm" "x86-mem-cold:--simd c --cold-lines 3000"
       "x86-mem-small-chunks:--simd c --chunk 3 --chunk-bytes 2000 --big-fn 1500"
       "x86-mem-nonames:--simd c --no-guest-syms" "x86-lazy:--simd c --regs lazy"
       "x86-lazy-vl:--simd c --regs lazy --vlocal --cold-lines 3000" "a64-lazy:--simd asm --regs lazy --cold-lines 3000"
       "x86-strict-vl:--simd c --regs strict --vlocal" "a64-strict:--simd asm --regs strict"
       "a64-lazy-vl:--simd asm --regs lazy --vlocal" "x86-lazy-vl-ipa:--simd c --regs lazy --vlocal --cold-lines 3000 --ipa-masks"
       "a64-lazy-ipa:--simd asm --regs lazy --ipa-masks" "x86-lazy-ipa-drop:--simd c --regs lazy --ipa-masks --ipa-masks-drop x1,v4,mw"
       "x86-lazy-edge-ret2:--simd c --regs lazy --vlocal --preempt loop_edge --ret-regs 2"
       "x86-lazy-ipa-limit:--simd c --regs lazy --vlocal --ipa-masks --limit 5"
       "x86-lazy-small-chunks:--simd c --regs lazy --chunk 3 --chunk-bytes 2000 --big-fn 1500")

if [ "${GLGEN_CORPUS_ONLY:-}" != modules ]; then
    mkdir -p "$W/nso"
    for f in "$FX"/[fdc]*.s; do
        x=$(basename "$f" .s) nso=$FX/nso/$x.nsofx
        if [ ! -f "$nso" ]; then
            nso=$W/nso/$x.nso
            python3 -c "import sys; sys.path.insert(0, '$HERE/tests'); import mknso; mknso.build('$f', '$nso')" \
                || { say "$x: FAIL (no tests/fixtures/nso/$x.nsofx and mknso.py failed)"; fail=1; continue; }
        fi
        forms=("${FORMS[@]}")
        P=$FX/nso/$x.patches.tsv K=$FX/nso/$x.keep.txt
        if [ -f "$P" ] && [ -f "$K" ]; then
            forms+=("x86-mem-patch:--simd c --patches $P" "x86-lazy-vl-patch:--simd c --regs lazy --vlocal --patches $P"
                    "a64-lazy-ipa-patch:--simd asm --regs lazy --ipa-masks --patches $P"
                    "x86-mem-keep:--simd c --cold-lines 4 --cold-keep $K"
                    "x86-lazy-vl-keep-patch:--simd c --regs lazy --vlocal --cold-lines 6 --cold-keep $K --patches $P"
                    "x86-mem-keep-nocold:--simd c --cold-keep $K")
        fi
        for cfg in "${forms[@]}"; do
            # shellcheck disable=SC2086
            pair "$x/${cfg%%:*}" main "$nso" 0x7000000000 ${cfg#*:}
        done
    done
fi
if [ "${GLGEN_CORPUS_ONLY:-}" != fixtures ]; then
    for m in "$@"; do
        [ -f "$m" ] || { say "manifest $m: FAIL (absent)"; fail=1; continue; }
        while IFS=$'\t' read -r tag name nso base args; do
            case $tag in ''|'#'*) continue ;; esac
            nso=${nso/#\~/$HOME}; args=${args//\~\//$HOME/}
            [ -f "$nso" ] || { say "$tag: FAIL (input $nso absent)"; fail=1; continue; }
            # shellcheck disable=SC2086
            pair "$tag" "$name" "$nso" "$base" $args
        done < "$m"
    done
fi
say "glgen-corpus: $( [ $fail = 0 ] && echo PASS || echo FAIL ) ($n runs; base $A; tip $B; times $TIMES)"
exit $fail
