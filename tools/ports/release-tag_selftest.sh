#!/bin/bash
# tools/ports/release-tag_selftest.sh: the evidence checks of release-tag.sh (--evidence-only) on a scratch repo: the gate's GATE
# line names the tip with 8 hex digits (gate --short=8) and the canary with 10; a FAIL line, another tip, a missing port leg, a
# missing PKG app leg and a canary for another commit are refused. No network, no GH_TOKEN.
# SPDX-License-Identifier: MIT
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/release-tag-st.XXXXXX"); trap 'rm -rf "$T"' EXIT
r=$T/repo; mkdir -p "$r/tools/ports" "$r/ports"; cp "$here/release-tag.sh" "$r/tools/ports/"
git -C "$r" init -q -b main; printf '0.9.0-rc.1\n' > "$r/VERSION"
printf 'code\tstatus\treason\tsince\naa\tship\tx\t-\nbb\tship\tx\t-\ncc\theld\tx\t-\n' > "$r/ports/ship.tsv"
git -C "$r" add -A; git -C "$r" -c user.name=t -c user.email=t@t commit -qm base
C=$(git -C "$r" rev-parse HEAD); C8=${C:0:8}; C10=${C:0:10}; O8=0123abcd
legs() { for p in aa bb; do echo "[gate] G1 PASS $p-new rc=0"; echo "[gate] G1-arm64 PASS $p-new rc=0"; done; }
gl() { echo "GATE g1 prop/x $1 vs main $O8 tiers=G0,G1 overall=$2 failed=[] landable=yes ports=[aa=tree:1 bb=tree:2]$3"; }
{ legs; gl $C8 PASS ' pkg=[app:PASS]'; } > $T/good.log
{ legs; gl $C8 FAIL ' pkg=[app:PASS]'; } > $T/fail.log
{ legs; gl $O8 PASS ' pkg=[app:PASS]'; } > $T/other.log
{ legs | grep -v 'bb-new' | grep -v 'arm64 PASS bb'; echo "[gate] G1 PASS bb-new"; gl $C8 PASS ' pkg=[app:PASS]'; } > $T/noarm.log
{ legs; gl $C8 PASS ''; } > $T/nopkg.log
{ legs; gl ${C:0:7} PASS ' pkg=[app:PASS]'; } > $T/short7.log
echo "CANARY-SMOKE PASS (ports: ctoad, lib $C8, landing $C10 in tested $C10)" > $T/can.log
echo "CANARY-SMOKE PASS (ports: ctoad, landing deadbeef01 in tested deadbeef01)" > $T/can-other.log
echo "CANARY-SMOKE FAIL (landing $C10 in tested $C10)" > $T/can-fail.log
n=0 bad=0
t() { local want=$1 what=$2; shift 2; n=$((n+1)); local rc=0
  (cd "$r" && env -u GH_TOKEN bash tools/ports/release-tag.sh "${V:-0.9.0-rc.1}" --evidence-only "$@") > $T/out 2>&1 || rc=$?
  if { [ $want = ok ] && [ $rc = 0 ]; } || { [ $want = refuse ] && [ $rc != 0 ] && grep -q REFUSED $T/out; }; then echo "ok   $what"
  else echo "FAIL $what (rc=$rc): $(tail -1 $T/out)"; bad=$((bad+1)); fi; }
t ok     "gate line tip 8 hex + canary 10 hex"            --gate $T/good.log --canary $T/can.log
t ok     "second gate log good, first FAIL"               --gate $T/fail.log --gate $T/good.log --canary $T/can.log
t refuse "gate overall=FAIL"                              --gate $T/fail.log --canary $T/can.log
t refuse "gate for another tip (old main field ignored)"  --gate $T/other.log --canary $T/can.log
t refuse "a ship port without its arm64 leg"              --gate $T/noarm.log --canary $T/can.log
t refuse "no pkg=[app:PASS]"                              --gate $T/nopkg.log --canary $T/can.log
t refuse "tip shorter than 8 hex"                         --gate $T/short7.log --canary $T/can.log
t refuse "canary for another commit"                      --gate $T/good.log --canary $T/can-other.log
t refuse "canary FAIL line"                               --gate $T/good.log --canary $T/can-fail.log
t refuse "no evidence"
V=0.9.0 t refuse "VERSION differs from <version>"                 --gate $T/good.log --canary $T/can.log
echo "release-tag selftest: $((n-bad))/$n PASS"; [ $bad = 0 ]
