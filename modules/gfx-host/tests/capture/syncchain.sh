#!/bin/sh
# tests/capture/syncchain.sh: tests/capture/syncchain (make test-syncchain; tests/capture/run.sh) on lavapipe or the ICD
# VK_ICD_FILENAMES names, on the render thread (rq_submit's prescan runs there only): a submitted list's fences found
# through its sync chain (cmdbuf.c / rqueue.c, cache-audit-20261125 fix 2) with GFXHOST_PRESCAN_CHECK=1 (each submit also
# walked: FATAL when they differ). Runs: records in the game's command memory (the default), in host arenas
# (GFXHOST_CMD_ARENA=1), and the walk only (GFXHOST_PRESCAN_WALK=1, the old path: the same syncs signalled).
# SPDX-License-Identifier: MIT
B=${B:-build/$(uname -m)}
OUT=${OUT:-$B/capture/test-syncchain}
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "syncchain.sh: no ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180 \
       NXGLUE_DEBUG_FEATURE=-scale,sync_shaders=1
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"
fail=0
run() {  # name, env, check (1: the check line must be there)
  d="$OUT/$1"; mkdir -p "$d"
  (cd "$d" && env $2 timeout 120 "$ROOT/$B/capture/syncchain" -v) > "$d/run.log" 2>&1
  rc=$?
  grep -E '^(ok|FAIL)' "$d/run.log" | sed "s/^/$1: /"
  [ $rc = 0 ] || { echo "FAIL: syncchain $1 exited $rc (see $d/run.log)"; grep -m3 -E "FATAL|PRESCAN" "$d/run.log"; fail=1; return; }
  [ "$3" != 1 ] || grep -q 'GFXHOST_PRESCAN_CHECK: .* submits checked, chains = walk' "$d/run.log" ||
    { echo "FAIL: $1: no prescan check line (see $d/run.log)"; fail=1; }
}
run guestmem "GFXHOST_PRESCAN_CHECK=1" 1
run arena "GFXHOST_PRESCAN_CHECK=1 GFXHOST_CMD_ARENA=1" 1
run walk "GFXHOST_PRESCAN_WALK=1" 0
[ $fail = 0 ] && echo "ok: syncchain: sync chains = the record walk, in guest memory and in arenas" || exit 1
