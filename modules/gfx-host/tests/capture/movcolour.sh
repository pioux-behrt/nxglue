#!/bin/sh
# tests/capture/movcolour.sh: tests/capture/movcolour (make test-movcolour; step 11 of test-capture) on the device
# VK_ICD_FILENAMES names (default lavapipe): the movie colour words through the NV12 pass, with the render thread off
# (the upload at once) and on (the render queue: the word rides in the upload's kind).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-movcolour}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "movcolour.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
for rt in 0 1; do
  (cd "$OUT" && NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,render_thread=$rt timeout 120 "$ROOT/$B/capture/movcolour" -v) > "$OUT/rt$rt.log" 2>&1
  rc=$?
  grep -E '^FAIL' "$OUT/rt$rt.log"; grep -E '^ok: movcolour' "$OUT/rt$rt.log" | sed "s/\$/ (render thread $rt)/"
  [ $rc = 0 ] || { echo "FAIL: movcolour render thread $rt exited $rc (see $OUT/rt$rt.log)"; fail=1; }
done
exit $fail
