#!/bin/sh
# tools/check.sh <port dir>: the port's vendored guest-lifter (third_party/guest-lifter/) matches its pin
# (third_party/guest-lifter.pin) byte for byte; warns when GUESTLIFTER_HOME (default ~/guest-lifter) main is
# newer than the pin. Exit 1 on a local edit, a missing file or an extra file. Python bytecode (__pycache__/, *.pyc)
# that a gen run leaves in the vendored copy is not an extra file. SPDX-License-Identifier: MIT
set -u
port=${1:-.}
pin="$port/third_party/guest-lifter.pin"; dir="$port/third_party/guest-lifter"
[ -f "$pin" ] || { echo "guestlifter-check: $pin missing (tools/vendor.sh)"; exit 1; }
rc=0; n=0
commit=$(sed -n 's/^commit //p' "$pin"); ver=$(sed -n 's/^version //p' "$pin")
listed=$(mktemp)
grep -E '^[0-9a-f]{64}  ' "$pin" | while read -r sum f; do
    echo "$f" >> "$listed"
    [ -f "$dir/$f" ] || { echo "guestlifter-check: $dir/$f missing"; echo x >> "$listed.bad"; continue; }
    got=$(sha256sum "$dir/$f" | cut -d' ' -f1)
    [ "$got" = "$sum" ] || { echo "guestlifter-check: $dir/$f edited locally (sha256 $got, pin $sum): change guest-lifter, then vendor again"; echo x >> "$listed.bad"; }
done
[ -f "$listed.bad" ] && rc=1
extra=$(cd "$dir" && find . -name __pycache__ -prune -o -type f ! -name '*.pyc' -print | sed 's|^\./||' | sort | comm -23 - "$(sort "$listed" > "$listed.s"; echo "$listed.s")")
[ -n "$extra" ] && { echo "guestlifter-check: files not in the pin: $extra"; rc=1; }
n=$(wc -l < "$listed")
rm -f "$listed" "$listed.s" "$listed.bad"
home=${GUESTLIFTER_HOME:-$HOME/guest-lifter}
if [ -d "$home/.git" ]; then
    head=$(git -C "$home" rev-parse main 2>/dev/null || echo none)
    [ "$head" != "$commit" ] && echo "guestlifter-check: warning: $home main is $(echo "$head" | cut -c1-7), pin is $(echo "$commit" | cut -c1-7) ($ver)"
fi
[ $rc = 0 ] && echo "guestlifter-check: $n file(s) match pin $ver $(echo "$commit" | cut -c1-7)"
exit $rc
