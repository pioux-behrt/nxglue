#!/bin/sh
# tests/capture/indirect.sh: tests/capture/indirect on lavapipe (make test-indirect). Each case runs twice: as is (the
# GPU paths) and with NXGLUE_DEBUG_FEATURE=indirect=0 (the CPU paths, waiting where the GPU wrote the counts); both must give the
# same words. Dispatches: gmem copies (the default per-pool main line) and the whole heap. Draws: the whole heap only
# (the fragment counter's RED needs it), skipped where the driver has no host memory import.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-indirect}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "indirect.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, env, args
  d="$OUT/$1"; mkdir -p "$d"
  (cd "$d" && env $2 timeout 120 "$ROOT/$B/capture/indirect" $3 -v) > "$d/run.log" 2>&1
  rc=$?
  if [ "$4" = heap ] && grep -q "no host memory import here" "$d/run.log"; then
    echo "SKIP: indirect $1: this driver has no host memory import"; return; fi
  grep -E '^(ok|FAIL)' "$d/run.log" | sed "s/^/$1: /"
  [ $rc = 0 ] && grep -q '^ok: indirect' "$d/run.log" || { echo "FAIL: indirect $1 exited $rc (see $d/run.log)"; fail=1; }
  for l in $5; do  # (the paths taken: exec.c ind_count's first-use lines; "-" before a path: must not appear)
    case $l in -*) ! grep -q "indirect: first $(echo ${l#-} | tr _ " ")" "$d/run.log" || { echo "FAIL: indirect $1: took the ${l#-} path"; fail=1; } ;;
               *) grep -q "indirect: first $(echo $l | tr _ " ")" "$d/run.log" || { echo "FAIL: indirect $1: no $l path"; fail=1; } ;; esac
  done
}
G="dispatch_on_the_GPU buffer_clear_on_the_GPU" C="-dispatch_on_the_GPU -buffer_clear_on_the_GPU -draw_on_the_GPU"
run dispatch-copies "NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,no_host_import=1" --dispatch "" "$G dispatch_read_on_the_CPU"
run dispatch-copies-cpu "NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,no_host_import=1 NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,indirect=0" --dispatch "" "$C"
run dispatch-heap "NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,whole_heap=1 NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gmem_mirror=0" --dispatch heap "$G"
run dispatch-heap-cpu "NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,whole_heap=1 NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gmem_mirror=0,indirect=0" --dispatch heap "$C"
run draw-heap "NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,whole_heap=1 NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gmem_mirror=0" --draw heap "draw_on_the_GPU draw_read_on_the_CPU"
run draw-heap-cpu "NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,whole_heap=1 NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gmem_mirror=0,indirect=0" --draw heap "$C"
[ $fail = 0 ] && echo "ok: indirect draws, dispatches and buffer clears (GPU and CPU paths)"
exit $fail
