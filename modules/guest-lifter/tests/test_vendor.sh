#!/bin/sh
# tests/test_vendor.sh: vendor.sh + check.sh on a scratch port (CONTRACTS.md section 5). SPDX-License-Identifier: MIT
#   a fresh vendor matches; Python bytecode in the copy (a gen run's __pycache__/) still matches; a 1-line edit,
#   a missing file and an extra file each fail with rc 1.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
fails=0
ok() { if [ "$2" = "$3" ]; then echo "test_vendor: $1 ok"; else echo "test_vendor: $1 FAIL (rc $2, want $3)"; fails=$((fails + 1)); fi; }
chk() { GUESTLIFTER_HOME=/nonexistent sh "$here/tools/check.sh" "$t/port" > "$t/out" 2>&1; echo $?; }
mkdir -p "$t/port"
GUESTLIFTER_DIRTY_OK=1 sh "$here/tools/vendor.sh" "$t/port" > /dev/null || { echo "test_vendor: vendor.sh failed"; exit 1; }
d="$t/port/third_party/guest-lifter"
ok "fresh vendor" "$(chk)" 0
mkdir -p "$d/guestlifter/__pycache__"; echo x > "$d/guestlifter/__pycache__/gen.cpython-312.pyc"; echo x > "$d/guestlifter/stray.pyc"
ok "bytecode ignored" "$(chk)" 0
echo extra > "$d/guestlifter/extra.py"
ok "extra file" "$(chk)" 1; rm "$d/guestlifter/extra.py"
cp "$d/VERSION" "$t/v"; echo edit >> "$d/VERSION"
ok "edited file" "$(chk)" 1; cp "$t/v" "$d/VERSION"
rm "$d/tools/regen-diff.sh"
ok "missing file" "$(chk)" 1
echo "test_vendor: $fails failure(s)"
[ $fails = 0 ]
