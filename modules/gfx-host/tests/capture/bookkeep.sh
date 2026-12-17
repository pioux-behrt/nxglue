#!/bin/sh
# tests/capture/bookkeep.sh: tests/capture/bookkeep on lavapipe (make test-bookkeep; part of test-capture): the texture
# bookkeeping microbench runs (its cycle line), and the allocation trap reports (GFXHOST_ALLOC_TRAP=report, the R0
# rule's report-only phase; research/optimization-rereview-20261125.md 2b.6). Board runs: VK_ICD_FILENAMES unset.
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-bookkeep}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "bookkeep.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1,tex_end_at_present=0 \
 NXGLUE_DEBUG_TUNE=tex_free_delay=0 \
       GFXHOST_ALLOC_TRAP=${GFXHOST_ALLOC_TRAP:-report}
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT/run"
(cd "$OUT/run" && timeout 300 "$ROOT/$B/capture/bookkeep" ${BOOKKEEP_ARGS:-100 64}) > "$OUT/run.log" 2>&1
rc=$?
grep -E '^(bookkeep|alloc-trap|ok|FAIL)' "$OUT/run.log"
[ $rc = 0 ] || { echo "FAIL: bookkeep exited $rc (see $OUT/run.log)"; exit 1; }
grep -q '^bookkeep: .* median [0-9]* ns' "$OUT/run.log" || { echo "FAIL: no bookkeep cycle line (see $OUT/run.log)"; exit 1; }
grep -q '^ok: alloc-trap' "$OUT/run.log" || { echo "FAIL: no alloc-trap verdict (see $OUT/run.log)"; exit 1; }
echo "ok: bookkeep"
