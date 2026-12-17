#!/bin/sh
# tools/fp-bisect.sh <candidates> <check command> [<work dir>]: the smallest fp_exact_list that restores matching gameplay.
# <candidates>: one function per line (fp-hits.sh's exact list: the functions whose fix-ups changed a value, most changes
# first), lifted exact; every other function stays relaxed. <check command> gets one argument, an fp_exact_list file; it
# builds with fp_exact = relaxed + that list (e.g. make FP_EXACT=relaxed FP_EXACT_LIST=<file>), runs the deterministic span
# and exits 0 when the run matches the exact arm (frame-diff / position trace within the port's threshold), 1 when it
# does not, any other status = broken check (stops the bisection). Steps: check(all candidates) must pass, check(empty)
# must fail (else nothing to find); then ddmin (Zeller's delta debugging, complement steps) shrinks the set to one where
# removing any single function makes the check fail (1-minimal). Each step's list and verdict is logged in <work dir>
# (default ./fp-bisect.work); the result is <work dir>/minimal.list. Lists name game addresses: keep them local.
# SPDX-License-Identifier: MIT
set -u
cand=$1 check=$2 W=${3:-./fp-bisect.work}
mkdir -p "$W"; : > "$W/log"
grep -v '^\s*\(#\|$\)' "$cand" | awk '{print $1}' > "$W/set"
step=0
try() {  # try <list file>: 0 match, 1 no match; exits on a broken check
    step=$((step + 1)); cp "$1" "$W/step$step.list"
    sh -c "$check \"$W/step$step.list\"" > "$W/step$step.out" 2>&1; r=$?
    echo "step $step: $(wc -l < "$1") function(s) exact -> rc $r" | tee -a "$W/log"
    [ $r -le 1 ] || { echo "fp-bisect: check failed (rc $r), see $W/step$step.out" >&2; exit 3; }
    return $r
}
try "$W/set" || { echo "fp-bisect: the full candidate list does not restore matching gameplay: the difference is elsewhere (fused-vs-unfused or an uncounted path); bisect over all FP functions" | tee -a "$W/log"; exit 1; }
: > "$W/empty"
if try "$W/empty"; then echo "fp-bisect: relaxed with no exact list already matches: nothing to keep exact" | tee -a "$W/log"; cp "$W/empty" "$W/minimal.list"; exit 0; fi
n=2
while :; do
    len=$(wc -l < "$W/set"); [ "$len" -le 1 ] && break
    [ $n -gt "$len" ] && n=$len
    chunk=$(( (len + n - 1) / n )); reduced=0; i=0
    while [ $i -lt $n ]; do
        s=$((i * chunk + 1)); e=$(((i + 1) * chunk))
        awk -v s=$s -v e=$e 'NR < s || NR > e' "$W/set" > "$W/compl"   # the set without chunk i
        sed -n "${s},${e}p" "$W/set" > "$W/sub"
        if [ -s "$W/sub" ] && try "$W/sub"; then cp "$W/sub" "$W/set"; n=2; reduced=1; break; fi
        if [ -s "$W/compl" ] && try "$W/compl"; then cp "$W/compl" "$W/set"; [ $n -gt 2 ] && n=$((n - 1)); reduced=1; break; fi
        i=$((i + 1))
    done
    if [ $reduced = 0 ]; then [ $n -ge "$len" ] && break; n=$((n * 2)); fi
done
cp "$W/set" "$W/minimal.list"
echo "fp-bisect: minimal exact list $(wc -l < "$W/minimal.list") function(s) in $step check(s): $W/minimal.list" | tee -a "$W/log"
