#!/bin/sh
# tests/sampler/test_sampler.sh: the sampling profiler (rt/sampler_impl.h): unit checks, then a live run in timer mode
# (works everywhere) and in perf mode (hardware cycles: skipped, with the reason, where perf events are blocked).
# "quick" (make check, the gate's G0): header, unit and the periodic-report leg only (~3 s). The knobs are GL_PROF_SAMPLE*.
# Usage: sh tests/sampler/test_sampler.sh [cc|quick [cc]]   SPDX-License-Identifier: MIT
set -e
cd "$(dirname "$0")"
quick=
if [ "${1:-}" = quick ]; then quick=1; shift; fi
CC=${1:-${CC:-cc}}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -fPIE -pie -Istub -o "$out/t_sampler" t_sampler.c -lpthread -ldl -lrt
# the runtime file of a port need not define _GNU_SOURCE: the header must compile without it
for std in default gnu11; do
    printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "../../include/guestlifter/rt/sampler_impl.h"\nvoid t(void);\nvoid t(void) { gl_samp_thread_on(); gl_samp_thread_off(); gl_samp_frame(0); }\n' > "$out/plain.c"
    $CC $([ $std = default ] || echo -std=$std) -Wall -Wextra -Werror -Istub -I. -fsyntax-only "$out/plain.c" || { echo "test_sampler: FAIL header without _GNU_SOURCE (-std=$std)"; exit 1; }
done
echo "test_sampler: ok header without _GNU_SOURCE (default std, gnu11)"
"$out/t_sampler" unit
# periodic report: the game is killed (no exit report); the report written every second must be there, whole, and name the guest functions
rm -f "$out"/kill.txt*
GL_PROF_SAMPLE=1 GL_PROF_SAMPLE_MODE=timer GL_PROF_SAMPLE_EVERY=1 GL_PROF_SAMPLE_OUT="$out/kill.txt" "$out/t_sampler" kill 2>/dev/null || {
    echo "test_sampler: FAIL periodic leg: no sampler in the killed run"; exit 1; }
for f in kill.txt kill.txt.raw; do [ -s "$out/$f" ] || { echo "test_sampler: FAIL periodic report: $f missing after the kill"; exit 1; }; done
ls "$out" | grep -q '\.tmp$' && { echo "test_sampler: FAIL periodic report: a .tmp file is left (not renamed)"; exit 1; }
grep -q 'periodic' "$out/kill.txt" && grep -q 'f_7100001000' "$out/kill.txt" && grep -q 'f_7100002000' "$out/kill.txt" || {
    echo "test_sampler: FAIL periodic report does not name both guest functions:"; head -5 "$out/kill.txt"; exit 1; }
echo "test_sampler: ok periodic report survives a kill ($(grep -c . "$out/kill.txt") lines)"
[ -z "$quick" ] || exit 0
GL_PROF_SAMPLE=1 GL_PROF_SAMPLE_MODE=timer GL_PROF_SAMPLE_OUT="$out/timer.txt" "$out/t_sampler" live
rc=0
GL_PROF_SAMPLE=1 GL_PROF_SAMPLE_MODE=perf GL_PROF_SAMPLE_OUT="$out/perf.txt" "$out/t_sampler" live || rc=$?
if [ $rc = 2 ]; then
    echo "test_sampler: perf leg SKIP (perf events blocked here: perf_event_paranoid=$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null || echo ?))"
elif [ $rc != 0 ]; then
    echo "test_sampler: FAIL perf leg rc=$rc"; exit 1
fi
echo "test_sampler: ok"
