#!/bin/sh
# tests/capture/msfetch.sh: tests/capture/msfetch on lavapipe (make test-msfetch). Its ok line checks the two
# targets.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-msfetch}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "msfetch.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180
# (four LAS-lineage settings names were set here that the core no longer reads: dropped, the test runs as before)
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
(cd "$OUT" && timeout 120 "$ROOT/$B/capture/msfetch" -v) > "$OUT/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/run.log"
[ $rc = 0 ] || { echo "FAIL: msfetch exited $rc (see $OUT/run.log)"; exit 1; }
# (the exit code is the verdict since the test sets host->terminate; the ok line is checked as well)
grep -q '^ok: msfetch' "$OUT/run.log" || { echo "FAIL: no ok line (see $OUT/run.log)"; exit 1; }
