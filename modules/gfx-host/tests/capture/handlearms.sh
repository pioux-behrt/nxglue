#!/bin/sh
# tests/capture/handlearms.sh: tests/capture/handlearms on lavapipe (make test-handlearms): its exit code checks the
# two targets; this checks that the program translated (no "label between" failure in the log).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-handlearms}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "handlearms.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
(cd "$OUT" && timeout 120 "$ROOT/$B/capture/handlearms" -v) > "$OUT/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/run.log"
[ $rc = 0 ] || { echo "FAIL: handlearms exited $rc (see $OUT/run.log)"; exit 1; }
! grep -q 'label between' "$OUT/run.log" || { echo "FAIL: the program failed to translate (see $OUT/run.log)"; exit 1; }
echo "ok: one TEX.B, two bound slots by branch arm"
