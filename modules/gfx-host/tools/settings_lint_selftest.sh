#!/bin/bash
# tools/settings_lint_selftest.sh: tools/settings_lint.sh on a good and a bad fixture (tests/data/settings_lint/).
# SPDX-License-Identifier: MIT
set -u
cd "$(dirname "$0")/.."
L=tools/settings_lint.sh D=tests/data/settings_lint fails=0
ok() { echo "  ok $1"; }
no() { echo "FAIL $1"; fails=$((fails + 1)); }
$L --strict tsv $D/good.tsv >/dev/null && ok "good.tsv: no WARN" || no "good.tsv has WARN lines"
$L --strict list $D/good.list >/dev/null && ok "good.list: no WARN" || no "good.list has WARN lines"
bad=$(NXGLUE_PORT_WORDS=$D/words.txt $L tsv $D/bad.tsv; echo "rc=$?")
for r in L1 S1 L3 L4 L5 L6 L7 L10 S2; do echo "$bad" | grep -q "^WARN .* $r:" && ok "bad.tsv: $r" || no "bad.tsv: no $r WARN"; done
echo "$bad" | grep -q '^INFO .* M1:' && ok "bad.tsv: M1 migration item" || no "bad.tsv: no M1 INFO"
echo "$bad" | grep -q '^rc=0$' && ok "report-only rc 0" || no "report-only rc not 0"
$L --strict tsv $D/bad.tsv >/dev/null && no "--strict rc 0 on WARN" || ok "--strict rc 1 on WARN"
badl=$(NXGLUE_PORT_WORDS= $L list $D/bad.list)
for r in L1 S1; do echo "$badl" | grep -q "^WARN .* $r:" && ok "bad.list: $r" || no "bad.list: no $r WARN"; done
echo "$badl" | grep -q '^INFO .* L8:' && ok "bad.list: L8 section" || no "bad.list: no L8 INFO"
$L --strict tsv $D/good17.tsv >/dev/null && ok "good17.tsv: no WARN" || no "good17.tsv has WARN lines"
new=$($L tsv $D/new.tsv; echo "rc=$?")
echo "$new" | grep -q "^WARN .*:2 L11:" && ok "new.tsv: L11" || no "new.tsv: no L11 WARN"
echo "$new" | grep -q "^FAIL .*:3 L12:" && ok "new.tsv: L12 FAIL" || no "new.tsv: no L12 FAIL"
echo "$new" | grep -q "FAIL .*:4 L12" && no "new.tsv: L12 on an evidence-tagged cost" || ok "new.tsv: evidence tag accepted"
echo "$new" | grep -q "^rc=1$" && ok "FAIL rc 1" || no "FAIL rc not 1"
[ $fails = 0 ] && echo "PASS settings_lint_selftest" || { echo "settings_lint_selftest: $fails failed"; exit 1; }
