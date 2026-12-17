#!/bin/sh
# tests/capture/redatom.sh: tests/capture/redatom on lavapipe (make test-redatom). Run 1: the guest heap imported
# (NXGLUE_DEBUG_TEST=whole_heap=1: the main line copies per-pool regions otherwise), the five words as redatom.c lists. Run 2: NXGLUE_DEBUG_TEST=no_host_import=1 (gmem copies): the
# fragment program fails by name, the words stay. The exit code is each run's verdict; the logs are checked too.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-redatom}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "redatom.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT/heap" "$OUT/copies"
(cd "$OUT/heap" && NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,whole_heap=1 timeout 120 "$ROOT/$B/capture/redatom" -v) > "$OUT/heap/run.log" 2>&1
rc=$?
if grep -q "no host memory import here" "$OUT/heap/run.log"; then  # (run 1 needs VK_EXT_external_memory_host: RADV has it, some lavapipe builds do not)
  echo "SKIP: redatom: this driver has no host memory import (run with VK_ICD_FILENAMES=<RADV ICD>)"; exit 0; fi
grep -E '^(ok|FAIL)' "$OUT/heap/run.log"
[ $rc = 0 ] || { echo "FAIL: redatom exited $rc (see $OUT/heap/run.log)"; exit 1; }
grep -q '^ok: redatom: count' "$OUT/heap/run.log" || { echo "FAIL: no ok line (see $OUT/heap/run.log)"; exit 1; }
(cd "$OUT/copies" && NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,no_host_import=1 timeout 120 "$ROOT/$B/capture/redatom" --copies -v) > "$OUT/copies/run.log" 2>&1
rc=$?
grep -E '^(ok|FAIL)' "$OUT/copies/run.log"
[ $rc = 0 ] || { echo "FAIL: redatom --copies exited $rc (see $OUT/copies/run.log)"; exit 1; }
grep -q 'red: graphics stage with gmem copies' "$OUT/copies/run.log" ||
  { echo "FAIL: no fail-by-name line for the copies (see $OUT/copies/run.log)"; exit 1; }
echo "ok: with gmem copies the fragment program failed by name"
