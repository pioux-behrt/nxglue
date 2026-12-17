#!/bin/sh
# tests/capture/bctex.sh: tests/capture/bctex (make test-bctex) on the device VK_ICD_FILENAMES names (default
# lavapipe; both lavapipe and RADV sample BC natively). Run 1, NXGLUE_BC_DECODE=off: the GPU's own BC decode and
# block readbacks. Run 2, NXGLUE_BC_DECODE=force: every BC texture held decoded - sampled values, readbacks from the
# guest's blocks, the skipped GPU-owned readback and decoded -> plain copy, the sign-changing view; its log must
# show the force line, the [texdec] counters with those cases, and no "texture -> buffer ... skipped" other than the
# GPU-owned one. With VK_LAYER_PATH set to a directory holding the Khronos validation layer, run 2 again under it:
# any validation message but the two pooltex.sh allows fails the test.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-bctex}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "bctex.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT/native" "$OUT/decoded" "$OUT/vl"
(cd "$OUT/native" && NXGLUE_BC_DECODE=off BCTEX_MODE=native timeout 120 "$ROOT/$B/capture/bctex" -v) > "$OUT/native.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/native.log"
[ $rc = 0 ] || { echo "FAIL: bctex (native) exited $rc (see $OUT/native.log)"; exit 1; }
grep -q 'decoded on upload' "$OUT/native.log" && { echo "FAIL: native run decoded a BC texture (see $OUT/native.log)"; exit 1; }
(cd "$OUT/decoded" && NXGLUE_BC_DECODE=force BCTEX_MODE=decoded timeout 120 "$ROOT/$B/capture/bctex" -v) > "$OUT/decoded.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/decoded.log"
[ $rc = 0 ] || { echo "FAIL: bctex (decoded) exited $rc (see $OUT/decoded.log)"; exit 1; }
L=$OUT/decoded.log
grep -q '\[vk\] BC decode: force' "$L" || { echo "FAIL: decoded run: no 'BC decode: force' line (see $L)"; exit 1; }
grep -q 'to a buffer: the guest.s blocks' "$L" || { echo "FAIL: decoded run: no readback from guest blocks (see $L)"; exit 1; }
[ "$(grep -c 'to a buffer skipped' "$L")" = 1 ] || { echo "FAIL: decoded run: not exactly one skipped readback (see $L)"; exit 1; }
grep -q 'skipped (a GPU copy wrote it' "$L" || { echo "FAIL: decoded run: the skipped readback is not the GPU-owned one (see $L)"; exit 1; }
grep -q 'skipped: a decoded block texture.s texels don.t match' "$L" || { echo "FAIL: decoded run: the BC7 -> RGBA8 copy not logged as skipped (see $L)"; exit 1; }
grep -q 'viewed as nvn 0x4a (the other signedness)' "$L" || { echo "FAIL: decoded run: the sign-changing view not logged (see $L)"; exit 1; }
echo "ok: bctex native and decoded"
VL=
[ -n "$VK_LAYER_PATH" ] && [ -f "$VK_LAYER_PATH/VkLayer_khronos_validation.json" ] && VL=VK_LAYER_KHRONOS_validation
if [ -n "$VL" ]; then
    (cd "$OUT/vl" && NXGLUE_BC_DECODE=force VK_INSTANCE_LAYERS=$VL timeout 300 "$ROOT/$B/capture/bctex" -v) > "$OUT/vl.log" 2>&1
    grep -q '^ok: bctex' "$OUT/vl.log" || { echo "FAIL: bctex under $VL (see $OUT/vl.log)"; exit 1; }
    if grep -E 'VUID|Validation (Error|Warning)' "$OUT/vl.log" | grep -v -e 'VUID-vkCmdDraw-None-07848' -e 'VUID-VkPhysicalDeviceProperties2-pNext-pNext' > "$OUT/vl.txt"; then
        echo "FAIL: validation messages (see $OUT/vl.txt)"; head -3 "$OUT/vl.txt"; exit 1
    fi
    echo "ok: bctex decoded: no validation messages ($VL)"
fi
