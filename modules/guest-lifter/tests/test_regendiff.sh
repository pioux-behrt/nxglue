#!/bin/sh
# tests/test_regendiff.sh: regen-diff.sh classes. A tree that differs only in <module>/preempt.txt is tables-only (metadata
# for GAMELIB_ID, not compiled); a differing .c chunk is emit. SPDX-License-Identifier: MIT
set -u
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
mkdir -p "$d/a/main" "$d/b/main"
for t in a b; do echo 'int f(void){return 0;}' > "$d/$t/main/main_000.c"; echo '0x7000000000 f' > "$d/$t/main/main_table.c"; done
echo loop_edge > "$d/b/main/preempt.txt"
out=$(sh tools/regen-diff.sh "$d/a" "$d/b"); echo "$out" | grep -q '^class: tables-only$' || { echo "test_regendiff: preempt.txt only: want tables-only, got: $out"; exit 1; }
echo 'int f(void){return 1;}' > "$d/b/main/main_000.c"
out=$(sh tools/regen-diff.sh "$d/a" "$d/b"); echo "$out" | grep -q '^class: emit$' || { echo "test_regendiff: chunk diff: want emit, got: $out"; exit 1; }
echo "test_regendiff: ok"
