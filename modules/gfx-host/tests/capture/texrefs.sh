#!/bin/sh
# tests/capture/texrefs.sh: tests/capture/texrefs (make test-texrefs; tests/capture/run.sh step 10) on lavapipe or the
# ICD VK_ICD_FILENAMES names: a finalized texture's pool slots emptied through its own slot list (objects.c slot_ref,
# cache-audit-20261125 fix 1), with NXGLUE_DEBUG_TEST=texref_check=1 (FATAL if a slot still names it). Two runs:
#   keep0   NXGLUE_DEBUG_FEATURE=tex_slot_keep=0: every texture ends at its finalize: A..G each "in N texture pool slot(s)"
#   keep    the default (kept for their slots): only G ends, when H is made over its memory: "64x64 ... in 2"
# (NXGLUE_DEBUG_FEATURE=tex_end_at_present=0: the fixture presents no frame, so an end held for the next present never ran.)
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-texrefs}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "texrefs.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1,texref_check=1 \
       NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1,tex_end_at_present=0
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, env
  d="$OUT/$1"; mkdir -p "$d"
  (cd "$d" && env $2 timeout 120 "$ROOT/$B/capture/texrefs" -v) > "$d/run.log" 2>&1
  rc=$?
  [ $rc = 0 ] || { echo "FAIL: texrefs $1 exited $rc (see $d/run.log)"; grep -m3 -E "FATAL|TEXREF" "$d/run.log"; fail=1; }
}
want() {  # name, size, slots
  if grep -q "texture $2x$2 fmt .* finalized while in $3 texture pool slot(s): emptied" "$OUT/$1/run.log"; then echo "ok: $1: $2x$2 emptied in $3 slot(s)"
  else echo "FAIL: $1: no '$2x$2 ... finalized while in $3 texture pool slot(s)' line (see $OUT/$1/run.log)"; fail=1; fi
}
run keep0 NXGLUE_DEBUG_FEATURE=$NXGLUE_DEBUG_FEATURE,tex_slot_keep=0
want keep0 16 3; want keep0 24 1; want keep0 32 1; want keep0 40 6; want keep0 48 1; want keep0 56 1; want keep0 64 2
run keep ""
want keep 64 2
for s in 16 24 32 40 48 56; do
  ! grep -q "texture ${s}x${s} fmt .* finalized while in" "$OUT/keep/run.log" || { echo "FAIL: keep: ${s}x${s} ended though kept"; fail=1; }
done
[ $fail = 0 ] && echo "ok: texrefs: every finalized texture's slots emptied through its slot list" || exit 1
