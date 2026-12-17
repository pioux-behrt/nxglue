#!/bin/sh
# tests/capture/cmdarena.sh: tests/capture/cmdarena (make test-cmdarena, built with AddressSanitizer) on lavapipe or the
# ICD VK_ICD_FILENAMES names: the host command arenas' lifetimes (GFXHOST_CMD_ARENA=1, cmdbuf.c), with the render
# thread off (an arena let go is freed at once) and on (freed once the queue is past it). A use after free is an ASan
# report and fails the run.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)/asan}
OUT=${OUT:-$B/capture/test-cmdarena}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "cmdarena.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180 \
       NXGLUE_DEBUG_FEATURE=-scale,sync_shaders=1 GFXHOST_CMD_ARENA=1
# (leaks: the driver's own at exit are not ours; the test checks reads of freed memory)
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=0:halt_on_error=1}
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, env
  d="$OUT/$1"; mkdir -p "$d"
  (cd "$d" && env $2 timeout 120 "$ROOT/$B/capture/cmdarena" -v) > "$d/run.log" 2>&1
  rc=$?
  grep -E '^(ok|FAIL)' "$d/run.log" | sed "s/^/$1: /"
  if grep -q "ERROR: AddressSanitizer" "$d/run.log"; then
    echo "FAIL: cmdarena $1: $(grep -m1 'ERROR: AddressSanitizer' "$d/run.log" | sed 's/^==[0-9]*==//')"
    grep -m4 -E '^    #[0-9]+ .* in ' "$d/run.log" | sed 's/^/    /'
    fail=1; return
  fi
  [ $rc = 0 ] || { echo "FAIL: cmdarena $1 exited $rc (see $d/run.log)"; grep -m3 FATAL "$d/run.log"; fail=1; return; }
  grep -q '^ok: cmdarena: every list' "$d/run.log" || { echo "FAIL: cmdarena $1: no verdict line (see $d/run.log)"; fail=1; }
}
run direct "NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,render_thread=0"
run thread "NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,render_thread=1"
[ $fail = 0 ] && echo "ok: cmdarena: arena lifetimes, render thread off and on, no use after free" || { echo "FAIL: cmdarena"; exit 1; }
