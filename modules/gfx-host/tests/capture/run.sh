#!/bin/sh
# The capture tests (docs/CAPTURE.md "Tests"), on lavapipe, headless (SDL offscreen): no game data, no window.
#   1. capture: tests/capture/synth (a clear, a compute pass writing vertex data, a textured triangle) under
#      GFXHOST_CAPTURE, 4 frames;
#   2. replay it twice: every frame must match the live run's digest exactly, and both replays each other;
#   3. the golden: the replayed digests against tests/capture/golden/synth.digest (exact on lavapipe;
#      GOLDEN_UPDATE=1 rewrites it after a reviewed change);
#   4. mutation, executor: the replay with the compute pass skipped (NXGLUE_DEBUG_TEST=skip_cs) must differ from the golden;
#   5. mutation, translator (MUTATE=1, a second core build): a copy of the tree with a one-line translator bug (TEXS
#      results' third and fourth registers swapped) must differ from the golden too;
#   6. the index: the golden replay recorded as green (capidx.py record / green), and impact of two paths;
#   7. the shader key (keytest): a normalized and an integer vertex format feeding a bit-moving VS loop translate
# differently and key differently (CONTRACTS §7);
#   8. BC textures (bctex.sh): every BC format natively and held decoded (NXGLUE_BC_DECODE=force).
#   9. the GPU overlap hazards (overlap.sh): a result read once after its fence wait, the CPU's rewrite after an early
#      wait, GPU-written indices drawn by the next submission.
#  10. decoded video as DMA-BUFs (movie.sh): renderer_upload_dmabuf against renderer_upload_nv12, releases, declines.
#  11. texture bookkeeping (bookkeep.sh): the microbench runs and the allocation trap reports (report only, R0).
#  12. an outside renderer's frames (extpresent.sh, gfxhost_vk_external.h): window pixels, wait / forget / limit.
#  13. texture pool slots of a finalized texture emptied through its slot list (texrefs.sh).
#  14. fences of a submitted list found through its sync chain (syncchain.sh).
#  15. the PICA200 renderer on the library's device and its two screens (picascreens.sh, gfxhost_pica.h G4).
# Exits 1 on any failure. Scratch output (the capture, PNGs, the mutant tree) in $OUT, default build/<arch>/capture/test.
# usage: [B=build/x86_64] [MUTATE=1] [GOLDEN_UPDATE=1] sh tests/capture/run.sh
# SPDX-License-Identifier: MIT
set -u
cd "$(dirname "$0")/../.."
B=${B:-build/$(uname -m)}
CB=$B/capture
OUT=${OUT:-$CB/test}
GOLD=tests/capture/golden/synth.digest
ICD=${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/lvp_icd.json}
[ -f "$ICD" ] || { echo "run.sh: no lavapipe ICD at $ICD (set VK_ICD_FILENAMES)"; exit 1; }
export VK_ICD_FILENAMES=$ICD SDL_VIDEODRIVER=offscreen
# the synthetic program's run settings: the replayer applies the same ones by default (tools/replay/replay.c)
export NXGLUE_DEBUG_TEST=whole_heap=1,replay_hidden=1,replay_window=320x180,sync_submit=1 NXGLUE_DEBUG_FEATURE=-scale,render_thread=0,sync_shaders=1
FAIL=0
fail() { echo "FAIL: $*"; FAIL=1; }
ok() { echo "ok: $*"; }
# (the core writes its caches relative to the working directory: each run in a fresh one)
fresh() { rm -rf "$OUT/run" && mkdir -p "$OUT/run"; }
ROOT=$(pwd)
rm -rf "$OUT" && mkdir -p "$OUT"

# 1. capture
fresh
(cd "$OUT/run" && GFXHOST_CAPTURE="$ROOT/$OUT" GFXHOST_CAPTURE_FRAMES=0..3 GFXHOST_CAPTURE_GAME=synth timeout 120 \
  "$ROOT/$CB/synth" 4) > "$OUT/capture.log" 2>&1 || fail "synth exited $? (see $OUT/capture.log)"
CAP=$OUT/synth-f0-3.nvcap
[ -f "$CAP" ] && ok "capture $(wc -c < "$CAP") bytes, $(grep -c '^proc' "$OUT/synth-f0-3.manifest.tsv") entry points" \
  || { fail "no capture written"; exit 1; }

replay() {  # <name> [replayer options]: the digests into $OUT/<name>.digest; returns the replayer's exit code
  n=$1; shift
  fresh
  (cd "$OUT/run" && timeout 120 "$ROOT/${REPLAY:-$CB/gfxhost_replay}" "$ROOT/$CAP" --write-golden "$ROOT/$OUT/$n.digest" "$@") \
    > "$OUT/$n.log" 2>&1
}
same() { [ -f "$1" ] && [ -f "$2" ] && [ "$(cut -d' ' -f1-5 "$1")" = "$(cut -d' ' -f1-5 "$2")" ]; }  # (frame, size, exact)

# 2. replay twice: each against the live digests in the capture, then each other
replay r1; rc=$?; [ $rc = 0 ] && ok "replay 1 matches the live run" || fail "replay 1 exit $rc (see $OUT/r1.log)"
replay r2; rc=$?; [ $rc = 0 ] && ok "replay 2 matches the live run" || fail "replay 2 exit $rc (see $OUT/r2.log)"
same "$OUT/r1.digest" "$OUT/r2.digest" && ok "replays agree (stable)" || fail "the two replays differ"

# 3. the golden
if [ "${GOLDEN_UPDATE:-0}" = 1 ]; then
  mkdir -p "$(dirname "$GOLD")" && cp "$OUT/r1.digest" "$GOLD" && echo "golden rewritten: $GOLD"
fi
if [ -f "$GOLD" ]; then
  replay golden --golden "$ROOT/$GOLD" --result "$ROOT/$OUT/golden.result"; rc=$?
  [ $rc = 0 ] && ok "golden $GOLD" || fail "golden $GOLD: exit $rc (see $OUT/golden.log)"
else
  fail "no golden at $GOLD (GOLDEN_UPDATE=1 writes it)"
fi

# 4. executor mutation: skip the compute pass (its texture coordinates stay 0: one texel over the triangle)
CS=$(sed -n 's/.*compute \([0-9a-f]*\) stores.*/\1/p' "$OUT/r1.log" | head -1)
[ -n "$CS" ] || CS=$(grep -o 'cs [0-9a-f]*' "$OUT/r1.log" | head -1 | cut -d' ' -f2)
if [ -n "$CS" ]; then
  replay skipcs --golden "$ROOT/$GOLD" --setting NXGLUE_DEBUG_TEST:skip_cs="$CS"; rc=$?
  [ $rc = 1 ] && ok "executor mutation (compute $CS skipped) flips the digest" || fail "executor mutation: exit $rc, want 1 (see $OUT/skipcs.log)"
else
  fail "executor mutation: no compute shader address in $OUT/r1.log"
fi

# 5. translator mutation (a second build of the core: minutes at -j4)
if [ "${MUTATE:-0}" = 1 ]; then
  M=$OUT/mutant
  mkdir -p "$M"
  for d in Makefile include src third_party tests tools util; do [ -e "$d" ] && cp -a "$d" "$M/"; done
  T=$M/src/nvn/maxwell/translate.c
  sed -i 's/int out\[4\] = {d0, d0 == RZ ? RZ : d0 + 1, d1, d1 == RZ ? RZ : d1 + 1};/int out[4] = {d0, d0 == RZ ? RZ : d0 + 1, d1 == RZ ? RZ : d1 + 1, d1};/' "$T"
  if cmp -s "$T" src/nvn/maxwell/translate.c; then
    fail "translator mutation: the TEXS line wasn't found (update the sed in run.sh)"
  else
    make -C "$M" -j"${JOBS:-4}" ${DEPS:+DEPS=$DEPS} B="$B" "$B/capture/gfxhost_replay" > "$OUT/mutant-build.log" 2>&1 \
      || fail "mutant build (see $OUT/mutant-build.log)"
    if [ -x "$M/$B/capture/gfxhost_replay" ]; then
      REPLAY=$M/$B/capture/gfxhost_replay replay mutant --golden "$ROOT/$GOLD"; rc=$?
      [ $rc = 1 ] && ok "translator mutation (TEXS d1 / d1 + 1 swapped) flips the digest" \
        || fail "translator mutation: exit $rc, want 1 (see $OUT/mutant.log)"
    fi
  fi
fi

# 6. the index (tools/capture/capidx.py) over the scratch folder: the golden run recorded as green, and which
#    captures a change touches (the translator: this one; the docs: none)
IDX="python3 tools/capture/capidx.py"
if [ -f "$OUT/golden.result" ] && $IDX record "$OUT/golden.result" --dir "$OUT" --device lavapipe > /dev/null &&
   $IDX green --dir "$OUT" | grep -q "^synth-f0-3	lavapipe	"; then ok "index: green recorded"; else fail "index: record / green"; fi
[ "$($IDX impact --dir "$OUT" -- src/nvn/maxwell/translate.c)" = synth-f0-3 ] && ok "index: a translator change touches synth-f0-3" \
  || fail "index: impact of the translator"
[ -z "$($IDX impact --dir "$OUT" -- docs/CAPTURE.md)" ] && ok "index: a docs change touches no capture" || fail "index: impact of docs"

# 7. the shader key separates vertex formats the shader reads differently (no GPU needed: the translator alone)
if "$CB/keytest" > "$OUT/keytest.log" 2>&1; then ok "shader key: UNORM and UINT input to a bit-moving VS loop key and translate apart"
else fail "shader key (see $OUT/keytest.log)"; sed -n '/^FAIL/p' "$OUT/keytest.log"; fi

# 8. BC textures natively and held decoded (tests/capture/bctex.sh: every BC format sampled per level / layer / slice,
#    readbacks bit-exact, the decoded copy and view rules)
if B=$B OUT=$OUT/bctex sh tests/capture/bctex.sh > $OUT/bctex.log 2>&1; then ok "BC textures: native and decoded (bctex)"
else fail "BC textures (see $OUT/bctex.log)"; grep "^FAIL" $OUT/bctex.log | head -5; fi

# 9. the GPU overlap hazards (tests/capture/overlap.sh)
if B=$B OUT=$OUT/overlap sh tests/capture/overlap.sh > $OUT/overlap.log 2>&1; then ok "GPU overlap hazards (overlap)"
else fail "GPU overlap hazards (see $OUT/overlap.log)"; grep "^FAIL" $OUT/overlap.log | head -5; fi

# 10. decoded video as DMA-BUFs (tests/capture/movie.sh: the NV12 upload's texels, the releases, the declined forms; a
#     SKIP line where there is no /dev/udmabuf or the device cannot import)
if B=$B OUT=$OUT/movie sh tests/capture/movie.sh > $OUT/movie.log 2>&1; then ok "movie DMA-BUF import (movie)$(grep -q ^SKIP $OUT/movie.log && echo ': SKIP '$(grep -m1 ^SKIP $OUT/movie.log | cut -c1-120))"
else fail "movie DMA-BUF import (see $OUT/movie.log)"; grep "^FAIL" $OUT/movie.log | head -5; fi
# 11. texture bookkeeping (tests/capture/bookkeep.sh): the microbench's cycle line and the allocation trap's report
if B=$B OUT=$OUT/bookkeep sh tests/capture/bookkeep.sh > $OUT/bookkeep.log 2>&1; then ok "texture bookkeeping (bookkeep): $(grep -m1 '^ok: alloc-trap' $OUT/bookkeep.log | cut -c5-120)"
else fail "texture bookkeeping (see $OUT/bookkeep.log)"; grep "^FAIL" $OUT/bookkeep.log | head -5; fi
# 12. an outside renderer's frames through the present path (tests/capture/extpresent.sh, CONTRACTS §1.40)
if B=$B OUT=$OUT/extpresent sh tests/capture/extpresent.sh > $OUT/extpresent.log 2>&1; then ok "outside renderer frames (extpresent)"
else fail "outside renderer frames (see $OUT/extpresent.log)"; grep "FAIL" $OUT/extpresent.log | head -5; fi
# 13. texture pool slots of a finalized texture emptied through its slot list (tests/capture/texrefs.sh)
if B=$B OUT=$OUT/texrefs sh tests/capture/texrefs.sh > $OUT/texrefs.log 2>&1; then ok "texture pool slots of a finalized texture emptied through its slot list (texrefs)"
else fail "texture pool slots of a finalized texture emptied through its slot list (see $OUT/texrefs.log)"; grep "^FAIL" $OUT/texrefs.log | head -5; fi

# 11. fences of a submitted list found through its sync chain (tests/capture/syncchain.sh)
if B=$B OUT=$OUT/syncchain sh tests/capture/syncchain.sh > $OUT/syncchain.log 2>&1; then ok "fences of a submitted list found through its sync chain (syncchain)"
else fail "fences of a submitted list found through its sync chain (see $OUT/syncchain.log)"; grep "^FAIL" $OUT/syncchain.log | head -5; fi
# 15. the PICA200 renderer on the library's device and its two screens (tests/capture/picascreens.sh, CONTRACTS §1.48)
if B=$B OUT=$OUT/picascreens sh tests/capture/picascreens.sh > $OUT/picascreens.log 2>&1; then ok "PICA200 renderer and its two screens (picascreens)"
else fail "PICA200 renderer and its two screens (see $OUT/picascreens.log)"; grep "FAIL" $OUT/picascreens.log | head -5; fi
# 16. movie colour words: each matrix / range through the NV12 pass (tests/capture/movcolour.sh)
if B=$B OUT=$OUT/movcolour sh tests/capture/movcolour.sh > $OUT/movcolour.log 2>&1; then ok "movie colour words (movcolour)"
else fail "movie colour words (see $OUT/movcolour.log)"; grep "^FAIL" $OUT/movcolour.log | head -5; fi

[ $FAIL = 0 ] && echo "capture tests: PASS" || echo "capture tests: FAIL"
exit $FAIL
