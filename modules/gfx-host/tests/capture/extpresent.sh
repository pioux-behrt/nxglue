#!/bin/sh
# tests/capture/extpresent.sh: tests/capture/extpresent on lavapipe (make test-extpresent). Four runs of the same checks:
# the render thread on (default, FSR 1), off (the present on the port's own thread), SMAA + FSR 1, and bilinear; then
# (HOST_ABI 44) the pipeline cache kept across runs (the first run makes it, the second loads it, a changed tag starts a
# new one) and -lost (the third submission through gfxhost_vk_queue_submit2 a device loss: the fatal stop, exit 0);
# (HOST_ABI 45) -screens: two screens a frame in each layout, a quarter turn, the hotkeys; (HOST_ABI 47) -hud: the
# HUD widgets (a table: crop, fade, hidden, map, R3, a live table; none: the corner fallback); (HOST_ABI 48) -temporal; (HOST_ABI 51) hudset: widget sets;
# -hdr / -hdr10 (an outside HDR frame tone-mapped to SDR); -hdrwide (ext-hdr-post-float: a frame kept above paper white
# through each post path, GFXHOST_HDR_WIDE_TEST=1).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-extpresent}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "extpresent.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_SHOT=window_shot=6 NXGLUE_DEBUG_FEATURE=sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, [-lost | -screens | -scale [-held] | -hud], env assignments
  n=$1; shift
  a=""; while [ $# -gt 0 ] && [ "${1#-}" != "$1" ]; do a="$a $1"; shift; done
  (cd "$OUT" && env "$@" timeout 120 "$ROOT/$B/capture/extpresent" -v $a) > "$OUT/$n.log" 2>&1
  rc=$?
  grep -E '^FAIL' "$OUT/$n.log"
  if [ $rc != 0 ]; then echo "FAIL: extpresent $n exited $rc (see $OUT/$n.log)"; fail=1
  else echo "ok: extpresent $n ($(grep -c '^ok: ' "$OUT/$n.log") checks)"
  fi
}
has() {  # log, text, what
  if grep -qF "$2" "$OUT/$1.log"; then echo "ok: extpresent $1: $3"; else echo "FAIL: extpresent $1: $3 (no \"$2\")"; fail=1; fi
}
run rthread NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,render_thread=1
has rthread "pipeline cache for the outside renderer: new," "a new pipeline cache"
run direct NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,render_thread=0
has direct "pipeline cache for the outside renderer: loaded" "the pipeline cache of the run before, loaded"
echo "another tag" > "$OUT/cache/ext_pipelines.bin.tag"
run smaa NXGLUE_ANTIALIAS=smaa
has smaa "pipeline cache from another GPU / driver / cache id / key: starting a new one" "a changed tag starts a new cache"
run bilinear NXGLUE_UPSCALER=bilinear
run lost -lost
has lost "ok: extpresent -lost" "the device-loss path"
# (HOST_ABI 45) screens: the port's default layout with the hotkeys, then each layout and a quarter turn by the rows
run scr_default -screens
has scr_default "ok: extpresent -screens stacked: layout, pixels, map, hotkeys, actions" "screens: the port's default, the hotkeys, the actions"
for l in side main large overlay sub; do
  run scr_$l -screens NXGLUE_SCREEN_LAYOUT=$l
  has scr_$l "ok: extpresent -screens $l: layout, pixels, map" "screens: layout $l"
done
run scr_rot90 -screens NXGLUE_SCREEN_ROTATE=90
has scr_rot90 "ok: extpresent -screens rot90: layout, pixels, map" "screens: a quarter turn"
# (HOST_ABI 46) the render size hint and the content part: the scale lever moving (F_SCALES) or held, two rows
run scale -scale NXGLUE_RESOLUTION=1080p GFXHOST_ADAPTIVE_LEVERS=scale,fps
has scale "ok: extpresent -scale 1080p: content part, hint, place" "scale: F_SCALES, 1080p"
has scale "scale lever moves" "scale: the hint line"
run scale_half -scale NXGLUE_RESOLUTION=50% GFXHOST_ADAPTIVE_LEVERS=scale,fps
has scale_half "ok: extpresent -scale 50%: content part, hint, place" "scale: F_SCALES, 50% of display"
run scale_held -scale -held NXGLUE_RESOLUTION=1080p GFXHOST_ADAPTIVE_LEVERS=scale,fps
has scale_held "ok: extpresent -scale 1080p held: content part, hint, place" "scale: no F_SCALES, the lever held"

# (HOST_ABI 47) HUD widgets: the port's default main + HUD with a table, then with none
run hud -hud
has hud "ok: extpresent -screens hud: layout, pixels, map, hotkeys" "hud: widgets, fade, hidden, map, R3, a live table"
run hud0 -hud EXTPRESENT_HUD_TABLE=0
has hud0 "ok: extpresent -screens hud0: layout, pixels, map" "hud: no table, the corner fallback"
# (HOST_ABI 51) HUD widget sets: set b from the first frame (by pixel, an INTEGER and a NO_TOUCH widget), hud_rects vs
# map_point, set a, set touch (side by side) with Both screens when needed on, then off
run hudset -hud EXTPRESENT_HUD_SET=1
has hudset "ok: extpresent -screens hudset: layout, pixels, map" "hud sets: masks by pixel, rects, a set layout"
run hudset_noexp -hud EXTPRESENT_HUD_SET=1 NXGLUE_SCREEN_HUD_EXPAND=0
has hudset_noexp "ok: extpresent -screens hudset: layout, pixels, map" "hud sets: Both screens when needed off"
# (HOST_ABI 48) an outside frame's temporal inputs and UI layer: ASR Quality (forced on: lavapipe is no class it is
# offered on) takes every frame with depth and vectors (no plain frame between); the row off: the plain path, the same UI
run temporal -temporal NXGLUE_UPSCALER_TEMPORAL=quality NXGLUE_DEBUG_TEST=upscaler_temporal_force=1
has temporal "ok: extpresent -temporal on: refusals, hint, UI layer, limit" "temporal: ASR on"
has temporal "[asr] context 64x32 -> 320x160" "temporal: ASR's context for the outside frame"
# (the frames with depth and vectors: up to the window shot check; the small frames after it have none: plain)
plain=$(sed -n '/ok: temporal: present 0/,/ok: temporal: the window shot/p' "$OUT/temporal.log" | grep -m1 -F "plain upscale this frame")
if [ -n "$plain" ]; then echo "FAIL: extpresent temporal: a plain frame ($plain)"; fail=1
else echo "ok: extpresent temporal: every frame with depth and vectors upscaled temporally"; fi
run temporal_off -temporal NXGLUE_UPSCALER_TEMPORAL=off
has temporal_off "ok: extpresent -temporal off: refusals, hint, UI layer, limit" "temporal: the row off"
# SGSR2 Quality (the Mali / Adreno default) with the preset ratio: the hint asks for the place / 1.5 (320 x 160 -> 213 x 107)
run temporal_sg -temporal NXGLUE_UPSCALER_TEMPORAL=sgsr2_quality NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,upscaler_temporal_force=1 NXGLUE_UPSCALER_TEMPORAL_RATIO=preset
has temporal_sg "ok: extpresent -temporal on: refusals, hint, UI layer, limit" "temporal: SGSR2 on"
has temporal_sg "[sgsr2] context 64x32 -> 320x160" "temporal: SGSR2's context for the outside frame"
has temporal_sg "[ext] hint: render 213x107" "temporal: the hint at the preset ratio"
# (HOST_ABI 48, HDR frames) an scRGB and an HDR10 frame with HDR output off: tone-mapped to SDR by the library
run hdr -hdr
has hdr "ok: extpresent -hdr: tone-mapped to SDR, refusals" "hdr: an scRGB frame, by pixel"
has hdr "[ext] HDR frame: colorspace 1, 64x32, paper 203 nits, tone-mapped to SDR" "hdr: the convert line"
run hdr10 -hdr10
has hdr10 "ok: extpresent -hdr10: tone-mapped to SDR, refusals" "hdr: an HDR10 frame, by pixel"
# (ext-hdr-post-float) an scRGB frame kept above paper white (GFXHOST_HDR_WIDE_TEST=1: as with HDR output on) through
# each post path: float images, RCAS / GSR 1 / the temporal upscalers on its tonemapped values, by pixel
WT="GFXHOST_HDR_WIDE_TEST=1"
for c in "fsr1 NXGLUE_UPSCALER=fsr1" "smaa NXGLUE_ANTIALIAS=smaa" "gsr1 NXGLUE_UPSCALER=gsr1" "bilinear NXGLUE_UPSCALER=bilinear NXGLUE_SHARPNESS=medium" \
         "asr NXGLUE_UPSCALER_TEMPORAL=quality NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,upscaler_temporal_force=1" \
         "sgsr2 NXGLUE_UPSCALER_TEMPORAL=sgsr2_quality NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,upscaler_temporal_force=1"; do
  set -- $c; n=hdrwide_$1; shift
  run $n -hdrwide $WT "$@"
  has $n "ok: extpresent -hdrwide: kept above paper white through the post passes" "hdrwide: $n by pixel"
  has $n "kept above paper white (HDR output)" "hdrwide: $n: the wide copy"
  has $n "(HDR frame above paper white: float images)" "hdrwide: $n: the post line"
done
has hdrwide_bilinear "bilinear rcas (HDR frame above paper white" "hdrwide: bilinear: the RCAS pass"
has hdrwide_fsr1 "fsr1 -> 320x160 (HDR frame above paper white" "hdrwide: fsr1: EASU + the RCAS pass"
has hdrwide_asr "[asr] output R16G16B16A16_SFLOAT" "hdrwide: asr: a float output"
has hdrwide_sgsr2 "[sgsr2] output R16G16B16A16_SFLOAT" "hdrwide: sgsr2: a float output"
exit $fail
