// SPDX-License-Identifier: MIT
// gfx-host: the scene size watch (drs_watch.h): does the game's scene keep its size while its own dynamic resolution is
// meant to be off? Logs the scene size, its changes and the lever; once per frame at the present, never per draw.
// And the lever registry (include/gfxhost_drs.h, CONTRACTS §1.46): the port's hook that pins the game's own scale.
#include "drs_watch.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "gfxhost_drs.h"

uint32_t gfxhost__drs_fw, gfxhost__drs_fh, gfxhost__drs_iw, gfxhost__drs_ih;

bool gfxhost__drs_same_shape(uint32_t w1, uint32_t h1, uint32_t w2, uint32_t h2) {
    if (!h1 || !h2) return false;
    double a = (double)w1 / h1, b = (double)w2 / h2;
    return (a > b ? a - b : b - a) <= 0.03 * (a > b ? b : a);
}

int gfxhost__drs_step(GfxhostDrsWatch *d, uint32_t w, uint32_t h, uint64_t frame, char *line, int n) {
    if (w < GFXHOST__DRS_MIN_W || h < GFXHOST__DRS_MIN_H) return GFXHOST_DRS_NONE;   // (no scene pass this frame: a load, a menu)
    if (w == d->cur_w && h == d->cur_h) { d->cand_n = 0; return GFXHOST_DRS_NONE; }
    if (w != d->cand_w || h != d->cand_h || !d->cand_n) d->cand_w = w, d->cand_h = h, d->cand_n = 0, d->cand_frame = frame;
    if (++d->cand_n < GFXHOST__DRS_HOLD) return GFXHOST_DRS_NONE;
    const char *st = d->game_drs_off ? "off" : "on", *lv = d->lever ? d->lever : "none";
    int r;
    if (!d->cur_w) {
        r = GFXHOST_DRS_FIRST;
        if (line) snprintf(line, (size_t)n, "[drs] scene size %ux%u at frame %llu (game DRS %s, lever %s)\n", w, h,
                           (unsigned long long)d->cand_frame, st, lv);
    } else {
        r = GFXHOST_DRS_CHANGE;
        bool moved = gfxhost__drs_same_shape(d->cur_w, d->cur_h, w, h);
        d->changes++;
        if (moved) d->moves++;
        if (line) snprintf(line, (size_t)n, "[drs] scene size change %ux%u -> %ux%u at frame %llu (game DRS %s, lever %s): %s\n",
                           d->cur_w, d->cur_h, w, h, (unsigned long long)d->cand_frame, st, lv, moved ? "moved" : "other target");
    }
    d->cur_w = w, d->cur_h = h, d->cand_n = 0;
    return r;
}

int gfxhost__drs_first_image(GfxhostDrsWatch *d, uint32_t iw, uint32_t ih, char *line, int n) {
    if (!d->cur_w || iw < d->cur_w || ih < d->cur_h || (iw == d->cur_w && ih == d->cur_h) ||
        !gfxhost__drs_same_shape(iw, ih, d->cur_w, d->cur_h)) return GFXHOST_DRS_NONE;
    d->changes++, d->moves++;
    if (line) snprintf(line, (size_t)n, "[drs] scene size change %ux%u -> %ux%u at frame %llu (game DRS %s, lever %s; before the "
                       "first size: its image's size): moved\n", iw, ih, d->cur_w, d->cur_h, (unsigned long long)d->cand_frame,
                       d->game_drs_off ? "off" : "on", d->lever ? d->lever : "none");
    return GFXHOST_DRS_CHANGE;
}

// ---- the lever registry (gfxhost_drs.h)
static pthread_mutex_t lv_mu = PTHREAD_MUTEX_INITIALIZER;
static GfxhostGameDrsLever lv;            // (lv_mu; read-only once lv_set)
static char lv_name[48];
static atomic_int lv_set;                 // a lever is registered
static atomic_int lv_settled;             // the instance exists: the setting is cached and the lever applied
static atomic_int lv_dynres = -1;         // the cached setting (1: the game's DRS on)

static bool on_value(const char *e) { return e && *e && atoi(e) != 0; }
static bool dynres_read(void) {
    return on_value(gfxhost__getenv("NXGLUE_GAME_DYNAMIC_RESOLUTION"));
}

bool gfxhost_game_drs_off(void) {
    int v = atomic_load(&lv_dynres);
    return !(v >= 0 ? v : dynres_read());   // (before the instance: the lookup each time, never cached)
}

static void lever_apply(void) {   // (once: the first settle, or a registration after it)
    bool off = gfxhost_game_drs_off();
    LOG("[drs] lever %s (%s): game DRS %s\n", lv_name, lv.flags & GFXHOST_GAME_DRS_LEVER_GPU_TIMER ? "the GPU timer, this port's"
        : lv.flags & GFXHOST_GAME_DRS_LEVER_GPU_FROZEN ? "the frozen GPU counters, this port's"
        : "port hook", off ? "off, the game's scale pinned" : "on, the game's scaler runs");
    if (lv.apply) lv.apply(lv.ctx, off);
}

void gfxhost__drs_settle(void) {
    if (atomic_load(&lv_settled)) return;
    pthread_mutex_lock(&lv_mu);
    if (!atomic_load(&lv_settled)) {
        atomic_store(&lv_dynres, dynres_read() ? 1 : 0);
        atomic_store(&lv_settled, 1);
        if (atomic_load(&lv_set)) lever_apply();
    }
    pthread_mutex_unlock(&lv_mu);
}

uint32_t gfxhost_game_drs_lever(const GfxhostGameDrsLever *l) {
    if (!l || l->size < offsetof(GfxhostGameDrsLever, ctx) + sizeof l->ctx || !l->name || !*l->name ||
        (l->flags & ~(GFXHOST_GAME_DRS_LEVER_GPU_TIMER | GFXHOST_GAME_DRS_LEVER_GPU_FROZEN)) ||
        (l->flags & GFXHOST_GAME_DRS_LEVER_GPU_TIMER && l->flags & GFXHOST_GAME_DRS_LEVER_GPU_FROZEN) ||
        (!l->apply && !(l->flags & (GFXHOST_GAME_DRS_LEVER_GPU_TIMER | GFXHOST_GAME_DRS_LEVER_GPU_FROZEN))))
        return GFXHOST_E_INVALID;
    pthread_mutex_lock(&lv_mu);
    if (atomic_load(&lv_set)) {
        pthread_mutex_unlock(&lv_mu);
        return GFXHOST_E_BUSY;
    }
    memcpy(&lv, l, sizeof lv);
    snprintf(lv_name, sizeof lv_name, "%s", l->name);
    lv.name = lv_name;
    atomic_store(&lv_set, 1);
    if (atomic_load(&lv_settled)) lever_apply();
    pthread_mutex_unlock(&lv_mu);
    return GFXHOST_OK;
}

void gfxhost__drs_reset_for_test(void) {   // (tests/core/t_core_drswatch.c only: forget the lever and the cached setting)
    pthread_mutex_lock(&lv_mu);
    memset(&lv, 0, sizeof lv), lv_name[0] = 0;
    atomic_store(&lv_set, 0), atomic_store(&lv_settled, 0), atomic_store(&lv_dynres, -1);
    pthread_mutex_unlock(&lv_mu);
}

int gfxhost__drs_lever(const char **name) {
    if (!atomic_load(&lv_set)) return GFXHOST__DRS_LEVER_NONE;
    if (name) *name = lv_name;
    return lv.flags & GFXHOST_GAME_DRS_LEVER_GPU_TIMER ? GFXHOST__DRS_LEVER_GPU_TIMER
         : lv.flags & GFXHOST_GAME_DRS_LEVER_GPU_FROZEN ? GFXHOST__DRS_LEVER_GPU_FROZEN : GFXHOST__DRS_LEVER_HOOK;
}

uint64_t gfxhost__drs_fast_gpu_div(const char **why) {
    gfxhost__drs_settle();
    const char *e = gfxhost__getenv("GFXHOST_FAST_GPU_TIME");
    long long v = e && *e ? atoll(e) : 0;
    switch (gfxhost__drs_lever(NULL)) {
    case GFXHOST__DRS_LEVER_HOOK:   // the port pins the scale itself: the counters tell the truth
        if (why) *why = "a port hook holds the game's scale (GFXHOST_FAST_GPU_TIME ignored)";
        return 1;
    case GFXHOST__DRS_LEVER_GPU_FROZEN:   // the counters are frozen instead (gfxhost__drs_counter_frozen)
        if (why) *why = "the port's frozen-counter lever (no division)";
        return 1;
    case GFXHOST__DRS_LEVER_GPU_TIMER:   // the port's own lever is the timer: only with game DRS off
        if (why) *why = "the port's lever (game DRS off)";
        return gfxhost_game_drs_off() ? (v >= 2 ? (uint64_t)v : 256u) : 1;
    default:   // DEPRECATED fallback (proposal step R removes it): no port hook, the setting alone
        if (why) *why = v >= 2 ? "DEPRECATED: GFXHOST_FAST_GPU_TIME without a port lever (gfxhost_game_drs_lever)"
                               : "no port lever, no GFXHOST_FAST_GPU_TIME";
        return v >= 2 ? (uint64_t)v : 1;
    }
}
bool gfxhost__drs_counter_frozen(void) {
    gfxhost__drs_settle();
    return gfxhost__drs_lever(NULL) == GFXHOST__DRS_LEVER_GPU_FROZEN && gfxhost_game_drs_off();
}

// ---- the watch
static GfxhostDrsWatch g_w;
static int g_started;

void gfxhost__drs_start_line(char *out, int n) {
    char why[128] = "no port hook, no lever setting";
    const char *name = "", *f = gfxhost__getenv("GFXHOST_FAST_GPU_TIME"), *c = gfxhost__getenv("GFXHOST_COUNTER");
    long fg = f && *f ? strtol(f, NULL, 10) : 0;
    bool set_off = gfxhost_game_drs_off();
    int k = gfxhost__drs_lever(&name);
    g_w.game_drs_off = false, g_w.lever = "none";
    if (k == GFXHOST__DRS_LEVER_HOOK) {
        g_w.game_drs_off = set_off, g_w.lever = "port_hook";
        snprintf(why, sizeof why, "%s%s", name, set_off ? "" : ", released: game_dynamic_resolution=1");
    } else if (k == GFXHOST__DRS_LEVER_GPU_TIMER) {
        g_w.game_drs_off = set_off, g_w.lever = "port_hook";
        snprintf(why, sizeof why, "%s: gpu_timer %ld%s", name, fg >= 2 ? fg : 256, set_off ? "" : ", released: game_dynamic_resolution=1");
    } else if (k == GFXHOST__DRS_LEVER_GPU_FROZEN) {
        g_w.game_drs_off = set_off, g_w.lever = "port_hook";
        snprintf(why, sizeof why, "%s: gpu_frozen%s", name, set_off ? "" : ", released: game_dynamic_resolution=1");
    } else if (c && !strcmp(c, "frozen")) {
        g_w.game_drs_off = true, g_w.lever = "gpu_frozen";
        snprintf(why, sizeof why, "deprecated: no port hook; GFXHOST_COUNTER=frozen");
    } else if (fg >= 2) {
        g_w.game_drs_off = true, g_w.lever = "gpu_timer";
        snprintf(why, sizeof why, "deprecated: no port hook; GFXHOST_FAST_GPU_TIME=%ld", fg);
    } else if (set_off) {
        snprintf(why, sizeof why, "game_dynamic_resolution=0 but no port hook and no lever setting: nothing holds it");
    }
    snprintf(out, (size_t)n, "[drs] game DRS: %s, lever %s (%s)\n", g_w.game_drs_off ? "off" : "on", g_w.lever, why);
}

void gfxhost__drs_frame_end(uint64_t frame) {
    char line[256];
    if (!g_started) {
        g_started = 1;
        gfxhost__drs_settle();
        gfxhost__drs_start_line(line, sizeof line);
        LOG("%s", line);
    }
    uint32_t w = gfxhost__drs_fw, h = gfxhost__drs_fh, iw = gfxhost__drs_iw, ih = gfxhost__drs_ih;
    gfxhost__drs_fw = gfxhost__drs_fh = gfxhost__drs_iw = gfxhost__drs_ih = 0;
    int r = gfxhost__drs_step(&g_w, w, h, frame, line, sizeof line);
    if (r == GFXHOST_DRS_FIRST) {
        LOG("%s", line);
        if (gfxhost__drs_first_image(&g_w, iw, ih, line, sizeof line) == GFXHOST_DRS_CHANGE) LOG("%s", line);
    } else if (r == GFXHOST_DRS_CHANGE && g_w.changes <= GFXHOST__DRS_LOG_MAX) LOG("%s", line);
    else if (r == GFXHOST_DRS_CHANGE && g_w.changes == GFXHOST__DRS_LOG_MAX + 1)
        LOG("[drs] more than %u scene size changes: no more change lines\n", GFXHOST__DRS_LOG_MAX);
}
