#!/bin/sh
# tests/capture/movie.sh: tests/capture/movie on lavapipe (make test-movie; part of test-capture). Four runs: the
# DMA-BUF import against the NV12 upload (SKIP when there is no /dev/udmabuf or the device can't import), the same with
# the render thread on (the render queue), then the two
# declined forms (NXGLUE_DEBUG_FEATURE=video_import=0; the modifier extension hidden): -1 and no release.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-movie}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "movie.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1,tex_end_at_present=0
  # (a finalized texture is destroyed at once, not at the next present: the destroy release)
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, one env assignment, movie's extra argument (or none)
  n=$1 e=$2 a=$3
  (cd "$OUT" && env "$e" timeout 120 "$ROOT/$B/capture/movie" -v $a) > "$OUT/$n.log" 2>&1
  rc=$?
  grep -E '^(ok|FAIL|SKIP)' "$OUT/$n.log" | grep -v '^ok: ' ; grep -E '^ok: movie' "$OUT/$n.log"
  if [ $rc = 77 ]; then echo "SKIP: movie $n ($(grep -m1 '^SKIP' "$OUT/$n.log"))"
  elif [ $rc != 0 ]; then echo "FAIL: movie $n exited $rc (see $OUT/$n.log)"; fail=1
  fi
}
run import NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,video_import=1
grep -m1 '\[vk\] video import:' "$OUT/import.log"
run rthread NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,render_thread=1  # (the frames through the render queue, RQ_UPLOAD_DMABUF)
run off NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,video_import=0 --declined
run hidden NXGLUE_DEBUG_FACT=vk_hide=VK_EXT_image_drm_format_modifier --declined
grep -q '\[vk\] video import: off' "$OUT/hidden.log" || { echo "FAIL: NXGLUE_DEBUG_FACT=vk_hide did not turn the import off (see $OUT/hidden.log)"; fail=1; }
exit $fail
