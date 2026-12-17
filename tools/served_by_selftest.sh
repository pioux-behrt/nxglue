#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/served_by_selftest.sh: tools/served_by.sh on planted logs (a library-served run passes; a shadowing port copy,
# a wrong server and a log without served-by lines fail).
set -u
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
t=$(dirname "$0")/served_by.sh
printf 'service audren:u provider sys-host\nservice hwopus provider sys-host\nservice csrng provider sys-host\nline ^\\[syshost\\] platform layer: sys-host\n' > "$d/exp"
printf '[syshost] platform layer: sys-host abi 9 (prefix X, flags 0x3)\n[sm] GetService audren:u\n[sm] GetService audren:u -> provider sys-host\n[sm] GetService hwopus\n[sm] GetService hwopus -> provider sys-host\n' > "$d/good"
sed 's/hwopus -> provider sys-host/hwopus -> port table/' "$d/good" > "$d/wrong"
{ cat "$d/good"; echo '[sm] WARN hwopus: the port table shadows provider sys-host (the port'"'"'s copy answers, not the library)'; } > "$d/shadow"
grep -v ' -> ' "$d/good" > "$d/old"
fail=0
sh "$t" "$d/good" "$d/exp" > "$d/o1" || { echo "good log: expected PASS"; cat "$d/o1"; fail=1; }
grep -q '^INFO csrng: not asked for' "$d/o1" || { echo "good log: csrng should be INFO"; fail=1; }
for c in wrong shadow old; do
    sh "$t" "$d/$c" "$d/exp" > "$d/o2" && { echo "$c log: expected FAIL"; cat "$d/o2"; fail=1; }
done
[ $fail = 0 ] && echo "served-by-selftest: ok (4 expectations)"
exit $fail
