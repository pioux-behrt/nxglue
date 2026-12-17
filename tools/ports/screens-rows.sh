#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/ports/screens-rows.sh [--root DIR]: the PRE check `screens-rows` (design research/screen-insets-design-20261215.md 4.4):
# every ports/<code>/screens.tsv parses; crops inside the surface; unique names; sets / widgets / taps resolve; limits.
# Seconds: one cc of the checker. Prints PASS/FAIL lines; rc 1 on a failure. Selftest: tools/ports/screens-rows_selftest.sh.
R=$(cd "$(dirname "$0")/../.." && pwd)
[ "${1:-}" = --root ] && { R=$(cd "$2" && pwd) || exit 2; shift 2; }
set -- "$R"/ports/*/screens.tsv
[ -e "$1" ] || { echo "screens-rows: ok (0 files)"; exit 0; }
S=$(dirname "$0")/screens-author
out=$(SCREENS_AUTHOR_ROOT=${SCREENS_AUTHOR_ROOT:-$(cd "$(dirname "$0")/../.." && pwd)} sh "$S" check "$@" 2>&1); rc=$?
printf '%s\n' "$out" | sed "s,$R/,,"
[ $rc = 0 ] && echo "screens-rows: ok ($# files)" || echo "screens-rows: FAIL"
exit $rc
