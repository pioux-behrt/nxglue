#!/bin/sh
# tests/capture/deferbind.sh: tests/capture/deferbind on lavapipe (make test-deferbind): both calling forms of the
# deferred texture bind; each run's exit code checks the two targets.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-deferbind}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "deferbind.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
for form in a r; do
  (cd "$OUT" && timeout 120 "$ROOT/$B/capture/deferbind" -$form -v) > "$OUT/run-$form.log" 2>&1
  rc=$?
  grep -E '^(ok|FAIL)' "$OUT/run-$form.log"
  [ $rc = 0 ] || { echo "FAIL: deferbind -$form exited $rc (see $OUT/run-$form.log)"; exit 1; }
done
echo "ok: deferred texture binds, array and returned-buffer forms"
