// gfx-host: Adaptive performance (the [video] row `adaptive`, CONTRACTS §1.33).
//
// Two levers existed and ran as two independent loops: the render scale (output_scale.c, "Dynamic") and the frame
// rate ladder (fps_target.c, Frame rate = Auto). This file is the one owner of their moves. Each lever keeps its own
// measure and its own step rules (they were tuned on real runs); before it moves it asks here, and here decides by
// the mode which one may move now:
//
//   Off               nothing moves: the render scale is the row's, Frame rate = Auto stays at its top rung
//   Favor frame rate  GPU over budget: the scale goes down first, to its floor; at the floor for 1.5 s and still
//                     over, the rate goes down one rung (whose longer period lets the scale climb back as far as it
//                     fits). Frames late with the GPU inside its budget (CPU-bound, or no GPU times): the rate only.
//   Favor resolution  the rate goes down first, to its comfort floor (30, or native when lower); then the scale; the
//                     rungs under the comfort floor (20 fps) only once the scale sat at its floor for 1.5 s
// Raises run the other way round (the lever that moved last comes back first): a rung raise needs the predicted
// G + W (at the scale floor, Favor frame rate; at the full scale, Favor resolution) under 0.8 of the faster period,
// and no raise of one lever comes within 5 s of a move of the other. After any move no lever moves for 1 s. More
// than 4 reversals (a lever raised then lowered, or lowered then raised) in 5 minutes freeze both levers for 5
// minutes ("[adaptive] unstable"): the last line against pumping.
//
// Threads: the scale side runs on the render thread (output_scale, per present), the rate side on the game thread
// (fps_target, per frame); they share only the atomics below.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "adaptive.h"
#include "fps_target.h"
#include "menu.h"
#include "gfxhost_toast.h"
#include "output_scale.h"

int32_t gfxhost__sv_adaptive(void);          // settings_video.c: the row's stored value
int gfxhost__sv_res_was_dynamic(void);       // ... a stored `resolution = dynamic` (the old Dynamic choice)
int rt_game_dynres(void);                    // output_scale.c

static _Atomic int t_mode = -1;
static _Atomic uint32_t t_levers;
static _Atomic int lev_read;                 // GFXHOST_ADAPTIVE_LEVERS read (once: a port default or the env)
static _Atomic uint32_t lev_val;
static _Atomic int ext_held;                 // (HOST_ABI 46) an outside renderer without GFXHOST_VK_EXTERNAL_F_SCALES

int adaptive_mode(void) {
    int m = atomic_load_explicit(&t_mode, memory_order_relaxed);
    return m >= 0 ? m : (int)gfxhost__sv_adaptive();
}

static uint32_t parse_levers(const char *s) {
    uint32_t v = 0;
    if (!s) return ADAPTIVE_LEVER_FPS;
    if (strstr(s, "scale")) v |= ADAPTIVE_LEVER_SCALE;
    if (strstr(s, "fps")) v |= ADAPTIVE_LEVER_FPS;
    return v;   // (set but naming neither, e.g. "none": no lever)
}
uint32_t adaptive_levers(void) {
    uint32_t t = atomic_load_explicit(&t_levers, memory_order_relaxed);
    if (t) return t;
    if (!atomic_load_explicit(&lev_read, memory_order_acquire)) {
        const char *e = gfxhost__getenv("GFXHOST_ADAPTIVE_LEVERS");
        uint32_t v = parse_levers(e && *e ? e : NULL);
        atomic_store(&lev_val, v);
        atomic_store_explicit(&lev_read, 1, memory_order_release);
        LOG("[adaptive] levers: %s%s%s (%s)\n", v & ADAPTIVE_LEVER_SCALE ? "scale" : "", v == 3 ? "," : "",
            v & ADAPTIVE_LEVER_FPS ? "fps" : v ? "" : "none", e && *e ? "GFXHOST_ADAPTIVE_LEVERS" : "library default");
    }
    uint32_t v = atomic_load(&lev_val);
    // the old Dynamic choice (a stored `resolution = dynamic`, or a v0.2.1 port's option() answering 9) asked for the
    // render scale to move: that port or player already used it
    if (gfxhost__sv_res_was_dynamic() || gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_DYNAMIC) v |= ADAPTIVE_LEVER_SCALE;
    return v;
}
bool adaptive_game_scaler(void) { return rt_game_dynres() != 0; }
bool adaptive_scale_lever(void) {
    return adaptive_mode() != ADAPTIVE_OFF && (adaptive_levers() & ADAPTIVE_LEVER_SCALE) && !adaptive_game_scaler() &&
           !atomic_load_explicit(&ext_held, memory_order_relaxed);
}
void adaptive_ext_hold(bool held) { atomic_store(&ext_held, held); }
bool adaptive_fps_lever(void) {
    return adaptive_mode() != ADAPTIVE_OFF && (adaptive_levers() & ADAPTIVE_LEVER_FPS) && gfxhost__sv_render_skip() == 0;
}

// ---- shared state (atomics; doubles are lock-free on the 64-bit targets)
static _Atomic double s_have_t = -1e9;       // the scale side's last decision (s)
static _Atomic int s_have_gpu, s_over, s_at_floor;
static _Atomic double s_gw, s_factor = 1.0, s_floor_since = -1, s_pred_floor_gw = -1, s_over_since = -1;
static _Atomic int f_can_comfort;
static _Atomic double rate_now;
static _Atomic double last_move[3] = {-1e9, -1e9, -1e9};   // [scale], [fps], [any]
static _Atomic double frozen_until = -1e9;

static pthread_mutex_t mv_mu = PTHREAD_MUTEX_INITIALIZER;
static double rev_t[ADAPTIVE_PUMP_REV + 1];  // the last reversals' times (ring; mv_mu)
static int rev_n, last_dir[3];
static int toast_cpu, toast_none;

static int lever_ix(uint32_t lever) { return lever == ADAPTIVE_LEVER_SCALE ? 0 : 1; }
double adaptive_last_move(uint32_t lever) { return atomic_load(&last_move[lever_ix(lever)]); }

static bool frozen(double now) {
    if (now < atomic_load(&frozen_until)) return true;
    return now - atomic_load(&last_move[2]) < ADAPTIVE_SETTLE_S;
}
static bool scale_fresh(double now) { return now - atomic_load(&s_have_t) < 2.0; }   // (the scale side measured lately)
static bool gpu_over(double now) { return scale_fresh(now) && atomic_load(&s_have_gpu) && atomic_load(&s_over); }
static bool scale_floored(double now) {   // the scale lever has nothing left (or is not there): at its floor 1.5 s
    if (!adaptive_scale_lever()) return true;
    double since = atomic_load(&s_floor_since);
    return atomic_load(&s_at_floor) && since >= 0 && now - since >= ADAPTIVE_HANDOVER_S;
}

void adaptive_rate_publish(double r) { atomic_store_explicit(&rate_now, r, memory_order_relaxed); }
double adaptive_period_ms(void) {
    double r = atomic_load_explicit(&rate_now, memory_order_relaxed);
    return r >= 1 ? 1000.0 / r : 1000.0 / 60;
}

void adaptive_scale_publish(double now, bool have_gpu, bool over, double gw_ms, double factor, bool at_floor, double pred) {
    bool was = atomic_load(&s_at_floor) && atomic_load(&s_over);
    if (!over) atomic_store(&s_over_since, -1);
    else if (atomic_load(&s_over_since) < 0) atomic_store(&s_over_since, now);
    atomic_store(&s_have_gpu, have_gpu), atomic_store(&s_over, over), atomic_store(&s_gw, gw_ms);
    atomic_store(&s_factor, factor), atomic_store(&s_at_floor, at_floor), atomic_store(&s_pred_floor_gw, pred);
    if (at_floor && over) { if (!was) atomic_store(&s_floor_since, now); }
    else atomic_store(&s_floor_since, -1);
    atomic_store(&s_have_t, now);
}

bool adaptive_scale_may_down(double now) {
    if (!adaptive_scale_lever() || frozen(now)) return false;
    // Favor resolution: the rate goes down first, while a rung at or over the comfort floor is left
    // (unless the GPU has been over its budget for 4 s with no rung move: frames late by less than the ladder's 10%
    // never step the rate, and a whole rung for a small overload is worse than a scale step)
    if (adaptive_mode() == ADAPTIVE_RESOLUTION && adaptive_fps_lever() && atomic_load(&f_can_comfort)) {
        double since = atomic_load(&s_over_since);
        return since >= 0 && now - since >= ADAPTIVE_RES_FALLBACK_S && now - atomic_load(&last_move[1]) >= ADAPTIVE_RES_FALLBACK_S;
    }
    return true;
}
bool adaptive_scale_may_up(double now) {
    if (!adaptive_scale_lever() || frozen(now)) return false;
    return now - atomic_load(&last_move[1]) >= ADAPTIVE_CROSS_S;
}

void adaptive_fps_publish(bool can) { atomic_store_explicit(&f_can_comfort, can, memory_order_relaxed); }

bool adaptive_fps_may_down(double now, double rate, double next) {
    (void)rate;
    if (!adaptive_fps_lever() || frozen(now)) return false;
    if (!gpu_over(now)) return true;   // (CPU-bound, unknown or no GPU times: the rate is the lever that helps)
    bool comfort = next >= ADAPTIVE_COMFORT_HZ - 0.5;
    if (adaptive_mode() == ADAPTIVE_RESOLUTION && comfort) return true;   // (the rate first, down to the comfort floor)
    return scale_floored(now);   // (Favor frame rate, or a rung under the comfort floor: the scale is spent first)
}
bool adaptive_fps_may_up(double now, double up_rate) {
    if (!adaptive_fps_lever() || frozen(now)) return false;
    if (now - atomic_load(&last_move[0]) < ADAPTIVE_CROSS_S) return false;
    if (!scale_fresh(now) || !atomic_load(&s_have_gpu)) return true;   // (no GPU times: the ladder's own room rule)
    double up_ms = 1000.0 / up_rate;
    double pred = atomic_load(&s_gw);   // (at the scale in effect)
    if (adaptive_scale_lever()) {
        if (adaptive_mode() == ADAPTIVE_RESOLUTION && atomic_load(&s_factor) < 1.0 - 1e-6) return false;   // (the scale comes back first)
        if (adaptive_mode() == ADAPTIVE_FRAMERATE && atomic_load(&s_pred_floor_gw) > 0) pred = atomic_load(&s_pred_floor_gw);
    }
    return pred <= ADAPTIVE_RUNG_UP_FIT * up_ms;
}

static void toast(const char *key, const char *text) {
    gfxhost_toast_post(NULL, &(HostNotice){.size = sizeof(HostNotice), .severity = HOSTNOTICE_INFO, .flags = HOSTNOTICE_ONCE,
                                           .key = key, .text = text});
}

void adaptive_note_move(uint32_t lever, double now, double from, double to, const char *why) {
    int ix = lever_ix(lever), dir = to < from ? -1 : 1;
    atomic_store(&last_move[ix], now), atomic_store(&last_move[2], now);
    pthread_mutex_lock(&mv_mu);
    bool rev = last_dir[ix] && last_dir[ix] != dir;
    last_dir[ix] = dir;
    bool unstable = false;
    if (rev) {
        memmove(rev_t + 1, rev_t, ADAPTIVE_PUMP_REV * sizeof *rev_t);
        rev_t[0] = now;
        if (rev_n < ADAPTIVE_PUMP_REV + 1) rev_n++;
        unstable = rev_n > ADAPTIVE_PUMP_REV && now - rev_t[ADAPTIVE_PUMP_REV] < ADAPTIVE_PUMP_S;
        if (unstable) rev_n = 0;
    }
    bool cpu = lever == ADAPTIVE_LEVER_FPS && dir < 0 && scale_fresh(now) && atomic_load(&s_have_gpu) && !atomic_load(&s_over);
    bool first_cpu = cpu && !toast_cpu++;
    pthread_mutex_unlock(&mv_mu);
    int m = adaptive_mode();
    LOG("[adaptive] %s %s %.4g -> %.4g (%s; mode %s%s)\n", lever == ADAPTIVE_LEVER_SCALE ? "scale" : "fps", dir < 0 ? "down" : "up",
        from, to, why ? why : "", m == ADAPTIVE_FRAMERATE ? "framerate" : m == ADAPTIVE_RESOLUTION ? "resolution" : "off",
        cpu ? ", CPU-bound: GPU inside its budget" : "");
    if (unstable) {
        atomic_store(&frozen_until, now + ADAPTIVE_PUMP_S);
        LOG("[adaptive] unstable: over %d reversals in %.0f s, both levers held where they are for %.0f s\n", ADAPTIVE_PUMP_REV,
            ADAPTIVE_PUMP_S, ADAPTIVE_PUMP_S);
    }
    if (first_cpu) {
        char t[64];
        snprintf(t, sizeof t, "CPU-limited: frame rate lowered to %.0f", to);
        toast("video.adaptive_cpu", t);
    }
}

// The fps lever has nothing left and frames are still late (fps_target.c): one note a session
void adaptive_note_spent(double now) {
    (void)now;
    pthread_mutex_lock(&mv_mu);
    bool first = !toast_none++;
    pthread_mutex_unlock(&mv_mu);
    if (first) {
        LOG("[adaptive] nothing left to lower: frames still late at the lowest rung%s\n", gpu_over(now) ? " (GPU)" : " (CPU)");
        toast("video.adaptive_spent", gpu_over(now) ? "Nothing left to lower: this scene is GPU-limited"
                                                     : "Nothing left to lower: this scene is CPU-limited");
    }
}

void adaptive_label(int32_t choice, const char *base, char *out, size_t n) {
    snprintf(out, n, "%s", base);
    if (choice != adaptive_mode() || choice == ADAPTIVE_OFF) return;
    bool sc = adaptive_scale_lever(), fp = adaptive_fps_lever() && gfxhost__fr_active() && gfxhost__fr_rungs() > 1;
    if (gfxhost__sv_fps_target() == GFXHOST_FPS_UNLOCKED && gfxhost__fr_active()) { snprintf(out, n, "%s (inactive: Unlocked)", base); return; }
    if (sc && !fp) snprintf(out, n, "%s (scale only)", base);
    else if (!sc && fp) snprintf(out, n, "%s (frame rate only%s)", base, adaptive_game_scaler() ? ": game scaler on" : "");
    else if (!sc && !fp) snprintf(out, n, "%s (inactive here)", base);
}

void adaptive_hud_text(char *out, size_t n) {
    int m = adaptive_mode();
    out[0] = 0;
    if (m == ADAPTIVE_OFF) return;
    double now = gfxhost__now_ns() / 1e9;
    snprintf(out, n, "adaptive %s  scale %.2f  %.0f fps  limit %s", m == ADAPTIVE_FRAMERATE ? "FR" : "RES", atomic_load(&s_factor),
             atomic_load(&rate_now), !scale_fresh(now) ? "-" : !atomic_load(&s_have_gpu) ? "?" : atomic_load(&s_over) ? "GPU" : "-");
}

void adaptive_test_mode(int m) { atomic_store(&t_mode, m); }
void adaptive_test_levers(uint32_t l) { atomic_store(&t_levers, l); }
void adaptive_test_reset(void) {
    atomic_store(&s_have_t, -1e9), atomic_store(&s_have_gpu, 0), atomic_store(&s_over, 0), atomic_store(&s_at_floor, 0);
    atomic_store(&s_gw, 0), atomic_store(&s_factor, 1.0), atomic_store(&s_floor_since, -1), atomic_store(&s_pred_floor_gw, -1), atomic_store(&s_over_since, -1);
    atomic_store(&f_can_comfort, 0), atomic_store(&rate_now, 0);
    for (int i = 0; i < 3; i++) atomic_store(&last_move[i], -1e9);
    atomic_store(&frozen_until, -1e9);
    atomic_store(&ext_held, 0);
    pthread_mutex_lock(&mv_mu);
    rev_n = 0, last_dir[0] = last_dir[1] = last_dir[2] = 0, toast_cpu = toast_none = 0;
    pthread_mutex_unlock(&mv_mu);
    atomic_store(&lev_read, 0);
}
