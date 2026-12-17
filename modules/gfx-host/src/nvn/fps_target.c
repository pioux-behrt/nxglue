// gfx-host: the frame-rate pacer (fps_target, CONTRACTS §1.22).
//
// A port that declares GFXHOST_FR_LIBRARY_PACES (gfxhost_frame_rate_declare) has its game's presents paced here, on
// the game thread, after the present is queued and before the port's frame_end (device.c present_hooks): the same
// place the ports' own vsync waits were. Targets (the [video] list's fps_target):
//   native    the game's own rate: 60 / its present interval (nvnWindowSetPresentInterval; the Switch's display is 60 Hz)
//   30 .. 120 that rate (30, 40, 45, 60, 120: the fixed rates; where the library does not pace they cap the presents), for a time-based (or
//             mixed) port, at most the display's refresh; else native. The menu offers only rates up to the refresh.
//   unlocked  no wait but a 2 ms floor (an unpaced game starved its loader thread at ~2000 fps)
//   auto      (default) a ladder from the display's refresh (capped by the class: time-based -> refresh, fixed-step or
//             unknown -> native), stepping down one rung while the frames don't fit and back up after a long stable
//             spell: below native only for a time-based port or one with a catch-up clock (GFXHOST_FR_CATCHUP)
//             whose profile does not keep the native floor (port value GFXHOST_FPS_NATIVE_FLOOR=1).
//             It steps only while Adaptive performance is on (adaptive.c, CONTRACTS §1.33), which also decides whether
//             this lever or the render scale moves now; Adaptive Off: auto stays at its top rung.
// Down: two 1 s windows in a row with over a quarter of the frames late (a frame's own time, the pace wait not in it,
// over 1.1 periods). Up: the rung above's period held with room (under 5% of frames over 0.85 of it; more and the spell
// starts over) for a whole stable spell: 10 s, doubled each time a step up falls back within 30 s (at most 5 min), so it does not flap;
// a step up that holds 30 s puts the spell back to 10 s. Fast up (12-10, rock5 Fur Ball: 80 s from 20 to 60 after the GPU clock came back):
// frames that fit the rung above with wide room (95% under half its period for 2 s) step up at once; a fast step that falls back within
// 30 s blocks the fast path for one (doubled) spell.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "fps_target.h"
#include "adaptive.h"
#include "bench_unlock.h"
#include "menu.h"        // gfxhost__sv_render_skip (settings_video.c)

static GfxhostFrameRate fr_decl;
static _Atomic int fr_declared;
static _Atomic int fr_catchup_clock;   // the port runs a catch-up clock (gfxhost__catchup_allowed was called)
static int fr_catchup_last = -1;       // its last answer (game thread; -1: none yet)

static bool cls_free(void) {   // (the class lets the rate go above native: time-based, or mixed with the port's hooks)
    return fr_decl.timing_class == GFXHOST_TIMING_TIME || fr_decl.timing_class == GFXHOST_TIMING_MIXED;
}
static const char *cls_name(uint32_t c) {
    return c == GFXHOST_TIMING_TIME ? "time-based" : c == GFXHOST_TIMING_FIXED ? "fixed-step" : c == GFXHOST_TIMING_MIXED ? "mixed" : "unknown";
}

void gfxhost__fr_declare(const GfxhostFrameRate *d) {
    if (!d || d->size < 8) return;
    GfxhostFrameRate c = {0};
    memcpy(&c, d, d->size < sizeof c ? d->size : sizeof c);
    c.size = sizeof c;
    if (atomic_load(&fr_catchup_clock)) c.flags |= GFXHOST_FR_CATCHUP;   // (the library's catch-up driver runs)
    fr_decl = c;
    atomic_store(&fr_declared, (c.flags & GFXHOST_FR_LIBRARY_PACES) ? 1 : 0);
    LOG("[fps] the port's timing: %s%s, fps max %u%s\n", cls_name(c.timing_class),
        (c.flags & GFXHOST_FR_CATCHUP) ? " with a catch-up clock" : "", c.fps_max,
        (c.flags & GFXHOST_FR_LIBRARY_PACES) ? "; the library paces its presents (fps_target)" : "; the port paces itself");
}
bool gfxhost__fr_active(void) { return atomic_load(&fr_declared) != 0; }
bool gfxhost__fr_locked(void) { return !cls_free(); }
bool gfxhost__fr_merged(void) { return gfxhost__fr_active() && cls_free(); }

int gfxhost__fr_ladder(double refresh, bool vrr, double native, bool above, bool below, uint32_t fps_max, double *out, int cap) {
    return gfxhost__fr_ladder_range(refresh, vrr, 0, 0, native, above, below, fps_max, out, cap);
}
int gfxhost__fr_ladder_range(double refresh, bool vrr, double vrr_min, double vrr_max, double native, bool above, bool below,
                             uint32_t fps_max, double *out, int cap) {
    if (refresh < 1) refresh = 60;
    if (native < 1) native = 60;
    double top = above ? refresh : native;
    if (above && vrr) top = (vrr_max > 1 && vrr_max < refresh ? vrr_max : refresh) - GFXHOST_FR_VRR_MARGIN_HZ;
    if (above && fps_max && top > fps_max) top = fps_max;
    if (top < native && above) top = native;   // (a display slower than the game's own rate: native is still the top)
    double lo = below ? GFXHOST_FR_FLOOR_HZ : native;
    // (a range without low-frame-rate compensation, max under twice min: the driver cannot double frames below min,
    // so the VRR rungs stop at min)
    if (vrr && vrr_min > 1 && vrr_max > 1 && vrr_max < 2 * vrr_min && lo < vrr_min) lo = vrr_min;
    if (lo > top) lo = top;
    int n = 0;
    if (vrr) {
        for (double r = top; r >= lo - 0.5 && n < cap; r = floor(r * 0.8 + 0.5)) out[n++] = r;
    } else {
        if (above && fabs(refresh / ceil(refresh / top - 1e-9) - top) > 0.5 && n < cap) out[n++] = top;   // (a cap between divisors)
        for (int k = 1; k <= 64 && n < cap; k++) {
            double r = refresh / k;
            if (r > top + 0.5) continue;
            if (r < lo - 0.5) break;
            out[n++] = r;
        }
    }
    bool have_native = false;   // (native as a stop when it is on the way)
    for (int i = 0; i < n; i++) have_native |= fabs(out[i] - native) < 0.5;
    if (!have_native && native <= top + 0.5 && native >= lo - 0.5 && n < cap) {
        int at = n;
        while (at > 0 && out[at - 1] < native) at--;
        memmove(out + at + 1, out + at, (size_t)(n - at) * sizeof *out);
        out[at] = native, n++;
    }
    if (!n) out[n++] = native;
    return n;
}

// ---- the controller (the game thread); the published values (any thread: the menu)
static _Atomic uint32_t pub_rate_mhz, pub_refresh_mhz, pub_native_mhz, pub_vrr, pub_seen, pub_refresh_known, pub_rungs;
static struct {
    double rung[GFXHOST_FR_RUNGS];
    int n, i, setting, have;
    double refresh, native, vrr_min, vrr_max;
    bool vrr;
    uint64_t next, last_end;
    uint64_t win_t0; uint32_t win_n, win_late; int bad;          // (down)
    uint64_t up_t0, up_need, moved_up_at; uint32_t up_n, up_over; // (up)
    uint64_t fast_t0, fast_block; uint32_t fast_n, fast_over; bool fast_up;   // (fast up)
} C;
#define FR_WIN_NS 1000000000ull
#define FR_UP_BASE_NS 10000000000ull
#define FR_UP_MAX_NS 300000000000ull
#define FR_UP_FAIL_NS 30000000000ull
#define FR_FAST_NS 2000000000ull
#define FR_FAST_ROOM 0.5

// VRR detection's result (device.c fr_pace, vrr.c): the panel's range for the ladder, the footer text for the menu
static double vrr_min, vrr_max;
static pthread_mutex_t vrr_mu = PTHREAD_MUTEX_INITIALIZER;
static char vrr_line[64];
void gfxhost__fr_vrr_range(double min_hz, double max_hz) { vrr_min = min_hz, vrr_max = max_hz; }
void gfxhost__fr_vrr_publish(const char *line) {
    pthread_mutex_lock(&vrr_mu);
    snprintf(vrr_line, sizeof vrr_line, "%s", line ? line : "");
    pthread_mutex_unlock(&vrr_mu);
}
bool gfxhost__fr_vrr_text(char *out, size_t n) {
    pthread_mutex_lock(&vrr_mu);
    bool have = vrr_line[0] && gfxhost__fr_active();
    if (have) snprintf(out, n, "%s", vrr_line);
    pthread_mutex_unlock(&vrr_mu);
    return have;
}

// the port value GFXHOST_FPS_NATIVE_FLOOR (profile [nvn] FPS_NATIVE_FLOOR = 1): with a catch-up clock, auto still keeps
// the native floor for a FIXED / UNKNOWN game (the clock keeps game speed at whatever rate the frames reach). Read
// when a ladder is built (rare), never per frame.
static int fr_floor = -1;
static bool native_floor(void) {
    if (fr_floor < 0) {
        const char *e = gfxhost__host.setting ? gfxhost__getenv("GFXHOST_FPS_NATIVE_FLOOR") : NULL;
        fr_floor = e && atoi(e) != 0;
    }
    return fr_floor > 0;
}
void gfxhost__fr_reset(void) {
    fr_floor = -1;
    memset(&C, 0, sizeof C);
    memset(&fr_decl, 0, sizeof fr_decl);
    atomic_store(&fr_declared, 0);
    atomic_store(&fr_catchup_clock, 0), fr_catchup_last = -1;
    vrr_min = vrr_max = 0;
    gfxhost__fr_vrr_publish(NULL);
    pub_rate_mhz = pub_refresh_mhz = pub_native_mhz = pub_vrr = pub_seen = pub_refresh_known = pub_rungs = 0;
    adaptive_rate_publish(0);
}

// gfxhost_catchup_allowed (gfxhost_entry.h): may a port's catch-up clock run extra game ticks now? Not while render skip
// keeps the tick rate itself (the [video] render_skip row, live; or the NXGLUE_DEBUG_TEST=frameskip debug override, read once)
// nor under the bench uncap (the game runs faster than real time anyway). The first call adds GFXHOST_FR_CATCHUP to the
// declaration (auto may then step below native) and makes the pacer rebuild its ladder. Game thread, once per loop.
bool gfxhost__catchup_allowed(void) {
    if (!atomic_exchange(&fr_catchup_clock, 1)) {
        fr_decl.flags |= GFXHOST_FR_CATCHUP;
        C.have = 0;   // (the ladder is rebuilt at the next frame, below native now)
        LOG("[fps] the port's timing: %s with a catch-up clock (the library's catch-up driver)\n", cls_name(fr_decl.timing_class));
    }
    static int skip_force = -1;   // NXGLUE_DEBUG_TEST=frameskip set and not 0 (the debug override frameskip_exec.h reads)
    if (skip_force < 0) {
        const char *e = gfxhost__host.setting ? gfxhost__getenv("NXGLUE_DEBUG_TEST:frameskip") : NULL;
        skip_force = e && *e && strcmp(e, "0") && strcmp(e, "off");
    }
    const char *why = gfxhost__bench_unlock() ? "bench uncap" : skip_force ? "frame skip (NXGLUE_DEBUG_TEST=frameskip)"
                    : gfxhost__host.setting && gfxhost__sv_render_skip() ? "render skip" : NULL;
    int ok = why == NULL;
    if (ok != fr_catchup_last) {
        if (fr_catchup_last >= 0 || !ok) LOG("[catchup] extra game ticks %s%s\n", ok ? "allowed" : "off: ", ok ? "" : why);
        fr_catchup_last = ok;
        C.have = 0;   // (auto goes below native only while extra ticks are allowed: the ladder is rebuilt)
    }
    return ok;
}

static const char *setting_name(int32_t s) {
    switch (s) {
    case GFXHOST_FPS_AUTO: return "auto";
    case GFXHOST_FPS_NATIVE: return "native";
    case GFXHOST_FPS_UNLOCKED: return "unlocked";
    }
    static char t[16];   // (a fixed rate: the game thread's log only)
    snprintf(t, sizeof t, "%d", (int)s);
    return t;
}
static void ladder_text(char *t, size_t n) {
    size_t k = 0;
    t[0] = 0;
    for (int i = 0; i < C.n && k + 12 < n; i++) k += (size_t)snprintf(t + k, n - k, "%s%.4g", i ? " " : "", C.rung[i]);
}
static void win_reset(uint64_t now) { C.win_t0 = now, C.win_n = C.win_late = 0; }
static void up_reset(uint64_t now) { C.up_t0 = now, C.up_n = C.up_over = 0, C.fast_t0 = now, C.fast_n = C.fast_over = 0; }

uint64_t gfxhost__fr_frame(uint64_t now, double refresh, bool vrr, uint32_t interval, int32_t setting) {
    atomic_store(&pub_refresh_known, refresh >= 1);
    if (refresh < 1) refresh = 60;
    if (interval > 4) interval = 4;
    double native = 60.0 / (interval ? interval : 1);
    // (a catch-up clock lets auto go below native, not while the library refuses its extra ticks: render skip, bench)
    bool free_ = cls_free(), below = free_ || ((fr_decl.flags & GFXHOST_FR_CATCHUP) && !native_floor() && fr_catchup_last != 0);
    if (!C.have || refresh != C.refresh || native != C.native || vrr != C.vrr || setting != C.setting ||
        vrr_min != C.vrr_min || vrr_max != C.vrr_max) {
        double was = C.have && C.i < C.n ? C.rung[C.i] : 0;
        bool first = !C.have || setting != C.setting;
        C.n = gfxhost__fr_ladder_range(refresh, vrr, vrr_min, vrr_max, native, free_, below, fr_decl.fps_max, C.rung, GFXHOST_FR_RUNGS);
        C.i = 0;
        if (!first) while (C.i < C.n - 1 && C.rung[C.i] > was + 0.5) C.i++;   // (keep the rung we were on, or the next lower)
        char lt[200];
        ladder_text(lt, sizeof lt);
        LOG("[fps] fps_target %s%s: display %.2f Hz%s, the game's native %.0f fps (interval %u), class %s; auto ladder %s fps\n",
            setting_name(setting), !free_ && setting != GFXHOST_FPS_AUTO && setting != GFXHOST_FPS_NATIVE ? " (locked: native)" : "",
            refresh, vrr ? " (VRR)" : "", native, interval, cls_name(fr_decl.timing_class), lt);
        C.refresh = refresh, C.native = native, C.vrr = vrr, C.setting = setting, C.have = 1;
        C.vrr_min = vrr_min, C.vrr_max = vrr_max;
        if (!C.up_need) C.up_need = FR_UP_BASE_NS;
        win_reset(now), up_reset(now), C.bad = 0, C.next = 0;
    }
    // Adaptive performance Off (or this lever off: render skip, GFXHOST_ADAPTIVE_LEVERS): auto holds its top rung
    int am = setting == GFXHOST_FPS_AUTO && adaptive_fps_lever();
    if (setting == GFXHOST_FPS_AUTO && !am && C.i) {
        LOG("[fps] auto: %.4g -> %.4g fps (adaptive performance off: the top rung)\n", C.rung[C.i], C.rung[0]);
        C.i = 0, C.bad = 0, C.next = 0;
        win_reset(now), up_reset(now);
    }
    double rate;
    switch (setting) {
    case GFXHOST_FPS_AUTO: rate = C.rung[C.i]; break;
    case GFXHOST_FPS_UNLOCKED:   // (NXGLUE_BENCH=unlocked, measurement: a fixed-step port is let go too, its game running faster than real time)
        rate = free_ || (gfxhost__host.setting && gfxhost__bench_word(gfxhost__getenv("NXGLUE_BENCH")) == 1) ? 0 : native;
        break;
    case GFXHOST_FPS_NATIVE: rate = native; break;
    default:   // (a fixed rate: never above the display's refresh, as the menu offers them; an ini value can be)
        rate = !free_ || setting < 3 ? native : setting > refresh + 0.5 ? refresh : setting;
        break;
    }
    uint64_t work = C.last_end && now > C.last_end ? now - C.last_end : 0;   // (the frame's own time, our wait not in it)
    if (am && work && rate > 0) {
        double per = 1e9 / rate, ns = now / 1e9;
        double comfort = native < ADAPTIVE_COMFORT_HZ ? native : ADAPTIVE_COMFORT_HZ;
        adaptive_fps_publish(C.i < C.n - 1 && C.rung[C.i + 1] >= comfort - 0.5);
        C.win_n++, C.win_late += work > per * 1.10;
        if (now - C.win_t0 >= FR_WIN_NS && C.win_n >= 10) {
            C.bad = C.win_late * 4 > C.win_n ? C.bad + 1 : 0;
            uint32_t wl = C.win_late, wn = C.win_n;
            win_reset(now);
            if (C.bad >= 2 && C.i == C.n - 1 && C.n > 1) adaptive_note_spent(ns);
            if (C.bad >= 2 && C.i < C.n - 1 && !adaptive_fps_may_down(ns, rate, C.rung[C.i + 1])) C.bad = 0;   // (the scale goes first)
            if (C.bad >= 2 && C.i < C.n - 1) {
                C.i++;
                adaptive_note_move(ADAPTIVE_LEVER_FPS, ns, rate, C.rung[C.i], "frames late two seconds running");
                if (C.moved_up_at && now - C.moved_up_at < FR_UP_FAIL_NS) {
                    C.up_need = C.up_need * 2 > FR_UP_MAX_NS ? FR_UP_MAX_NS : C.up_need * 2;   // (the try up failed)
                    if (C.fast_up) C.fast_block = now + C.up_need;                          // (a fast try: no fast path for a spell)
                }
                C.moved_up_at = 0, C.fast_up = 0;
                LOG("[fps] auto: %.4g -> %.4g fps (%u of %u frames over %.1f ms in the last second, two seconds running); "
                    "up again after %.0f s with room\n", rate, C.rung[C.i], wl, wn, per * 1.10 / 1e6, (double)C.up_need / 1e9);
                C.bad = 0, C.next = 0;
                up_reset(now);
                rate = C.rung[C.i];
            }
        }
        if (C.moved_up_at && now - C.moved_up_at >= FR_UP_FAIL_NS) {   // (the step up held: the spell is back to its base)
            if (C.up_need > FR_UP_BASE_NS)
                LOG("[fps] auto: the step up to %.4g fps held %.0f s: up again after %.0f s (was %.0f s)\n", rate,
                    (double)FR_UP_FAIL_NS / 1e9, (double)FR_UP_BASE_NS / 1e9, (double)C.up_need / 1e9);
            C.up_need = FR_UP_BASE_NS, C.moved_up_at = 0, C.fast_up = 0;
        }
        if (C.i > 0 && rate == C.rung[C.i]) {
            double pu = 1e9 / C.rung[C.i - 1];
            C.up_n++, C.up_over += work > pu * 0.85;
            C.fast_n++, C.fast_over += work > pu * FR_FAST_ROOM;
            if (C.fast_n >= 20 && C.fast_over * 20 >= C.fast_n) C.fast_t0 = now, C.fast_n = C.fast_over = 0;   // (no wide room)
            if (C.up_n >= 20 && C.up_over * 20 >= C.up_n) up_reset(now);   // (no room: the stable spell starts over)
            else if (now >= C.fast_block && now - C.fast_t0 >= FR_FAST_NS && C.fast_n >= 20 && C.fast_over * 20 < C.fast_n &&
                     adaptive_fps_may_up(ns, C.rung[C.i - 1])) {
                adaptive_note_move(ADAPTIVE_LEVER_FPS, ns, rate, C.rung[C.i - 1], "wide room");
                LOG("[fps] auto: %.4g -> %.4g fps (fast: %u of %u frames over %.1f ms in %.0f s)\n", rate, C.rung[C.i - 1],
                    C.fast_over, C.fast_n, pu * FR_FAST_ROOM / 1e6, (double)(now - C.fast_t0) / 1e9);
                C.i--, C.moved_up_at = now, C.fast_up = 1, C.next = 0, C.bad = 0;
                win_reset(now), up_reset(now);
                rate = C.rung[C.i];
            }
            else if (now - C.up_t0 >= C.up_need) {
                if (C.up_n >= 10 && C.up_over * 20 < C.up_n && adaptive_fps_may_up(ns, C.rung[C.i - 1])) {
                    adaptive_note_move(ADAPTIVE_LEVER_FPS, ns, rate, C.rung[C.i - 1], "a stable spell with room");
                    LOG("[fps] auto: %.4g -> %.4g fps (%u of %u frames over %.1f ms in %.0f s)\n", rate, C.rung[C.i - 1],
                        C.up_over, C.up_n, pu * 0.85 / 1e6, (double)(now - C.up_t0) / 1e9);
                    C.i--, C.moved_up_at = now, C.fast_up = 0, C.next = 0, C.bad = 0;
                    win_reset(now);
                    rate = C.rung[C.i];
                }
                up_reset(now);
            }
        }
    }
    atomic_store(&pub_rate_mhz, (uint32_t)(rate * 1000 + 0.5));
    atomic_store_explicit(&pub_rungs, (uint32_t)C.n, memory_order_relaxed);
    adaptive_rate_publish(rate);
    atomic_store(&pub_refresh_mhz, (uint32_t)(refresh * 1000 + 0.5));
    atomic_store(&pub_native_mhz, (uint32_t)(native * 1000 + 0.5));
    atomic_store(&pub_vrr, vrr), atomic_store(&pub_seen, 1);
    if (__builtin_expect(gfxhost__bench_unlock(), 0)) {   // (NXGLUE_BENCH=uncap: no wait, no floor, every class)
        atomic_store(&pub_rate_mhz, 0);
        adaptive_rate_publish(0);
        C.next = 0;
        return 0;
    }
    uint64_t per = rate > 0 ? (uint64_t)(1e9 / rate) : 2000000u;
    uint64_t t = now, wait = 0;
    if (C.next > now && C.next - now <= per) t = C.next, wait = C.next;
    C.next = C.next && t >= C.next && t - C.next < per ? C.next + per : t + per;   // (late by a whole period: start over)
    return wait;
}
void gfxhost__fr_waited(uint64_t now) { C.last_end = now; }

double gfxhost__fr_rate_now(void) { return atomic_load(&pub_rate_mhz) / 1000.0; }
double gfxhost__fr_refresh_now(void) { return atomic_load(&pub_refresh_mhz) / 1000.0; }
int gfxhost__fr_rungs(void) { return (int)atomic_load_explicit(&pub_rungs, memory_order_relaxed); }

bool gfxhost__fr_offered(int32_t choice) {
    if ((choice == GFXHOST_FPS_NATIVE || choice == GFXHOST_FPS_UNLOCKED) && !gfxhost__fr_merged()) return false;   // (no pacer: auto is no cap)
    if (choice == GFXHOST_FPS_AUTO || choice == GFXHOST_FPS_NATIVE || choice == GFXHOST_FPS_UNLOCKED) return true;
    if (!atomic_load(&pub_seen) || !atomic_load(&pub_refresh_known)) return true;   // (refresh not known yet: all)
    if (fabs(choice - atomic_load(&pub_native_mhz) / 1000.0) < 0.5) return false;   // (a fixed rate equal to native: "Native (N)" is that choice)
    return choice <= atomic_load(&pub_refresh_mhz) / 1000.0 + 0.5;
}

void gfxhost__fr_label(int32_t choice, const char *base, char *out, size_t n) {
    if (!atomic_load(&pub_seen)) { snprintf(out, n, "%s", base); return; }   // (before the first present)
    double r = atomic_load(&pub_rate_mhz) / 1000.0, R = atomic_load(&pub_refresh_mhz) / 1000.0;
    double nat = atomic_load(&pub_native_mhz) / 1000.0;
    bool vrr = atomic_load(&pub_vrr);
    if (choice == GFXHOST_FPS_NATIVE) snprintf(out, n, "%s (%.0f)", base, nat);
    else if (choice == GFXHOST_FPS_AUTO && C.setting == GFXHOST_FPS_AUTO) {
        if (fabs(r - R) < 0.5 && !vrr) snprintf(out, n, "%s (%.0f Hz)", base, R);
        else snprintf(out, n, "%s (%.0f of %.0f Hz%s)", base, r, R, vrr ? ", VRR" : "");
    } else if (choice == GFXHOST_FPS_AUTO) snprintf(out, n, "%s (%.0f Hz%s)", base, R, vrr ? ", VRR" : "");
    else snprintf(out, n, "%s", base);
}
