#!/bin/sh
# tests/capture/bindless.sh: tests/capture/bindless on lavapipe (make test-bindless). Its exit code checks the three
# targets; this checks the log for the fail-soft line of draw 3 (exec.c bindless_bad), and that nothing faulted.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-bindless}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "bindless.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
(cd "$OUT" && timeout 120 "$ROOT/$B/capture/bindless" -v) > "$OUT/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/run.log"
[ $rc = 0 ] || { echo "FAIL: bindless exited $rc (see $OUT/run.log)"; exit 1; }
grep -q '\[vk\] bindless texture: no texture at the handle (stage 1, c\[3\]\[0x10\]' "$OUT/run.log" ||
  { echo "FAIL: no fail-soft log line for draw 3 (see $OUT/run.log)"; exit 1; }
echo "ok: draw 3 logged as a bindless handle with no texture"
