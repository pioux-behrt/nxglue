#!/bin/sh
# tests/capture/pooltex.sh: tests/capture/pooltex on lavapipe (make test-pooltex). Run 1, pool lookups on
# (GFXHOST_POOL_TEXTURES=1): the nine targets (its exit code), the pool set made, plain sets: the flush when all three
# are bound in the open command buffer, the vertex shader's handle
# output as flat uvec4, the peak line. Run 2, the switch off (the negative control): every pool program fails by its
# Tier C name, every target keeps the clear colour. With VK_LAYER_PATH set to a directory holding the Khronos
# validation layer, a third run (pool on) under it: any validation message fails the test but two that bindless
# gets as well: VUID-vkCmdDraw-None-07848 (the stencil-op dynamic state) and, on RADV with an older layer,
# VUID-VkPhysicalDeviceProperties2-pNext-pNext (a structure newer than the layer). That run's exit status
# is not checked (the process faults at exit under the layer, bindless as well).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-pooltex}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "pooltex.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT/on" "$OUT/off" "$OUT/vl"
VL=
[ -n "$VK_LAYER_PATH" ] && [ -f "$VK_LAYER_PATH/VkLayer_khronos_validation.json" ] && VL=VK_LAYER_KHRONOS_validation
(cd "$OUT/on" && GFXHOST_POOL_TEXTURES=1 timeout 120 "$ROOT/$B/capture/pooltex" -v) > "$OUT/on.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/on.log"
[ $rc = 0 ] || { echo "FAIL: pooltex (on) exited $rc (see $OUT/on.log)"; exit 1; }
grep -q '\[vk\] pool textures: set 0 for texture pool' "$OUT/on.log" || { echo "FAIL: no pool set made (see $OUT/on.log)"; exit 1; }
grep -q 'generic outputs 0x8 as flat uvec4' "$OUT/on.log" || { echo "FAIL: the vertex shader's handle output not flat uvec4 (see $OUT/on.log)"; exit 1; }
case ",$NXGLUE_DEBUG_FEATURE," in *,pool_uab=1,*|*,+pool_uab,*|*,pool_uab,*) uab=1;; *) uab=0;; esac
if [ $uab != 1 ] && grep -q 'pool textures: .*plain sets' "$OUT/on.log"; then
    grep -q 'bound in the open command buffer: submitted first (flush 1)' "$OUT/on.log" || { echo "FAIL: plain sets: all three bound, no flush (see $OUT/on.log)"; exit 1; }
    echo "ok: plain sets: all three bound in the open command buffer, submitted first"
fi
grep -E '\[vk\] pool textures: peak' "$OUT/on.log" | tail -1
if [ -n "$VL" ]; then
    (cd "$OUT/vl" && GFXHOST_POOL_TEXTURES=1 VK_INSTANCE_LAYERS=$VL timeout 300 "$ROOT/$B/capture/pooltex" -v) > "$OUT/vl.log" 2>&1
    grep -q '^ok: pooltex' "$OUT/vl.log" || { echo "FAIL: pooltex under $VL (see $OUT/vl.log)"; exit 1; }
    if grep -E 'VUID|Validation (Error|Warning)' "$OUT/vl.log" | grep -v -e 'VUID-vkCmdDraw-None-07848' -e 'VUID-VkPhysicalDeviceProperties2-pNext-pNext' > "$OUT/vl.txt"; then
        echo "FAIL: validation messages (see $OUT/vl.txt)"; head -3 "$OUT/vl.txt"; exit 1
    fi
    echo "ok: pooltex: no validation messages ($VL)"
fi
(cd "$OUT/off" && POOLTEX_EXPECT_OFF=1 timeout 120 "$ROOT/$B/capture/pooltex" -v) > "$OUT/off.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/off.log"
[ $rc = 0 ] || { echo "FAIL: pooltex (off) exited $rc (see $OUT/off.log)"; exit 1; }
grep -q 'handle from a computed handle' "$OUT/off.log" || { echo "FAIL: switch off: no Tier C failure by name (see $OUT/off.log)"; exit 1; }
grep -q 'handle from a computed handle (Tier C, pool lookups off)' "$OUT/off.log" || { echo "FAIL: switch off: the Tier C failure is not marked (see $OUT/off.log)"; exit 1; }
[ "$(grep -c 'Tier C program with pool lookups off' "$OUT/off.log")" = 1 ] || { echo "FAIL: switch off: not one Tier C hint line (see $OUT/off.log)"; exit 1; }
echo "ok: pool lookups on and off as expected"
