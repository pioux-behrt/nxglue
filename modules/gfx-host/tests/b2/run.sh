#!/bin/sh
# tests/b2/run.sh <filter> <binary>...: runs the B2 test binaries (each test forks per case, tests/util/th.h),
# then the source checks (check_sources.sh), and prints the totals. Exit status 1 if anything failed, if the filter
# matched no test, or if the skips differ from tests/b2/expected-skips.txt:
#   - a SKIP of a test the list doesn't name, or whose reason doesn't start with the list's tag ("B3: ...");
#   - a listed test that ran and didn't skip (PASS or FAIL): the list is stale.
# Called by `make test-b2` with VK_ICD_FILENAMES / VK_DRIVER_FILES set to lavapipe and B2_DATA=tests/data.
set -u
filter=$1; shift
out=${B2_OUT:-build/test-b2}
skips=${B2_EXPECTED_SKIPS:-tests/b2/expected-skips.txt}
mkdir -p "$out"
log="$out/results.txt"
: > "$log"
status=0
export TH_ALLOW_EMPTY=1   # one filter for every binary: the zero-match check is on the total, below
for bin in "$@"; do
    echo "==== $bin" | tee -a "$log"
    "$bin" $filter >> "$log" 2>&1 || status=1
    tail -n 1 "$log"
done
ctotal=$(awk '/^th-summary/ { split($3, kv, "="); t += kv[2] } END { print t + 0 }' "$log")
echo "==== source checks" | tee -a "$log"
sh tests/b2/check_sources.sh >> "$log" 2>&1 || status=1
tail -n 1 "$log"
if [ "$ctotal" -eq 0 ]; then
    echo "test-b2: no test matches the filter \"$filter\"" | tee -a "$log"
    status=1
fi
# the skips against the expected list (tab-separated: test, tag, why)
if [ -r "$skips" ]; then
    awk -F'\t' -v list="$skips" '
        FNR == NR { if ($0 !~ /^#/ && NF >= 2) tag[$1] = $2; next }
        /^SKIP / {
            name = $2; reason = $0; sub(/^[^]]*\]: /, "", reason)
            if (!(name in tag)) bad[++n] = "test-b2: unexpected skip: " name ": " reason
            else if (index(reason, tag[name] ":") != 1)
                bad[++n] = "test-b2: skip reason of " name " doesn'"'"'t start with its tag \"" tag[name] ":\": " reason
            next
        }
        /^(PASS|FAIL) / { if ($2 in tag) ran[$2] = 1 }
        END {
            for (t in ran) bad[++n] = "test-b2: expected skip ran (update " list "): " t
            for (i = 1; i <= n; i++) if (!(bad[i] in seen)) { seen[bad[i]] = 1; print bad[i] }
        }' "$skips" FS=' ' "$log" > "$out/skip-check.txt"
    if [ -s "$out/skip-check.txt" ]; then
        tee -a "$log" < "$out/skip-check.txt"
        status=1
    else
        echo "test-b2: every skip is expected ($(grep -c '^SKIP ' "$log") skips, $skips)" | tee -a "$log"
    fi
else
    echo "test-b2: $skips is missing" | tee -a "$log"
    status=1
fi
awk '/^th-summary/ { for (i = 3; i <= NF; i++) { split($i, kv, "="); s[kv[1]] += kv[2] } }
     END { printf "test-b2 totals (all compilers): total=%d pass=%d fail=%d skip=%d\n", s["total"], s["pass"], s["fail"], s["skip"] }' "$log"
echo "(full log: $log; passing tests: grep ^PASS $log)"
exit $status
