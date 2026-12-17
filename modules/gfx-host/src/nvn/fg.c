// Frame generation seam: the shared pacer/scheduler and the frame record (fg.h). No Vulkan here: the present's side
// comes in GfxhostFgEnv (vulkan/device.c), so tests/core/t_core_fg.c drives it with a test backend and a fake window.
// The pacing is the one the present had inline before (moved from vulkan/device.c ip_mids / ip_space / ip_log).
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "fg.h"

static const GfxhostFgBackend *g_be;   // (NULL: none, the default)
static GfxhostFgFrame g_rec;           // (the open frame record: the execution side's)
static void (*g_wait)(void *ctx, uint64_t ns);   // (the present's sleep, GfxhostFgEnv wait_ns; kept for the frame's own present, ctx NULL)

static void rec_reset(void) {
    memset(&g_rec, 0, sizeof g_rec);
    g_rec.mv_scale[0] = g_rec.mv_scale[1] = 1, g_rec.pre_exposure = 1;
}
static bool be_complete(const GfxhostFgBackend *b) {   // (every entry set: the pacer calls them unchecked)
    if (!b || b->size < sizeof *b) return false;
    const void *const *f = (const void *const *)&b->wanted;
    for (size_t i = 0; i < (sizeof *b - offsetof(GfxhostFgBackend, wanted)) / sizeof(void *); i++) if (!f[i]) return false;
    return true;
}
void gfxhost__fg_register(const GfxhostFgBackend *b) {
    if (b && !be_complete(b)) { LOG("[fg] backend %s: incomplete table (not used)\n", b->name ? b->name : "?"); return; }
    g_be = b;
    rec_reset();
    if (b) LOG("[fg] backend: %s\n", b->name ? b->name : "?");
}
const GfxhostFgBackend *gfxhost__fg_backend(void) { return g_be; }
int gfxhost__fg_wanted(void) { return g_be ? g_be->wanted() : GFXHOST_FG_OFF; }
bool gfxhost__fg_needs_fifo(void) { return g_be && (g_be->flags & GFXHOST_FG_NEEDS_FIFO) && g_be->wanted() == GFXHOST_FG_ON; }
GfxhostFgFrame *gfxhost__fg_record(void) { return &g_rec; }
void gfxhost__fg_cut(void) { g_rec.flags |= GFXHOST_FG_CUT; }

// Presents one refresh period apart (Frame Generation on): an in-between and its frame's image presented back to back
// - within a millisecond - left their spacing to FIFO, and through the compositor (and Parsec on top) some were merged
// or dropped: 120 presents a second showed as jerky motion. Each waits until a period after the one before
// (NXGLUE_DEBUG_TEST=interp_spacing=0: not, research).
static double ip_hz;            // (the refresh rate the in-betweens are made for; 0: none being made)
static double ip_rate;          // (stats: the refresh rate in use, learned or the display's - with in-betweens or not)
static bool ip_restart;         // (Frame Generation was off: nothing learned or counted before counts)
static bool ip_new_interval, ip_new_rate;  // (after a restart: the game's interval and the display's rate measured again)
static uint64_t ip_log_last;
static uint64_t ip_last_present;
// (stats, ip_log: where the window's presents fell short of the refresh rate - gaps over 1.5 refresh periods, waits
// that overslept by over half a period, and in-betweens not made, by reason)
enum { IP_NOT_ALLOWED, IP_LOCKED, IP_NO_HOLD, IP_NOT_PREPARED, IP_CAPPED, IP_NO_BLEND, IP_NO_GPU, IP_NREASONS };
static uint64_t ip_presents, ip_gaps, ip_overslept, ip_not_made[IP_NREASONS];
static double ip_gap_max;
void gfxhost__fg_space(void) {
    static int on = -1;
    if (on < 0) on = !gfxhost__getenv("NXGLUE_DEBUG_TEST:interp_spacing") || atoi(gfxhost__getenv("NXGLUE_DEBUG_TEST:interp_spacing"));
    uint64_t now = gfxhost__now_ns();
    if (on && ip_hz > 0 && ip_last_present) {
        uint64_t target = ip_last_present + (uint64_t)(0.97e9 / ip_hz);
        if (now < target && target - now < 50000000ull) {
            if (g_wait) g_wait(NULL, target - now);
            else gfxhost__sleep_rel_ns(target - now);
            now = gfxhost__now_ns();
            ip_overslept += now > target && now - target > 0.5e9 / ip_hz;
        }
    }
    if (ip_hz > 0 && ip_last_present && now > ip_last_present) {
        double gap = (now - ip_last_present) / 1e6;
        ip_gaps += gap > 1.5e3 / ip_hz;
        ip_gap_max = fmax(ip_gap_max, gap);
    }
    ip_presents++;
    ip_last_present = now;
}
static void ip_log(void) {
    uint64_t now = gfxhost__now_ns();
    if (!ip_log_last) ip_log_last = now;
    if (now - ip_log_last < 2000000000ull) return;
    double dt = (now - ip_log_last) / 1e9;
    static const char *why[IP_NREASONS] = {"cut", "busy", "no copy", "not prepared", "lower display rate", "no blend", "no GPU time"};
    char nm[200] = "";
    int o = 0;
    for (int i = 0; i < IP_NREASONS; i++)
        if (ip_not_made[i]) o += snprintf(nm + o, sizeof nm - (size_t)o, " %s %llu", why[i], (unsigned long long)ip_not_made[i]);
    if (ip_rate > 0 || o)
        LOG("[interp] presents %.1f/s for %.0f Hz, gaps over 1.5 refreshes %llu (longest %.1f ms), waits overslept %llu | frames without in-betweens:%s\n",
            ip_presents / dt, ip_rate, (unsigned long long)ip_gaps, ip_gap_max, (unsigned long long)ip_overslept, o ? nm : " none");
    ip_presents = ip_gaps = ip_overslept = 0, ip_gap_max = 0;
    memset(ip_not_made, 0, sizeof ip_not_made);
    ip_log_last = now;
}
static int ip_mids(const GfxhostFgEnv *e, uint64_t frame, uint64_t game_frame) {  // (the in-betweens shown)
    static uint64_t prev_ns;
    static double interval_ns;  // (smoothed: the game's frame interval)
    static double win_sum, win_max;  // (the raw intervals of the current 30-frame check)
    uint64_t now = gfxhost__now_ns();
    if (ip_new_interval) prev_ns = 0, interval_ns = 0, ip_new_interval = false;
    if (prev_ns && now > prev_ns) {
        double d = (double)(now - prev_ns);
        interval_ns = interval_ns > 0 && d < 4 * interval_ns ? interval_ns + (d - interval_ns) * 0.1 : d;
        win_sum += d, win_max = fmax(win_max, d);
    }
    prev_ns = now;
    if (!e->can_mid || interval_ns <= 0) return 0;
    // The refresh rate the window's presents really get: the display's own (SDL), unless the frames with in-betweens
    // showed fewer - a virtual display (Parsec: 120 Hz reported, presents paced at 60) held each image two refreshes
    // and the game fell to its 30 fps mode. Learned from those frames, kept while the display reports the same rate.
    // In-betweens only from 100 Hz: never at the cost of the game's own 60.
    // (gameplay only, three 30-frame checks in a row, each steady - no frame over 1.5x the check's average: a movie's,
    // a load's or a resolution change's hitches aren't the display. A cap is tried again after 10 s of the game at its
    // 60 - 20 s, 40 s... up to 5 min each time it comes back: an 8x resolution scale's slow frames learned 61 Hz once,
    // and nothing measured again.)
    // NXGLUE_DEBUG_FACT=interp_hz=<hz> (tests): that refresh rate, nothing learned.
    static double hz_seen, hz_cap, hz_env = -1;
    static int mids_last, settle, slow_checks, full_rate, retry_after = 600;
    if (hz_env < 0) hz_env = gfxhost__getenv("NXGLUE_DEBUG_FACT:interp_hz") ? atof(gfxhost__getenv("NXGLUE_DEBUG_FACT:interp_hz")) : 0;
    if (ip_new_rate) hz_seen = 0, mids_last = 0, ip_new_rate = false;  // (a learned rate starts over: logged and measured again)
    uint32_t did = 0;
    double rr = e->refresh_hz(e->ctx, &did);   // (the port's window system: its display's mode)
    double hz = rr > 1 ? rr : 60;
    if (hz != hz_seen) {
        LOG("[interp] display %u: %.2f Hz (SDL)%s\n", (unsigned)did, hz, hz_env > 0 ? " - NXGLUE_DEBUG_FACT=interp_hz overrides it" : "");
        hz_seen = hz, hz_cap = 0, settle = slow_checks = full_rate = 0, retry_after = 600;
    }
    if (hz_env > 0) hz = hz_env;
    bool playing = hz_env <= 0;   // (the library knows no game state: always in play)
    if (playing && mids_last > 0 && ++settle >= 30) {  // (30 frames with in-betweens)
        double expect = (mids_last + 1) * 1e9 / (hz_cap > 0 ? fmin(hz, hz_cap) : hz), mean = win_sum / settle;
        bool steady = win_max < 1.5 * mean;
        settle = 0;
        slow_checks = steady && mean > 1.3 * expect ? slow_checks + 1 : 0;
        if (slow_checks >= 3) {
            hz_cap = (mids_last + 1) * 1e9 / mean;
            slow_checks = full_rate = 0;
            static int nlog;
            if (nlog++ < 10) LOG("[interp] the display shows %.0f images a second, not %.0f: in-betweens for %.0f Hz\n", hz_cap, hz, hz_cap);
        }
    }
    if (!playing || mids_last == 0 || settle == 0) win_sum = win_max = 0;  // (a check counts its own 30 frames)
    if (hz_cap > 0 && hz_cap < hz) {  // (trying the display's rate again)
        full_rate = playing && interval_ns < 1.1e9 / 60 ? full_rate + 1 : 0;
        if (full_rate >= retry_after) {
            LOG("[interp] trying %.0f Hz again (the game held 60 for %d s)\n", hz, retry_after / 60);
            hz_cap = 0, full_rate = settle = slow_checks = 0;
            retry_after = retry_after * 2 > 18000 ? 18000 : retry_after * 2;
        }
    }
    if (hz_env <= 0 && hz_cap > 0 && hz_cap < hz) hz = hz_cap;
    // (counted for the game's own 60, not the measured interval: a game slowed to its 30 fps mode got more in-betweens,
    // which held it at 30)
    int mids = hz >= 100 ? (int)lround(hz / 60.0) - 1 : 0;
    if (mids > 3) mids = 3;
    ip_rate = hz;
    if (mids < 1) { ip_not_made[IP_CAPPED] += hz_cap > 0; mids_last = 0; ip_hz = 0; return 0; }
    if (mids != mids_last) settle = slow_checks = 0;
    mids_last = mids;
    // The GPU's time goes to the game's frames first (as on Metal, metal.m): in-betweens only in what a game frame
    // leaves of its interval - the game's own GPU time (the in-betweens' submissions aren't counted there, exec.c);
    // the backend says how many of its in-betweens fit. Fewer than the refresh rate wants: evenly spaced, each shown
    // longer. NXGLUE_DEBUG_TEST=interp_gpu_budget=0: all made (research).
    double budget = INFINITY;
    {
        static int budget_on = -1;
        if (budget_on < 0) { const char *v = gfxhost__getenv("NXGLUE_DEBUG_TEST:interp_gpu_budget"); budget_on = !v || atoi(v); }
        double game = -1;   // (no game frame GPU time source: no budget)
        double D = fmin(fmax(interval_ns / 1e6, 16.667), 50);
        if (budget_on && game >= 0) budget = 0.9 * D - game;
    }
    int allowed = g_be->mids_allowed(mids, budget);
    if (allowed > mids) allowed = mids;
    if (allowed < 1) { ip_not_made[IP_NO_GPU]++; ip_hz = 0; return 0; }
    ip_hz = hz * (allowed + 1) / (mids + 1);  // (presents spaced for the images made)
    if (!g_be->ready(frame, game_frame, now)) { ip_not_made[IP_NOT_ALLOWED]++; return 0; }
    if (!g_be->lock()) { ip_not_made[IP_LOCKED]++; return 0; }
    int made = 0;
    if (e->hold(e->ctx, false)) {
        for (int m = 1; m <= allowed; m++) {
            if (!g_be->make_mid((float)m / (float)(allowed + 1), e->out)) break;
            e->present_mid(e->ctx);
            made++;
        }
        e->hold(e->ctx, true);
        if (!made) ip_not_made[IP_NOT_PREPARED]++;
    } else ip_not_made[IP_NO_HOLD]++;
    g_be->unlock();
    return made;
}

void gfxhost__fg_present(const GfxhostFgEnv *e, uint64_t frame, uint64_t game_frame, bool repeat) {
    if (!g_be) return;   // (no backend: nothing, the present as it was)
    if (repeat) return;  // (the same image again: the record stays open)
    int want = g_be->wanted();
    if (want == GFXHOST_FG_ON && ip_restart) {  // (turned on again: the stats from now, and measured again)
        ip_restart = false, ip_new_interval = ip_new_rate = true;
        ip_last_present = ip_log_last = 0;
        ip_presents = ip_gaps = ip_overslept = 0, ip_gap_max = 0;
        memset(ip_not_made, 0, sizeof ip_not_made);
    }
    g_rec.frame = frame;
    g_wait = e->wait_ns;
    bool blend = g_be->frame_end(&g_rec, want != GFXHOST_FG_OFF);
    if (want == GFXHOST_FG_ON) {
        if (blend) g_be->note_images(ip_mids(e, frame, game_frame));
        else ip_not_made[IP_NO_BLEND]++, g_be->note_images(0);
    }
    g_be->rotate();
    rec_reset();   // (the next frame's record opens)
    if (want != GFXHOST_FG_OFF) g_be->stats();
    if (want == GFXHOST_FG_ON) ip_log();
    else ip_restart = true, ip_hz = ip_rate = 0;  // (off: the next on starts fresh)
}
