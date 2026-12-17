#!/bin/sh
# tests/capture/vmnmx.sh: tests/capture/vmnmx on lavapipe (make test-vmnmx): VMNMX against its C reference, once with
# the desktop translation and once with the Mali switches (structured GLSL, push constants). Exit code: the verdict.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-vmnmx}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "vmnmx.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
for m in desktop mali; do
  E=""; [ $m = mali ] && E="NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,structure=1,push_cb=1"
  mkdir -p "$OUT/$m"
  (cd "$OUT/$m" && env $E timeout 120 "$ROOT/$B/capture/vmnmx" -v) > "$OUT/$m/run.log" 2>&1
  rc=$?
  grep -E '^(ok|FAIL)' "$OUT/$m/run.log" | head -24 | sed "s/^/$m: /"
  [ $rc = 0 ] && grep -q '^ok: vmnmx' "$OUT/$m/run.log" || { echo "FAIL: vmnmx $m exited $rc (see $OUT/$m/run.log)"; fail=1; }
done
[ $fail = 0 ] && echo "ok: VMNMX equals its reference (desktop and Mali translations)"
exit $fail
