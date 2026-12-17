#!/bin/bash
# gfx-host core-test coverage (clang source-based, no GPU): builds the CORE_TESTS binaries with coverage into
# build/cov, runs each, and writes build/cov/prof/report.txt (per file) and functions.txt (per function).
# ONLY="t_a t_b" (or t_a,t_b) builds and runs only those, keeping the other tests' profiles (the report covers every test
# binary present). REPORT=only skips the runs (the report from the profiles there); a box without llvm-profdata
# skips the report (run REPORT=only where the LLVM tools are). Exits non-zero when a test fails to build or run.
set -e
cd "$(dirname "$0")/.."
B=build/cov
COV="-fprofile-instr-generate -fcoverage-mapping -O0"
ALL=$(awk '/^CORE_TESTS :=/{f=1} f{sub(/^CORE_TESTS :=/,""); c=sub(/\\$/,""); printf "%s ", $0; if(!c) exit}' Makefile)
[ -n "$(echo $ALL)" ] || { echo "ERROR no CORE_TESTS"; exit 1; }
TESTS=${ONLY:-$ALL}; TESTS=${TESTS//,/ }   # (ONLY=a,b also: a list that survives a remote command line)
mkdir -p $B/prof
# the zstd-names check (Makefile) lists every defined global of zstd_dec.o: leave out clang's coverage records
printf '#!/bin/sh\nnm "$@" | grep -v " __covrec_\\| __profc_\\| __profd_\\| __llvm_"\n' > $B/nm-nocov && chmod +x $B/nm-nocov
fail=0
[ "$REPORT" = only ] && TESTS=""
for t in $TESTS; do
  [ "$t" = t_core_fsr3perm ] && continue   # (C++ against the FSR SDK: not gfx-host's own code)
  rm -f $B/prof/$t.*.profraw
  if ! make -s NXGLUE_TOOLCHAIN=system CC="clang $COV" CXX="clang++ $COV" NM=$PWD/$B/nm-nocov B=$B $B/test-core/$t > $B/prof/$t.build.log 2>&1; then
    echo "BUILDFAIL $t"; tail -5 $B/prof/$t.build.log; fail=1; continue; fi
  if LLVM_PROFILE_FILE=$PWD/$B/prof/$t.%p.profraw timeout 300 $B/test-core/$t > $B/prof/$t.run.log 2>&1; then
    echo "PASS $t"; else echo "TESTFAIL $t"; tail -3 $B/prof/$t.run.log; fail=1; fi
done
if ! command -v llvm-profdata >/dev/null || ! command -v llvm-cov >/dev/null; then echo "REPORT SKIPPED (no llvm-profdata / llvm-cov here)"; echo "COVDONE fail=$fail"; [ $fail = 0 ]; exit; fi
objs=""
for t in $ALL; do [ -x $B/test-core/$t ] && [ $t != t_core_fsr3perm ] && objs="$objs -object $B/test-core/$t"; done
llvm-profdata merge -sparse $B/prof/*.profraw -o $B/prof/all.profdata
set -- $objs; shift; first=$1; shift
IGN='tests/[^.]*\.(c|h|cpp|inc)$|third_party|/usr/|build/|shared/'
llvm-cov report $first "$@" -instr-profile=$B/prof/all.profdata -ignore-filename-regex="$IGN" > $B/prof/report.txt
SRCS=$(awk 'NR>2 && /\.c /{print $1}' $B/prof/report.txt)
llvm-cov report $first "$@" -instr-profile=$B/prof/all.profdata -show-functions $SRCS > $B/prof/functions.txt
tail -1 $B/prof/report.txt
echo "COVDONE fail=$fail"
[ $fail = 0 ]
