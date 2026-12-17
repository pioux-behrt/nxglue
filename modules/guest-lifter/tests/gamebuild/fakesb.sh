#!/bin/sh
# tests/gamebuild/fakesb.sh: stands in for tools/sdkbind (same arguments). SPDX-License-Identifier: MIT
# FAKE_REC=<dir> records the arguments (sb.args); FAKESB_PLAN=<n> the plan in thunks.c (default 1), FAKESB_NAMES=<text> the hle-main.txt body, FAKESB_FAIL=1 exits 3.
out=; [ -n "$FAKE_REC" ] && echo "$*" > "$FAKE_REC/sb.args"
while [ $# -gt 0 ]; do case "$1" in --out) out=$2; shift ;; esac; shift; done
[ -n "$FAKESB_FAIL" ] && { echo "sdkbind: fake input problem" >&2; exit 3; }
mkdir -p "$out"
printf '%s\n' "${FAKESB_NAMES:-hle_a}" > "$out/hle-main.txt"
cp "$out/hle-main.txt" "$out/hle.txt"
echo "int sdk_plan = ${FAKESB_PLAN:-1};" > "$out/thunks.c"
echo "report" > "$out/report.txt"
