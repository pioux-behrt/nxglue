#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/frametrace-report.sh: report on an NXGLUE_DEBUG_LOG=frametrace=<path> trace (src/nvn/slowframe.h: one CSV row per
# presented frame). Idea from SuperWonders' perf suite (MIT; reimplemented from its description, no code taken).
#   frametrace-report.sh <trace.csv> [--skip-s 40] [--win-s 60|full] [--worst 10] [--baseline <base.csv>]
# Prints: frames, avg fps, 1% and 0.1% low (fps of the mean of the slowest 1% / 0.1% frame times), frame ms
# p50/p90/p99/p99.9/max, mean frame ms (the G4 per-frame number: tools/g4-metric.py vk over the same window gives the
# same within a few percent), hitch counts (over 25/33/50/100 ms, and per minute), stalls (frames over 2x the median
# and over 25 ms) with a cause each, the worst stalls, and the worst 10 s window.
# Causes (the largest share of the stall's time): pipeline_build (pipelines + programs + shader translation), gpu_wait,
# game_logic_cpu (game thread CPU), replay_cpu (render thread CPU), game_waits_replay (game thread waiting for the
# render thread), pacing (vsync / pacer wait; game_asked_30fps when the game's present interval was 2 or more),
# swapchain (the present call); when none is 30% of the frame: page_faults (major faults), upload (over 1 MB of
# textures), else unaccounted.
# --baseline: the same for a baseline trace and a compare; exit 1 when the trace is worse: 1% or 0.1% low more than 5%
# lower, or more >50 ms frames or stalls per minute (more than 1.25x the baseline's rate + 0.5 a minute). Exit 2: usage.
# POSIX sh + awk + sort (no gawk, no Python: it runs on the boards too).
set -e
usage() { sed -n '4,5p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TRACE=$1; shift
SKIP=40 WIN=60 WORST=10 BASE=
while [ $# -gt 0 ]; do
    case $1 in
        --skip-s) SKIP=$2; shift 2 ;;
        --win-s) WIN=$2; shift 2 ;;
        --worst) WORST=$2; shift 2 ;;
        --baseline) BASE=$2; shift 2 ;;
        *) usage ;;
    esac
done
[ -r "$TRACE" ] || { echo "frametrace-report: cannot read $TRACE" >&2; exit 2; }
[ -z "$BASE" ] || [ -r "$BASE" ] || { echo "frametrace-report: cannot read $BASE" >&2; exit 2; }
TMP=$(mktemp -d "${TMPDIR:-/tmp}/ftrep.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

# stats <trace> <tag>: key=value lines on stdout (and the worst-stall / window lines when tag is "show")
stats() {
    # the window's rows, header names kept
    awk -F, -v skip="$SKIP" -v win="$WIN" '
        /^#/ { next }
        !hdr { hdr = 1; print; next }
        { if (t0 == "") t0 = $2 + skip * 1000
          if ($2 < t0) next
          if (win != "full" && $2 > t0 + win * 1000) next
          print }' "$1" > "$TMP/w.csv"
    [ "$(wc -l < "$TMP/w.csv")" -gt 2 ] || { echo "frametrace-report: no frames in the window of $1" >&2; exit 2; }
    tail -n +2 "$TMP/w.csv" | cut -d, -f3 | sort -g > "$TMP/ms.txt"
    awk '{ v[NR] = $1; s += $1 }
        function pct(p,  i) { i = int(p * NR + 0.999999); if (i < 1) i = 1; if (i > NR) i = NR; return v[i] }
        function low(p,  k, i, t) { k = int(NR * p); if (k < 1) k = 1; t = 0; for (i = NR - k + 1; i <= NR; i++) t += v[i]; return 1000 / (t / k) }
        END { printf "n=%d\nsum_ms=%.3f\nmean_ms=%.3f\np50=%.2f\np90=%.2f\np99=%.2f\np999=%.2f\nmax=%.2f\nlow1=%.2f\nlow01=%.2f\n",
                     NR, s, s / NR, pct(.5), pct(.9), pct(.99), pct(.999), v[NR], low(.01), low(.001) }' "$TMP/ms.txt" > "$TMP/s.txt"
    med=$(sed -n 's/^p50=//p' "$TMP/s.txt")
    awk -F, -v med="$med" -v show="$2" -v worst="$WORST" '
        NR == 1 { for (i = 1; i <= NF; i++) c[$i] = i; next }
        function f(n) { return $(c[n]) + 0 }
        { ms = f("frame_ms"); t = f("t_ms")
          if (ms > 25) h25++; if (ms > 33.4) h33++; if (ms > 50) h50++; if (ms > 100) h100++
          # the 10 s windows (by row time)
          wi = int(t / 10000); wsum[wi] += ms; wn[wi]++; if (wfirst == "") wfirst = wi; wlast = wi
          if (ms > 2 * med && ms > 25) {
              stalls++; wst[wi]++
              b["pipeline_build"] = f("pipe_ms") + f("prog_ms") + f("shader_ms"); b["gpu_wait"] = f("gpu_wait_ms")
              b["game_logic_cpu"] = f("game_cpu_ms"); b["replay_cpu"] = f("render_cpu_ms")
              b["game_waits_replay"] = f("queue_wait_ms"); b["swapchain"] = f("present_ms")
              b[f("interval") >= 2 ? "game_asked_30fps" : "pacing"] = f("pace_wait_ms")
              best = ""; bv = -1
              for (k in b) if (b[k] > bv) { bv = b[k]; best = k }
              if (bv < 0.3 * ms) best = f("majflt") > 0 ? "page_faults" : f("upload_kb") > 1024 ? "upload" : "unaccounted"
              cause[best]++
              line = sprintf("  frame %d t=%.1fs %.1f ms: %s (game cpu %.1f, render cpu %.1f, gpu wait %.1f, queue wait %.1f, pace %.1f, present %.1f, builds %d/%.1f ms, upload %d KB, majflt %d)",
                  f("frame"), t / 1000, ms, best, f("game_cpu_ms"), f("render_cpu_ms"), f("gpu_wait_ms"), f("queue_wait_ms"), f("pace_wait_ms"),
                  f("present_ms"), f("pipes") + f("progs") + f("shaders"), b["pipeline_build"], f("upload_kb"), f("majflt"))
              delete b
              # keep the worst N (insertion into a small sorted list)
              for (i = 1; i <= worst; i++) if (!(i in wms) || ms > wms[i]) break
              if (i <= worst) { for (j = worst; j > i; j--) if ((j - 1) in wms) { wms[j] = wms[j - 1]; wl[j] = wl[j - 1] } wms[i] = ms; wl[i] = line }
          }
          tsum += ms }
        END {
          mins = tsum / 60000; if (mins <= 0) mins = 1e-9
          printf "h25=%d\nh33=%d\nh50=%d\nh100=%d\nstalls=%d\nmins=%.4f\nh50pm=%.3f\nstallspm=%.3f\n", h25, h33, h50, h100, stalls, mins, h50 / mins, stalls / mins
          s = ""; for (k in cause) s = s sprintf(" %s %d", k, cause[k]); printf "causes=%s\n", s
          if (show == "show") {
              for (i = 1; i <= worst; i++) if (i in wl) print wl[i] > "/dev/stderr"
              bw = ""; bm = -1; mx = 0
              for (w = wfirst; w <= wlast; w++) if (wn[w] > mx) mx = wn[w]
              # (whole windows only: a part window at either end has under half the frames)
              for (w = wfirst; w <= wlast; w++) if (wn[w] >= mx / 2 && wsum[w] / wn[w] > bm) { bm = wsum[w] / wn[w]; bw = w }
              if (bw != "") printf "  worst 10 s window: t=%d..%d s, mean %.2f ms (%.1f fps), %d stalls\n", bw * 10, bw * 10 + 10, bm, 1000 / bm, wst[bw] > "/dev/stderr"
          } }' "$TMP/w.csv" >> "$TMP/s.txt" 2> "$TMP/lines.txt"
    cat "$TMP/s.txt"
}
get() { sed -n "s/^$1=//p" "$2"; }

stats "$TRACE" show > "$TMP/t.kv"
cp "$TMP/lines.txt" "$TMP/t.lines"
k=$TMP/t.kv
echo "trace $TRACE (window: skip ${SKIP}s, ${WIN}${WIN:+$( [ "$WIN" = full ] || echo s)})"
awk -v n="$(get n $k)" -v s="$(get sum_ms $k)" 'BEGIN { printf "frames %d over %.1f s: avg %.2f fps\n", n, s / 1000, n / (s / 1000) }'
echo "1% low $(get low1 $k) fps, 0.1% low $(get low01 $k) fps"
echo "frame ms: mean $(get mean_ms $k), p50 $(get p50 $k), p90 $(get p90 $k), p99 $(get p99 $k), p99.9 $(get p999 $k), max $(get max $k)"
echo "hitches: >25 ms $(get h25 $k), >33 ms $(get h33 $k), >50 ms $(get h50 $k) ($(get h50pm $k)/min), >100 ms $(get h100 $k)"
echo "stalls (>2x median and >25 ms): $(get stalls $k) ($(get stallspm $k)/min); causes:$(get causes $k)"
[ ! -s "$TMP/t.lines" ] || { echo "worst stalls:"; cat "$TMP/t.lines"; }

[ -n "$BASE" ] || exit 0
stats "$BASE" quiet > "$TMP/b.kv"
b=$TMP/b.kv
echo "baseline $BASE"
printf '%-22s %12s %12s\n' metric baseline trace
for m in low1:"1% low fps" low01:"0.1% low fps" mean_ms:"mean frame ms" p99:"p99 frame ms" h50pm:">50 ms per min" stallspm:"stalls per min"; do
    key=${m%%:*}; name=${m#*:}
    printf '%-22s %12s %12s\n' "$name" "$(get $key $b)" "$(get $key $k)"
done
awk -v bl1="$(get low1 $b)" -v tl1="$(get low1 $k)" -v bl01="$(get low01 $b)" -v tl01="$(get low01 $k)" \
    -v bh="$(get h50pm $b)" -v th="$(get h50pm $k)" -v bs="$(get stallspm $b)" -v ts="$(get stallspm $k)" 'BEGIN {
    w = ""
    if (tl1 < 0.95 * bl1) w = w " 1%-low"
    if (tl01 < 0.95 * bl01) w = w " 0.1%-low"
    if (th > 1.25 * bh + 0.5) w = w " >50ms-rate"
    if (ts > 1.25 * bs + 0.5) w = w " stall-rate"
    if (w != "") { print "verdict: WORSE (" substr(w, 2) ")"; exit 1 }
    print "verdict: not worse" }'
