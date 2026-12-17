#!/bin/sh
# tests/capture/overlap.sh: tests/capture/overlap (make test-overlap; tests/capture/run.sh step 9) on lavapipe or the
# ICD VK_ICD_FILENAMES names. The GPU overlap's hazards, each case in the heap modes the device gives: the default
# (device policy), gmem copies (NXGLUE_DEBUG_TEST=no_host_import=1) and pool regions read in place (NXGLUE_DEBUG_FEATURE=region_import=1),
# with the overlap forced on and off (NXGLUE_DEBUG_FEATURE=gpu_overlap), on the render thread. NXGLUE_DEBUG_TEST=whole_heap (debug only,
# unsupported) is not run: there the CPU's index writes after an early wait reach draws still queued (mirror-cpu).
#   raw         a result read once after its fence wait (invalidated first) is exact; negative control:
#               NXGLUE_DEBUG_FEATURE=overlap_readonce=0 must read one frame old (a warning, not a failure, if the GPU was never behind)
#   war         the CPU's uniform word rewritten after an early wait does not reach the frame before
#   war-ldg     the same, the compute reading the word as global memory through its address in the driver constants
#               (the gmem copies take the dispatch's uniform buffers at record time; NXGLUE_DEBUG_TEST=whole_heap=1, unsupported and
#               not run here, reads them in place and fails)
#   mirror      indices the GPU wrote (compute, ClearBuffer) are drawn by the next submission (overlap off and on)
#   mirror-cpu  the same draw path with CPU-written indices (control)
#   ring        CPU-written indices in two slots on one page, the next frame's written right after a submit (the
#               translation of that frame racing the write); ring-track: the same with the fixture's own page write
#               tracking (region mirrors in write-tracking mode)
#   event       a GPU-signalled event (nvnCommandBufferSignalEvent) polled after the frame wait (overlap off and on)
#   tex         a texture in the pool changed in place by the CPU where a sampled check does not look, with the
#               fixture's page write tracking; tex-notrack (no tracking): reported, not checked (the periodic full
#               hash, 120 frames, is the only net there)
# raw also fails a read made every frame that is more than one frame old.
# OVERLAP_BUSY (default 8; 1 on lavapipe): the busy dispatch's height, 65535 x n groups.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-overlap}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "overlap.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
case $ICD in *lvp*) BUSY=${OVERLAP_BUSY:-1};; *) BUSY=${OVERLAP_BUSY:-8};; esac
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180 NXGLUE_DEBUG_FEATURE=-scale,sync_shaders=1,region_mirror=1
# run.sh step 9 runs this with its synth settings exported: the whole heap (unsupported here, see above) and the
# render thread off would override the modes below
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, env, case, expect (ok | neg)
  d="$OUT/$1"; mkdir -p "$d"
  (cd "$d" && env $2 timeout 300 "$ROOT/$B/capture/overlap" --$3 --busy $BUSY -v) > "$d/run.log" 2>&1
  rc=$?
  if [ "$4" = neg ]; then
    if [ $rc = 0 ]; then echo "WARN: overlap $1: the negative control read exact results (the GPU was never behind)"
    else echo "$1: negative control: $(grep -a -m1 '^FAIL' "$d/run.log")"; fi
    return
  fi
  if [ "$4" = info ]; then echo "$1 (not checked): rc $rc, $(grep -aE -m1 '^(ok|FAIL): (overlap: )?tex' "$d/run.log")"; return; fi
  grep -aE '^(ok|FAIL)' "$d/run.log" | head -4 | sed "s/^/$1: /"
  [ $rc = 0 ] && grep -aq '^ok: overlap' "$d/run.log" || { echo "FAIL: overlap $1 exited $rc (see $d/run.log)"; fail=1; }
}
for h in default copies regimp; do
  case $h in default) H=;; copies) H="NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,no_host_import=1";; regimp) H="NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,region_import=1";; esac
  run raw-$h "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=1" raw ok
  run war-$h "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=1" war ok
  run war-ldg-$h "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=1" war-ldg ok
  for o in 0 1; do
    run mirror-$h-ov$o "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=$o" mirror ok
    run mirror-cpu-$h-ov$o "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=$o" mirror-cpu ok
    run ring-$h-ov$o "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=$o" ring ok
    run ring-track-$h-ov$o "$H NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=$o" "ring --track" ok
  done
done
for o in 0 1; do
  run event-ov$o "NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=$o" event ok
  run tex-ov$o "NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=$o" "tex --track" ok
done
run tex-notrack "NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=1" tex info
run raw-neg "NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,gpu_overlap=1,overlap_readonce=0" raw neg
[ $fail = 0 ] && echo "ok: GPU overlap hazards: read once, CPU rewrite (uniform, global), GPU-written indices, index ring, events, texture change ($BUSY)"
exit $fail
