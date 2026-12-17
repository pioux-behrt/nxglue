#!/bin/sh
# tests/capture/stencil.sh: tests/capture/stencil on lavapipe (make test-stencil), then with the switch off
# (NXGLUE_DEBUG_FEATURE=stencil_sample=0: every case reads the depth). VK_ICD_FILENAMES=<icd> runs it on another driver (boards).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-stencil}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "stencil.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-offscreen} NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180
# (four LAS-lineage settings names were set here that the core no longer reads: dropped, the test runs as before)
ROOT=$(pwd)
BIN=${STENCIL_BIN:-$ROOT/$B/capture/stencil}
rm -rf "$OUT" && mkdir -p "$OUT/on" "$OUT/off"
(cd "$OUT/on" && timeout 120 "$BIN" -v) > "$OUT/on/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/on/run.log"
[ $rc = 0 ] || { echo "FAIL: stencil exited $rc (see $OUT/on/run.log)"; exit 1; }
grep -q '^ok: stencil' "$OUT/on/run.log" || { echo "FAIL: no ok line (see $OUT/on/run.log)"; exit 1; }
grep -q 'stencil views [1-9]' "$OUT/on/run.log" || grep -q 'stencil view of a depth / stencil image' "$OUT/on/run.log" ||
  { echo "FAIL: no stencil view was made (see $OUT/on/run.log)"; exit 1; }
(cd "$OUT/off" && NXGLUE_DEBUG_FEATURE=stencil_sample=0 timeout 120 "$BIN" -v --off) > "$OUT/off/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/off/run.log"
[ $rc = 0 ] || { echo "FAIL: stencil --off exited $rc (see $OUT/off/run.log)"; exit 1; }
grep -q 'stencil view of a depth / stencil image' "$OUT/off/run.log" && { echo "FAIL: a stencil view with the switch off"; exit 1; }
echo "ok: stencil sampling on and off"
