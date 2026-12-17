#!/bin/sh
# tests/gamebuild/fakegen.sh: stands in for glgen (same arguments and stderr progress lines). SPDX-License-Identifier: MIT
# FAKEGEN_FILES chunk files (default 6), FAKEGEN_SLEEP between them (default 0.05), FAKEGEN_FAIL=<module> exits 1,
# FAKEGEN_INCLUDE a first line for every chunk (an #include), FAKEGEN_CHANGE=<stem> other C in that chunk (a lifter
# update that changes one unit).
name=$1 nso=$2 base=$3 out=$4; shift 4
mkdir -p "$out"
echo "$name $base $*" > "$out/../$name.args"
[ -n "$FAKE_REC" ] && echo "$name $base $*" > "$FAKE_REC/$name.args"
[ "$FAKEGEN_FAIL" = "$name" ] && { echo "$name: fake generator failure" >&2; exit 1; }
n=${FAKEGEN_FILES:-6}; i=0
echo "$name: build 0000, 0 patches" >&2
while [ $i -lt $n ]; do
  f=$(printf '%s/%s_%03d.c' "$out" "$name" $i)
  stem=$(printf '%s_%03d' "$name" $i); k=$i; [ "${FAKEGEN_CHANGE:-}" = "$stem" ] && k=$((i + 100))
  { [ -n "${FAKEGEN_INCLUDE:-}" ] && echo "$FAKEGEN_INCLUDE"; echo "/* $(cat "$nso") */"; echo "int ${name}_fn_$i(int x) { return x + $k; }"; } > "$f.tmp" && mv "$f.tmp" "$f"
  i=$((i + 1))
  echo "$name: progress $i/$n files $i" >&2
  sleep "${FAKEGEN_SLEEP:-0.05}"
done
printf 'const unsigned long long %s_fn_count = %d;\n' "$name" "$n" > "$out/${name}_table.c"
