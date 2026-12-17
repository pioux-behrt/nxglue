#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/i18n_gen_selftest.sh <i18n_gen>: the string-table generator's lint on the fixtures in tests/i18n/ (UI i18n M1 step 5):
# the good pair passes; each bad-*.tsv (a duplicate key, slots that differ, a key English lacks, no header, a slot that is
# not positional) fails; warn-budget.tsv passes with two length warnings (step 9). Exit 1 on any unexpected result.
G=${1:?usage: i18n_gen_selftest.sh <i18n_gen>}
T=$(dirname "$0")/../tests/i18n
bad=0
"$G" -c "$T/en.tsv" "$T/xx.tsv" 2>/dev/null || { echo "i18n_gen_selftest: the good fixtures fail"; bad=1; }
# a text over its length budget is a warning that -c prints, never an error (step 9); -c prints the reviewed count
o=$("$G" -c "$T/en.tsv" "$T/warn-budget.tsv" 2>&1) || { echo "i18n_gen_selftest: warn-budget.tsv fails (should pass)"; bad=1; }
[ "$(echo "$o" | grep -c "warning: .*budget")" = 2 ] || { echo "i18n_gen_selftest: warn-budget.tsv: not 2 budget warnings"; bad=1; }
echo "$o" | grep -q "^i18n: yy 3/[0-9]* keys, 1 reviewed (33%), 0 short forms, 2 over budget" || { echo "i18n_gen_selftest: warn-budget.tsv: counts line"; bad=1; }
for f in "$T"/bad-*.tsv; do
    if "$G" "$T/en.tsv" "$f" 2>/dev/null; then echo "i18n_gen_selftest: $(basename "$f") passes (should fail)"; bad=1; fi
done
[ $bad = 0 ] && echo "i18n_gen_selftest: ok ($(ls "$T"/bad-*.tsv | wc -l) bad fixtures fail, the good pair passes, budget warnings warn)"
exit $bad
