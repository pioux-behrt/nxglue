// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/output_scale.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Output resolution, shared by the Metal and Vulkan backends (each calls output_scale() once per presented frame).
// Render targets the game sizes for the Switch's 1920x1080 screen are allocated at (sx, sy) times their size; the
// image is then drawn into (vx, vy, vw, vh) of the window. Display > Resolution (gfxhost__option(GFXHOST_OPT_RES_MODE)),
// each choice names the scene lines E the player gets (the render-scale model, CONTRACTS §1.29, res_model.c):
//   Console        the game's docked size, scaled so its UI fills the window (default on integrated GPUs; the old
//                  "Match display" picture)
//   Match display  the scene at the window's own lines (default on discrete GPUs)
//   540p .. 4320p  fixed lines (1x .. 8x of v0.2.x: N x 1080 lines; the integrated-GPU "1x = 720" rule is gone);
//                  capped to the GPU's 16384-pixel texture limit for the largest scalable target
//   75% / 50% / 25%  of Match display (scaled up to the window - with MetalFX on macOS when chosen)
// Adaptive performance's render scale lever (the old Dynamic choice; adaptive.c) lowers the row's choice in steps
// while the GPU can't hold the paced rate and raises it again when it can. The render targets stay allocated at the
// row's size (ax, ay) and the frame is drawn into their top-left part at (sx, sy): no reallocation at a step, so no
// hitch (each step reallocated every screen-sized texture before: ~325 ms on an M3 Max, seconds at 4K, issue #100).
// A port's GFXHOST_OPT_RES_MODE of 9 (the v0.2.1 Dynamic) is the Auto split with the scale lever on.
// Test overrides: NXGLUE_DEBUG_TEST=scale=<f> (render height = 1080 x f), NXGLUE_DEBUG_TEST=wide_test=<f> (forced shape),
// NXGLUE_DEBUG_TEST=dyn_test=<f> (the lever pinned at factor f of the allocation: shots at a fixed part), NXGLUE_DEBUG_TEST=dyn_start=<f>
// (the lever starts at factor f).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "output_scale.h"
#include "aspect_layout.h"
#include "game_size.h"
#include "adaptive.h"
#include "gfxhost_drs.h"
#include "host.h"  // (last: gfx-host host services)

#define MAX_TEX 16384.0

// The game's own dynamic resolution (tools/patches.py GAME_DYNRES_SITE) is off: the resolution is the one chosen here,
// and only our Dynamic changes it. The setting is the library's game_dynamic_resolution (NXGLUE_GAME_DYNAMIC_RESOLUTION,
// include/gfxhost_drs.h, drs_watch.c): on, the game lowers its
// main pass itself, and the library's Dynamic resolution and Adaptive scale step aside (one controller only).
int rt_game_dynres(void) { return !gfxhost_game_drs_off(); }

// The render scale lever of Adaptive performance (adaptive.c, CONTRACTS §1.33; was the Resolution row's "Dynamic"):
// a factor on the Resolution row's scale, from the floor to 1 in coarse 0.1 steps. The floor: 1/3 of the row's scene
// lines, but never under 540 lines (half the Switch's 1080): a 1080p window 0.50 (960x540), 1440 lines 0.375, 4K and
// up 1/3 (1280x720 at 4K, still 1440 lines at 8K); 540 lines or less: no scaling (issue #205).
// It holds a resolution and changes only when it must: down when 3 of the last 4 half seconds were over budget or
// they averaged over 95% of it (1 s in a row when frames miss the paced rate outright), straight to where the last
// second's frame is predicted to fit with room; up one step after 5 s in a row (no load spikes in it) with that step
// predicted to fit with room, at least 5 s after the last change, and the wait before a raise doubles each time a
// raise is undone within 30 s (up to a minute; reset after a calm minute).
// It reacts to the GPU only: a lower resolution doesn't help a frame the CPU / the game made slow (a level streaming
// in, a shader compiling). With GPU times (Vulkan's timestamps, Metal's command buffers) it goes by those alone.
// Without, by the frame times with the spikes left out: the mean of the half second's frames up to 3x their median.
// NXGLUE_DEBUG_TEST=dyn_no_gpu=1: ignore the GPU times (tests the frame-time path).
//
// The GPU time has two parts: the game's (G, scales with the factor: about its area) and the window step's (W: the
// image drawn into the window - upscale, SMAA - and the menu: depends on the window's size only). The budget is for
// G + W: 87% of the period presents are paced at (the frame-rate lever's rung, fps_target.c; 60 Hz when the port
// paces itself). A raise must be predicted to fit with room to spare (G x (new / old)^2 with 25% on top, + W), and a
// step down goes straight to where G + W is predicted to fit with that same room (at most 0.3 at once).
// The old private 30 / 20 fps hold is gone: the frame-rate ladder's rungs are the slower rates now, and the arbiter
// hands over to them once the floor has sat over budget for 1.5 s. For that hand-over and for a rung raise, the
// G + W at the floor is predicted from the last two factors measured (G = a + b x factor^2: part of G does not
// scale with the resolution - Rock 5B libmali, M0: 22.2 ms at 1.0, 14.4 at 0.25).
#define DYN_MIN_FRAMES 10      // frames per decision at least...
#define DYN_WINDOW_S 0.5       // ... and this much wall time (a frame count turned into 1.5 s at 20 fps)
#define DYN_MAX_FRAMES 256
#define DYN_FLOOR_LINES 540.0     // the floor: at least this many render lines...
#define DYN_FLOOR_SHARE (1.0 / 3)  // ... and at least this share of the row's scene lines
#define DYN_STEP 0.1        // the factor's grid (the floor below its first step)
#define DYN_BUDGET_SHARE 0.87  // of the paced period, for G + W
#define DYN_UP_FIT 0.8      // a raise / a step down's target: predicted G / this + W within the budget
#define DYN_DOWN_VOTES 3    // decisions over budget out of the last 4 (2 s) before a step down
#define DYN_DOWN_FAST 2     // ... in a row when the frames miss the rate outright: G + W over a whole period (1 s)
#define DYN_UP_VOTES 10     // decisions in a row with the next step predicted to fit before a raise (5 s)
#define DYN_RAISE_WAIT 5.0  // s from the last change to a raise (doubles while raises are undone, up to 60)
#define DYN_MAX_DOWN 0.3    // the most a step down lowers the factor at once
static double g_dyn = 1.0;
static double g_dyn_floor = DYN_FLOOR_SHARE;  // (set from the window: dyn_set_floor)
static unsigned g_down_hist;  // the last decisions over budget (bit 0: the latest)
static double g_down_gw[4];   // and their G + W
static int g_down_fast_votes;  // decisions in a row missing the rate outright
static double g_prev_G = -1, g_prev_W;  // the decision before's G and W (a step down's target: the two averaged)
static double g_dyn_gpu_sum, g_dyn_win_sum, g_last_t, g_win_t0 = -1, g_dyn_dt[DYN_MAX_FRAMES];
static int g_dyn_n, g_dyn_gpu_n, g_dyn_good;
static double g_dyn_cool_until, g_dyn_raise_wait = DYN_RAISE_WAIT, g_dyn_raise_at;
static double g_dyn_last_raise = -100, g_dyn_last_lower = -100;
static double g_fit_f[2] = {-1, -1}, g_fit_g[2];   // G measured at the last two factors (the floor's prediction)
static bool g_repeat;   // (device.c: this present repeats the last frame: no new GPU work, not a sample)
void output_scale_set_repeat(bool r) { g_repeat = r; }

static bool at_floor(void) { return g_dyn <= g_dyn_floor + 1e-6; }
// the grid, the floor below its first step (and no step closer than half a step above the floor)
static double dyn_grid(double f) {
    if (f <= g_dyn_floor + DYN_STEP / 2 - 1e-6) return g_dyn_floor;
    return fmin(1.0, fmax(g_dyn_floor, round(f / DYN_STEP) * DYN_STEP));
}
// the factor where G + W is predicted to fit `budget` (G scales with the area), on the grid
static double dyn_fit(double G, double W, double budget) {
    double fit = g_dyn * sqrt(fmax(0, budget - W) / G);
    double f = floor(fit / DYN_STEP + 1e-6) * DYN_STEP;
    return f < g_dyn_floor + DYN_STEP / 2 - 1e-6 ? g_dyn_floor : f;
}
// G at factor f from the last two factors measured (a + b f^2, a and b not negative); one known: the area alone
static void fit_note(double f, double G) {
    if (fabs(f - g_fit_f[0]) < 1e-6) { g_fit_g[0] = 0.5 * (g_fit_g[0] + G); return; }
    g_fit_f[1] = g_fit_f[0], g_fit_g[1] = g_fit_g[0];
    g_fit_f[0] = f, g_fit_g[0] = G;
}
static double fit_predict(double f) {
    if (g_fit_f[0] <= 0) return -1;
    double f0 = g_fit_f[0], g0 = g_fit_g[0], area = g0 * (f / f0) * (f / f0);
    if (g_fit_f[1] <= 0 || fabs(g_fit_f[1] - f0) < 0.05) return area;
    double f1 = g_fit_f[1], g1 = g_fit_g[1];
    double b = (g0 - g1) / (f0 * f0 - f1 * f1);
    if (b <= 0) return fmin(g0, g1);   // (G did not fall with the factor: it does not scale here)
    double a = g0 - b * f0 * f0;
    if (a < 0) return area;
    return a + b * f * f;
}
// the floor for scene lines `lines` (1 when that is 540 or less)
static void dyn_set_floor(double lines) {
    double f = fmin(1.0, fmax(DYN_FLOOR_SHARE, DYN_FLOOR_LINES / fmax(lines, 1)));
    if (fabs(f - g_dyn_floor) < 1e-9) return;
    g_dyn_floor = f;
    if (g_dyn < f) g_dyn = f;
    else g_dyn = dyn_grid(g_dyn);
}
static void dyn_votes_reset(void) {
    g_down_hist = 0, g_down_fast_votes = 0, g_dyn_good = 0, g_prev_G = -1;
    memset(g_down_gw, 0, sizeof g_down_gw);
}

// The window's size changed (fullscreen <-> windowed, a resize): every scalable target is reallocated and what was
// measured belongs to the old size. The factor keeps the render height (to the nearest step), so the game's part of
// the GPU time stays about the same; the votes start over, the raise wait is back at its first 5 s, and the next
// decision comes 1 s after the change, from frames at the new size only (issue #205).
static void dyn_window_changed(double now, double from, double to) {
    double prev = g_dyn;
    dyn_set_floor(to);
    g_dyn = dyn_grid(prev * from / to);
    dyn_votes_reset();
    g_fit_f[0] = g_fit_f[1] = -1;
    g_dyn_raise_wait = DYN_RAISE_WAIT, g_dyn_raise_at = now + DYN_RAISE_WAIT, g_dyn_last_raise = g_dyn_last_lower = -100;
    g_dyn_cool_until = now + 1.0;
    g_dyn_n = g_dyn_gpu_n = 0, g_dyn_gpu_sum = g_dyn_win_sum = 0, g_win_t0 = -1;
    LOG("[dynres] window %.0f -> %.0f lines: %.2f -> %.2f (render height %.0f -> %.0f)\n", from, to, prev, g_dyn, prev * from,
        g_dyn * to);
}

static DynSplit g_split;  // sums since the last decision
static int g_split_n;
void output_scale_note_split(const DynSplit *d) {
    if (g_split_n >= 600) { memset(&g_split, 0, sizeof g_split); g_split_n = 0; }  // (not deciding: Adaptive is off)
    g_split.game += d->game; g_split.win += d->win; g_split.span += d->span; g_split.frames += d->frames;
    g_split.w_slot += d->w_slot; g_split.w_acquire += d->w_acquire; g_split.w_present += d->w_present; g_split.w_other += d->w_other;
    g_split.win_counted = d->win_counted;
    g_split_n++;
}

static double g_sum_ms;  // (Metal) spans summed since the last decision
static int g_sum_n;
void output_scale_note_sum(double ms) {
    if (g_sum_n >= 600) g_sum_ms = 0, g_sum_n = 0;
    g_sum_ms += ms, g_sum_n++;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

// One frame of the measure (every present that is not a repeat while Adaptive is on); a decision every half second.
// game_ms: the game's GPU time of the last frame (< 0: unknown); win_ms: the window step's (< 0: unknown / not
// counted). lever: the scale may move (else it only measures, for the arbiter's GPU / CPU call).
static void dyn_update(double now, double game_ms, double win_ms, double lines, bool lever) {
    static int no_gpu = -1;
    if (no_gpu < 0) no_gpu = gfxhost__getenv("NXGLUE_DEBUG_TEST:dyn_no_gpu") && atoi(gfxhost__getenv("NXGLUE_DEBUG_TEST:dyn_no_gpu"));
    if (no_gpu) game_ms = -1;
    static double prev_lines;
    if (prev_lines > 0 && fabs(lines - prev_lines) > 0.5) dyn_window_changed(now, prev_lines, lines);
    prev_lines = lines;
    dyn_set_floor(lines);
    static int start = -1;  // NXGLUE_DEBUG_TEST=dyn_start=<f>: the scale lever starts at factor f (tests: climbing back from the floor)
    if (start < 0) {
        start = 0;
        if (gfxhost__getenv("NXGLUE_DEBUG_TEST:dyn_start")) g_dyn = dyn_grid(fmin(1.0, atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:dyn_start"))));
    }
    double dt = g_last_t > 0 ? (now - g_last_t) * 1000.0 : 16.7;
    g_last_t = now;
    if (dt > 250) { g_win_t0 = -1; g_dyn_n = g_dyn_gpu_n = 0, g_dyn_gpu_sum = g_dyn_win_sum = 0; return; }  // (loading, menus, a stall)
    if (g_win_t0 < 0) g_win_t0 = now - dt / 1000.0;
    if (g_dyn_n < DYN_MAX_FRAMES) g_dyn_dt[g_dyn_n++] = dt;
    if (game_ms >= 0) { g_dyn_gpu_sum += game_ms; g_dyn_win_sum += fmax(0, win_ms); g_dyn_gpu_n++; }
    if (g_dyn_n < DYN_MIN_FRAMES || (now - g_win_t0 < DYN_WINDOW_S && g_dyn_n < DYN_MAX_FRAMES)) return;  // (every ~half second)
    int N = g_dyn_n;
    // frame times: median, and the mean without the outliers (single CPU-side spikes)
    double sorted[DYN_MAX_FRAMES], kept = 0;
    memcpy(sorted, g_dyn_dt, (size_t)N * sizeof *sorted);
    qsort(sorted, (size_t)N, sizeof *sorted, cmp_double);
    double med = N % 2 ? sorted[N / 2] : (sorted[N / 2 - 1] + sorted[N / 2]) / 2;
    int nkept = 0;
    for (int i = 0; i < N; i++) if (sorted[i] <= 3 * med) { kept += sorted[i]; nkept++; }
    bool gpu = g_dyn_gpu_n >= N / 2;
    double avg_dt = kept / nkept, G = gpu ? g_dyn_gpu_sum / g_dyn_gpu_n : -1, W = gpu ? g_dyn_win_sum / g_dyn_gpu_n : 0;
    double avg_gpu = gpu ? G + W : -1;
    int spikes = N - nkept;
    g_dyn_gpu_sum = g_dyn_win_sum = 0;
    g_dyn_n = g_dyn_gpu_n = 0, g_win_t0 = now;
    double sum_ms = g_sum_n ? g_sum_ms / g_sum_n : -1;
    g_sum_ms = 0, g_sum_n = 0;
    double period = adaptive_period_ms(), budget = DYN_BUDGET_SHARE * period;
    bool slow = gpu ? avg_gpu > budget : avg_dt > 1.045 * period;
    if (gpu && G > 0) fit_note(g_dyn, G);
    double pf = gpu && G > 0 ? fit_predict(g_dyn_floor) : -1;
    adaptive_scale_publish(now, gpu, slow, avg_gpu, lever ? g_dyn : 1.0, !lever || at_floor(), pf >= 0 ? pf + W : -1);
    if (!lever) { dyn_votes_reset(); goto done; }
    // (the frame-rate lever moved: its new period settles first)
    if (now < g_dyn_cool_until || now - adaptive_last_move(ADAPTIVE_LEVER_FPS) < ADAPTIVE_SETTLE_S) goto done;
    double prev = g_dyn;
    static int log = -1;  // NXGLUE_DEBUG_LOG=log_dynres=1: every decision, not only the steps
    if (log < 0) log = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_dynres", 0) || gfxhost__env_on("NXGLUE_DEBUG_LOG:log_adaptive", 0);
    // over budget for a while: 3 of the last 4 decisions, or their G + W averaging over 95% of the budget (a load near
    // the budget alternates over / under from one half second to the next while frames already miss: M3 Max at
    // 7680x4320, G + W 12 / 15.5 / 12.4 / 15.9 ms, frames every 17-19 ms). Frames often late (a frame every 1.2
    // periods on average) with the GPU near the budget count as over too. Frames missing the rate outright (G + W
    // over a whole period) act sooner.
    bool over = slow || (gpu && avg_dt > 1.2 * period && avg_gpu > 0.8 * budget);
    if (over && !slow) slow = true;  // (the steps below go by `slow`)
    g_down_hist = (g_down_hist << 1 | over) & 15;
    memmove(g_down_gw + 1, g_down_gw, 3 * sizeof *g_down_gw);
    g_down_gw[0] = gpu ? avg_gpu : 0;
    double mean4 = (g_down_gw[0] + g_down_gw[1] + g_down_gw[2] + g_down_gw[3]) / 4;
    bool missing = gpu ? avg_gpu > period : avg_dt > 1.2 * period;
    g_down_fast_votes = missing ? g_down_fast_votes + 1 : 0;
    bool must = __builtin_popcount(g_down_hist) >= DYN_DOWN_VOTES || g_down_fast_votes >= DYN_DOWN_FAST ||
                (slow && g_down_gw[3] > 0 && mean4 > 0.95 * budget);
    if (slow && !at_floor() && !must) g_dyn_good = 0;  // (over: waiting to be sure)
    else if (slow && at_floor()) g_dyn_good = 0;       // (at the floor: nothing lower; the arbiter hands over)
    else if (slow && !adaptive_scale_may_down(now)) g_dyn_good = 0;   // (Favor resolution: the frame rate first)
    else if (slow) {
        double down = g_dyn - DYN_STEP;
        if (gpu && G > 0) {  // straight to where G + W is predicted to fit, with the room a raise would need (G and W of
                             // the last second: one half second's peak would overshoot it, and a raise would follow)
            double g2 = g_prev_G > 0 ? (G + g_prev_G) / 2 : G, w2 = g_prev_G > 0 ? (W + g_prev_W) / 2 : W;
            down = fmin(down, dyn_fit(g2 / DYN_UP_FIT, w2, budget));
            down = fmax(down, g_dyn - DYN_MAX_DOWN);
        }
        g_dyn = fmax(g_dyn_floor, down);
        g_dyn_good = 0;
        g_down_hist = 0, g_down_fast_votes = 0;
        memset(g_down_gw, 0, sizeof g_down_gw);
        // the raise didn't hold (spikes can't undo one any more: they're not in the measure)
        if (now - g_dyn_last_raise < 30.0) g_dyn_raise_wait = fmin(g_dyn_raise_wait * 2, 60.0);
        g_dyn_last_lower = now;
        g_dyn_raise_at = now + g_dyn_raise_wait;
    } else if (g_dyn < 1.0) {
        // headroom for a while (every decision of it), and not too soon after the last change. With GPU timing: the
        // next step is predicted to fit with room (G scales with the area); without: frames at the paced rate
        double up = dyn_grid(g_dyn + DYN_STEP);
        double g_up = G * (up / g_dyn) * (up / g_dyn);
        double g_fit = fit_predict(up);   // (two factors measured: the part of G that does not scale is known)
        if (g_fit > 0 && g_fit_f[1] > 0) g_up = fmax(g_fit, G);
        bool fits = !gpu ? avg_dt < 1.015 * period : g_up / DYN_UP_FIT + W <= budget;
        // (a decision with spikes - a level loading, a fade, a cutscene starting - says little about the scene ahead:
        // it starts the count over, so a raise doesn't come from a light loading screen)
        g_dyn_good = fits && !spikes ? g_dyn_good + 1 : 0;
        bool room = fits && g_dyn_good >= DYN_UP_VOTES && now >= g_dyn_raise_at && adaptive_scale_may_up(now);
        if (room) {
            g_dyn = up, g_dyn_good = 0, g_down_hist = 0, g_dyn_last_raise = now, g_dyn_raise_at = now + g_dyn_raise_wait;
            memset(g_down_gw, 0, sizeof g_down_gw);
        }
        else if (now - g_dyn_last_lower > 60.0 && g_dyn_raise_wait > DYN_RAISE_WAIT) g_dyn_raise_wait = DYN_RAISE_WAIT;  // (a minute of calm: forget the hunting)
    }
    g_dyn = dyn_grid(g_dyn);
    g_prev_G = gpu && g_dyn == prev ? G : -1, g_prev_W = W;  // (a change: the next decision measures the new factor)
    if (g_dyn != prev) {
        g_dyn_cool_until = now + 1.0;
        char why[96];
        snprintf(why, sizeof why, "gpu %.1f ms = game %.1f + window %.1f, budget %.1f of %.1f", avg_gpu, G, W, budget, period);
        adaptive_note_move(ADAPTIVE_LEVER_SCALE, now, prev, g_dyn, why);
        adaptive_scale_publish(now, gpu, slow, avg_gpu, g_dyn, at_floor(), pf >= 0 ? pf + W : -1);
    }
    if (g_dyn != prev || log) {
        char split[320] = "";
        if (g_split_n) {  // (Vulkan) per frame: GPU by part, and where the CPU waited
            double n = g_split_n, nf = g_split.frames > 0 ? g_split.frames : n;
            snprintf(split, sizeof split, "; per frame: gpu game %.1f + window %.1f%s, span %.1f, gap %.1f ms; cpu waits slot %.1f acquire %.1f "
                     "present %.1f other %.1f ms", g_split.game / n, g_split.win / n, g_split.win_counted ? "" : " (not counted)",
                     g_split.span / nf, g_split.span / nf - (g_split.game + g_split.win) / n, g_split.w_slot / n, g_split.w_acquire / n,
                     g_split.w_present / n, g_split.w_other / n);
        }
        if (sum_ms >= 0) snprintf(split, sizeof split, "; spans summed %.1f ms", sum_ms);
        LOG("[dynres] %.2f -> %.2f (frame %.1f ms, median %.1f, %d spike%s left out, gpu %.1f ms = game %.1f + window %.1f, "
            "budget %.1f, floor predicted %.1f, next raise in %.0f s%s)\n", prev, g_dyn, avg_dt, med, spikes, spikes == 1 ? "" : "s",
            avg_gpu, G, W, budget, pf >= 0 ? pf + W : -1, fmax(0, g_dyn_raise_at - now), split);
    }
done:
    memset(&g_split, 0, sizeof g_split);
    g_split_n = 0;
}

double output_scale_dynamic_factor(void) { return g_dyn; }
double output_scale_dynamic_floor(void) { return g_dyn_floor; }
void output_scale_test_reset(void) {   // tests: the scale lever back to its start (factor 1, nothing measured)
    g_dyn = 1.0;
    dyn_votes_reset();
    g_fit_f[0] = g_fit_f[1] = -1;
    g_dyn_raise_wait = DYN_RAISE_WAIT, g_dyn_raise_at = 0, g_dyn_last_raise = g_dyn_last_lower = -100, g_dyn_cool_until = 0;
    g_dyn_n = g_dyn_gpu_n = 0, g_dyn_gpu_sum = g_dyn_win_sum = 0, g_win_t0 = -1, g_last_t = 0;
}

void output_scale_log(unsigned long long frame, double dw, double dh, const OutScale *o) {
    static double psx, psy, pdw, pdh, pgh;
    static int nlog;
    bool change = o->sx != psx || o->sy != psy || dw != pdw || dh != pdh || o->g_h != pgh;
    // (the old fields first, in place: scripts parse them; then the game size and the effective scene lines E)
    if (change && nlog++ < 200)
        LOG("[scale] frame %llu drawable %.0fx%.0f -> render scale %.3fx%.3f (reshape %d) game %.0fx%.0f E=%.0f%s\n", frame, dw, dh,
            o->sx, o->sy, o->shape != 1.0, o->g_w, o->g_h, o->e, o->clamped == RES_CLAMP_MEMORY ? " (memory)" : o->clamped ? " (limit)" : "");
    psx = o->sx, psy = o->sy, pdw = dw, pdh = dh, pgh = o->g_h;
}

// What the menu shows beside a resolution choice: its effective scene lines E at the last drawable (game_size.c keeps
// the window); 0 until the first output_scale() (no window size known yet), and for the old Dynamic value (9).
static _Atomic double g_base_h, g_shape = 1.0;
int output_scale_choice_lines(int choice) {
    ResOut r;
    if (choice == GFXHOST_RES_DYNAMIC || g_base_h <= 0 || !gfxhost__gs_eval(choice, &r, NULL, NULL, 0)) return 0;
    return (int)lround(r.e);
}
int output_scale_mode_lines(int mode) { return output_scale_choice_lines(mode); }

static double g_zoom, g_zmax = 1, g_fx, g_fy;
void output_scale_set_zoom(double z, double zmax, double fx, double fy) { g_zoom = z, g_zmax = zmax, g_fx = fx, g_fy = fy; }

void output_scale(double dw, double dh, int aspect, double now, double game_ms, double win_ms, OutScale *o) {
    double fit = fmin(dw / 1920.0, dh / 1080.0);
    // The aspect layout (aspect_layout.c; research/aspect-narrow-design-20261202.md §4.1): fit and fill as before;
    // crop / zoom: the 16:9 scene at scale S between fit and cover, the window showing its middle (uv), sized for S
    // (not upscaled from the fit box); stretch: the 16:9 image over the whole window
    if (aspect < 0 || aspect >= ASPECT_N) aspect = ASPECT_FIT;
    bool reshape_allowed = aspect == ASPECT_FILL;
    AspectLayout al;
    aspect_layout(dw, dh, aspect, g_zoom, g_zmax, g_fx, g_fy, &al);
    bool scaled = aspect == ASPECT_CROP || aspect == ASPECT_ZOOM || aspect == ASPECT_STRETCH;
    static double forced = -1, wide_test = -1;
    if (forced < 0) forced = gfxhost__getenv("NXGLUE_DEBUG_TEST:scale") ? atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:scale")) : 0;
    if (wide_test < 0) wide_test = gfxhost__getenv("NXGLUE_DEBUG_TEST:wide_test") ? atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:wide_test")) : 0;
    double shape = wide_test > 0 ? wide_test : (dw / dh) / (16.0 / 9.0);
    bool reshape = reshape_allowed && fabs(shape - 1.0) > 0.005;
    if (!reshape) shape = 1.0;
    int mode = gfxhost__option(GFXHOST_OPT_RES_MODE);
    // The split (res_model.c, CONTRACTS §1.29): the choice names the scene lines E; the game size g (the port's ladder,
    // or the game's own size) and the host scale h on the game's sizes give E = g x h. The window's lines: the 16:9
    // box's height, or the window's height when the camera is widened.
    double win = reshape ? dh : scaled ? al.scene_h : fit * 1080.0;
    ResOut r;
    gfxhost__gs_frame(mode, win, shape, &r);
    double h = r.s, dyn = 1.0;
    // Adaptive performance (adaptive.c): measured while it is on; the scale moves only with the scale lever
    if (forced > 0) h = forced;
    else if (adaptive_mode() != ADAPTIVE_OFF) {
        static double pinned = -1;
        if (pinned < 0) pinned = gfxhost__getenv("NXGLUE_DEBUG_TEST:dyn_test") ? atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:dyn_test")) : 0;
        bool lever = adaptive_scale_lever();
        if (lever && pinned > 0) dyn = pinned;
        else {
            if (!g_repeat) dyn_update(now, game_ms, win_ms, r.e, lever);
            if (!lever) g_dyn = 1.0;
            dyn = g_dyn;
        }
    } else g_dyn = 1.0;
    g_shape = shape, g_base_h = win / 1080.0;
    h = fmax(h, 0.1);  // (.25x of a small window)
    double ax = h * shape, ay = h;
    // the 16384 texture limit for the largest scalable target (its guest size: the game size in effect, a wider target
    // seen, at least 1920x1080; res_split capped s already, this keeps NXGLUE_DEBUG_TEST=scale inside it too)
    uint32_t tw, th;
    gfxhost__gs_scalable_max(&tw, &th);
    double rw = fmax(fmax(1920.0, tw), r.g_w), rh = fmax(fmax(1080.0, th), r.g_h);
    double cap = fmin(MAX_TEX / (rw * ax), MAX_TEX / (rh * ay));
    if (cap < 1.0) { ax *= cap; ay *= cap; if (!r.clamped) r.clamped = RES_CLAMP_LIMIT; }
    o->ax = ax; o->ay = ay;
    o->sx = ax * dyn; o->sy = ay * dyn; o->shape = shape;
    o->g_w = r.g_w, o->g_h = r.g_h, o->e = r.ref_h * ay * dyn, o->clamped = r.clamped;
    // where the image goes in the window: fills it when reshaped, else a fitted 16:9 box
    o->aspect = aspect, o->ui_k = 1, o->ui_cx = o->ui_cy = 0.5;
    o->uv[0] = o->uv[1] = 0, o->uv[2] = o->uv[3] = 1;
    if (reshape) { o->vw = dw; o->vh = dh; }
    else if (scaled) {
        o->vx = al.vis_x, o->vy = al.vis_y, o->vw = al.vis_w, o->vh = al.vis_h;
        o->uv[0] = al.uv_x, o->uv[1] = al.uv_y, o->uv[2] = al.uv_w, o->uv[3] = al.uv_h;
        o->ui_k = al.ui_k, o->ui_cx = al.ui_cx, o->ui_cy = al.ui_cy;
        return;
    } else { o->vw = 1920.0 * fit; o->vh = 1080.0 * fit; }
    if (wide_test > 0) {
        double f2 = fmin(dw / (1920.0 * wide_test), dh / 1080.0);
        o->vw = 1920.0 * wide_test * f2; o->vh = 1080.0 * f2;
    }
    o->vx = (dw - o->vw) / 2; o->vy = (dh - o->vh) / 2;
}
