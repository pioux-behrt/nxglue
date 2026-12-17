#!/bin/sh
# tests/capture/picascreens.sh: tests/capture/picascreens on lavapipe (make test-picascreens): the PICA200 renderer on
# the library's device and its two screens (include/gfxhost_pica.h G4, CONTRACTS §1.48 r95). Two runs: the port's
# stacked default in a 320 x 180 window (render scale 1x, both screens by pixel, the touch map), and main-only at
# 960 x 540 (the main screen's place asks 2x; the scale changes between frames).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-picascreens}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "picascreens.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_SHOT=window_shot=6 NXGLUE_DEBUG_FEATURE=sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, picascreens args, then env assignments after --
  n=$1; shift
  a=""; while [ $# -gt 0 ] && [ "$1" != -- ]; do a="$a $1"; shift; done; [ "${1:-}" = -- ] && shift
  mkdir -p "$OUT/$n"
  (cd "$OUT/$n" && env "$@" timeout 120 "$ROOT/$B/capture/picascreens" -v $a) > "$OUT/$n.log" 2>&1
  rc=$?
  grep -E '^FAIL' "$OUT/$n.log"
  if [ $rc != 0 ]; then echo "FAIL: picascreens $n exited $rc (see $OUT/$n.log)"; fail=1
  elif ! grep -q "^ok: picascreens scale" "$OUT/$n.log"; then echo "FAIL: picascreens $n: no final ok line"; fail=1
  else echo "ok: picascreens $n ($(grep -c '^ok: ' "$OUT/$n.log") checks)"
  fi
}
run stacked -scale 1 -win 320x180
run main2x -scale 2 -win 960x540 -- NXGLUE_SCREEN_LAYOUT=main
run wide -scale 2 -win 960x540 -wide -- NXGLUE_SCREEN_LAYOUT=main
run widestacked -scale 1 -win 320x180 -wide
run wideoff -scale 1 -win 320x180 -wide -narrow -- NXGLUE_WIDESCREEN=0
grep -h "^\[pica\]" "$OUT"/*.log | sort | uniq -c
exit $fail
