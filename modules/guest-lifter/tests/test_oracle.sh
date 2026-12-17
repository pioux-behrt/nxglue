#!/bin/sh
# tests/test_oracle.sh <py>: the behaviour oracle's own check (tools/oracle, docs/oracle.md). SPDX-License-Identifier: MIT
# A vs A must pass and tests/oracle/broken_gen.sh must fail, on the decisions layer (every fixture, three option sets)
# and on a small difftest (x86 struct + lazy-vl arms); A32 functions A vs A and vs the broken generator (difftest32.py);
# per instruction (insn: glgen lift-one A vs A, and vs tests/oracle/broken_lift_one.py), a64 and a32.
# Every layer runs under the no-Python guard (tests/oracle/nopy/sitecustomize.py, GL_NOPY_GUARD=1): a layer that
# starts or imports the Python generator or lifter (guestlifter/*.py, tools/lift_one.py) exits 97 and fails here.
# The whole-module layer needs game files: tools/oracle selftest.
PY=${1:-python3}
cd "$(dirname "$0")/.." || exit 2
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
fail=0
make -s build/glgen-cpp || { echo "test_oracle: FAIL build/glgen-cpp does not build"; exit 1; }
PYTHONPATH="$(pwd)/tests/oracle/nopy${PYTHONPATH:+:$PYTHONPATH}"; GL_NOPY_GUARD=1; export PYTHONPATH GL_NOPY_GUARD
# the guard itself, on a decoy module in a guestlifter folder (imported through PYTHONPATH: never a real generator,
# and no generator path on a command line, which the build slot's own watchdog would stop)
mkdir -p "$T/guestlifter"; echo 'X = 1' > "$T/guestlifter/gl_decoy.py"
PYTHONPATH="$PYTHONPATH:$T/guestlifter" $PY -c 'import gl_decoy' > "$T/g" 2>&1; rc=$?
if [ $rc = 97 ] && grep -q GL_NOPY_GUARD "$T/g"; then echo "test_oracle: ok (the no-Python guard stops a guestlifter import)"
else echo "test_oracle: FAIL the no-Python guard did not stop a guestlifter import (rc $rc)"; tail -5 "$T/g"; fail=1; fi
run() { want=$1; shift; "$@" > "$T/out" 2>&1; rc=$?
  if [ "$want" = pass ] && [ $rc -ne 0 ]; then echo "test_oracle: FAIL (want pass, rc $rc): $*"; tail -15 "$T/out"; fail=1
  elif [ "$want" = fail ] && [ $rc -ne 1 ]; then echo "test_oracle: FAIL (want a caught difference, rc $rc): $*"; tail -15 "$T/out"; fail=1
  else echo "test_oracle: ok ($want): $(tail -1 "$T/out")"; fi; }
run pass $PY tools/oracle decisions --py $PY --gen-b .
run fail $PY tools/oracle decisions --py $PY --gen-b tests/oracle/broken_gen.sh
DT="--arms ^x86-(mem|lazy-vl)$ --cases 16"
run pass $PY tools/oracle difftest --py $PY --gen-b . -- $DT
run fail $PY tools/oracle difftest --py $PY --gen-b tests/oracle/broken_gen.sh -- $DT
# layer 0 (per instruction) is T0 now (tests/t0, make test-native: glgen lift-block vs blocks an AArch64 CPU ran,
# docs/oracle.md); the lift-one comparison with the Python lifter is not run. The A32 per-function difftest
# (arm-native = qemu-arm here, or a board):
run pass $PY tools/oracle difftest32 --py $PY --gen-b . -- --cases 12 --min-cases 100
run fail $PY tools/oracle difftest32 --py $PY --gen-b tests/oracle/broken_gen.sh -- --cases 12 --min-cases 100
# layer 0 on glgen (insn: glgen lift-one A vs B, the gate's ORACLE tier runs it): x86 only here (no qemu needed)
ID="--hosts x86 --n 300 --cases 8"
run pass $PY tools/oracle insn --py $PY --lift-b . -- $ID
run fail $PY tools/oracle insn --py $PY --lift-b tests/oracle/broken_lift_one.py -- $ID
# the diff tool ignores formatting: the same dump re-indented and re-ordered compares equal, one moved boundary does not
$PY -c '
import json, sys
d = {"schema": "guest-lifter-decisions/1", "arch": "a64", "functions": {"10": "20", "20": "40"}, "nonabi": ["20", "10"],
     "tables": {"30": ["34", "38"]}, "stats": {"x": 1}}
json.dump(d, open(sys.argv[1] + "/a.json", "w"))
e = dict(d, nonabi=["10", "20"], stats={"x": 2})
open(sys.argv[1] + "/b.json", "w").write(json.dumps(e, indent=4, sort_keys=True))
json.dump(dict(d, functions={"10": "24", "24": "40"}), open(sys.argv[1] + "/c.json", "w"))' "$T"
run pass $PY tools/oracle_decisions.py "$T/a.json" "$T/b.json"
run fail $PY tools/oracle_decisions.py "$T/a.json" "$T/c.json"
run pass $PY tests/test_oracle_trace.py
[ $fail = 0 ] && echo "test_oracle: ok"
exit $fail
