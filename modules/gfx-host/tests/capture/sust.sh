#!/bin/sh
# tests/capture/sust.sh: tests/capture/sust on lavapipe (make test-sust): SUST.B into two storage images (with and
# without NVN_TEXTURE_FLAGS_IMAGE) and a handle with no texture. The exit code is the verdict on the texels; the log
# lines checked: both images' flags as registered, the safety net remaking the one without the flag, the dummy, the two bound slots.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-sust}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "sust.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
(cd "$OUT" && timeout 120 "$ROOT/$B/capture/sust" -v) > "$OUT/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/run.log"
[ $rc = 0 ] || { echo "FAIL: sust exited $rc (see $OUT/run.log)"; exit 1; }
grep -q '^ok: sust: four images' "$OUT/run.log" || { echo "FAIL: no ok line (see $OUT/run.log)"; exit 1; }
for l in 'image registered: fmt 0x25 target 1 32x16x1, flags 0x4 (IMAGE 0x4 set)' \
         'image registered: fmt 0x25 target 1 32x16x1, flags 0 (IMAGE 0x4 NOT set)' \
         'storage image without NVN_TEXTURE_FLAGS_IMAGE: fmt 0x25 32x16 flags 0, made again with storage usage' \
         'storage image: no texture at the handle' \
         'storage image: bound slot 1 (stage 5, c[2][0x128]) holds handle 0x12e' \
         'storage image: bound slot 0 (stage 5, c[2][0x120]) holds handle 0x12f'; do
  grep -qF "$l" "$OUT/run.log" || { echo "FAIL: no log line \"$l\" (see $OUT/run.log)"; exit 1; }
done
echo "ok: the image flags, the safety net, the dummy image and the bound slots logged"
