// The frame generation seam (src/nvn/fg.c, fg.h): no backend by default and then
// nothing is called; an incomplete backend is refused; the frame record's taps reach frame_end and the record opens
// fresh after each present; a repeat present closes nothing; the pacer's in-betweens at 120 Hz (t, hold / restore,
// one window composition each, spacing a refresh apart); ready / lock / budget refusals; the Stage-A adapter over the
// default (off) table. A null test backend; no GPU, simulated time.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "host.h"
#include "fg.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint64_t T = 1000000000ull;   // simulated time
static uint64_t f_now(void *ctx) { (void)ctx; return T; }
static const char *f_setting(void *ctx, const char *k) { (void)ctx; return !strcmp(k, "NXGLUE_DEBUG_FACT:interp_hz") ? "120" : NULL; }

// the null test backend: records what the pacer asked
static struct {
    int want, cap; bool usable, ready, lock;
    int frame_ends, mids_calls, makes, rotates, stats, unlocks, last_images, last_mids;
    bool last_log_next; double last_budget; float t[4];
    GfxhostFgFrame seen;
} tb;
static int tb_wanted(void) { return tb.want; }
static bool tb_frame_end(const GfxhostFgFrame *f, bool log_next) { tb.frame_ends++, tb.seen = *f, tb.last_log_next = log_next; return tb.usable; }
static int tb_mids_allowed(int mids, double budget) { tb.mids_calls++, tb.last_mids = mids, tb.last_budget = budget; return mids < tb.cap ? mids : tb.cap; }
static bool tb_ready(uint64_t f, uint64_t g, uint64_t n) { (void)f, (void)g, (void)n; return tb.ready; }
static bool tb_lock(void) { return tb.lock; }
static void tb_unlock(void) { tb.unlocks++; }
static bool tb_make_mid(float t, void *out) { CHECK(out == (void *)&tb); if (tb.makes < 4) tb.t[tb.makes] = t; tb.makes++; return true; }
static void tb_rotate(void) { tb.rotates++; }
static void tb_stats(void) { tb.stats++; }
static void tb_note_images(int made) { tb.last_images = made; }
static const GfxhostFgBackend test_be = {
    .size = sizeof test_be, .name = "test", .wanted = tb_wanted, .frame_end = tb_frame_end, .mids_allowed = tb_mids_allowed,
    .ready = tb_ready, .lock = tb_lock, .unlock = tb_unlock, .make_mid = tb_make_mid, .rotate = tb_rotate, .stats = tb_stats,
    .note_images = tb_note_images,
};

// the fake window
static struct { int holds, restores, mids, waits; uint64_t waited; } w;
static double f_hz(void *ctx, uint32_t *d) { (void)ctx; *d = 0; return 60; }
static bool f_hold(void *ctx, bool restore) { (void)ctx; if (restore) w.restores++; else w.holds++; return true; }
static void f_present_mid(void *ctx) { (void)ctx; w.mids++; gfxhost__fg_space(); T += 500000; }
static void f_wait(void *ctx, uint64_t ns) { CHECK(ctx == NULL); w.waits++, w.waited = ns; T += ns; }
static GfxhostFgEnv env = {.ctx = &tb, .out = &tb, .can_mid = true, .refresh_hz = f_hz, .hold = f_hold, .present_mid = f_present_mid, .wait_ns = f_wait};

int main(void) {
    gfxhost__host.now_ns = f_now, gfxhost__host.setting = f_setting;

    // no backend (the default): off, no FIFO, the present calls nothing
    CHECK(gfxhost__fg_backend() == NULL && gfxhost__fg_wanted() == GFXHOST_FG_OFF && !gfxhost__fg_needs_fifo());
    gfxhost__fg_present(&env, 1, 1, false);
    CHECK(w.holds == 0 && w.mids == 0 && w.waits == 0);

    // an incomplete backend is refused
    GfxhostFgBackend half = test_be;
    half.make_mid = NULL;
    gfxhost__fg_register(&half);
    CHECK(gfxhost__fg_backend() == NULL);

    // measure: frame_end with log_next, no in-betweens; the taps' inputs reach frame_end; the record opens fresh
    gfxhost__fg_register(&test_be);
    CHECK(gfxhost__fg_backend() == &test_be);
    tb.want = GFXHOST_FG_MEASURE, tb.usable = true, tb.ready = tb.lock = true, tb.cap = 3;
    GfxhostFgFrame *r = gfxhost__fg_record();
    CHECK(r->mv_scale[0] == 1 && r->mv_scale[1] == 1 && r->pre_exposure == 1 && r->flags == 0 && !r->depth.image);
    int depth_img;
    r->depth.image = &depth_img, r->depth.w = 1280, r->depth.h = 720, r->flags |= GFXHOST_FG_JITTER | GFXHOST_FG_DEPTH_REVERSED;
    r->jitter[0] = 0.25f, r->jitter[1] = -0.25f;
    gfxhost__fg_cut();
    gfxhost__fg_present(&env, 7, 7, false);
    CHECK(tb.frame_ends == 1 && tb.last_log_next && tb.seen.frame == 7 && tb.seen.depth.image == &depth_img && tb.seen.depth.w == 1280);
    CHECK(tb.seen.flags == (GFXHOST_FG_CUT | GFXHOST_FG_JITTER | GFXHOST_FG_DEPTH_REVERSED) && tb.seen.jitter[0] == 0.25f);
    CHECK(tb.mids_calls == 0 && tb.rotates == 1 && tb.stats == 1 && w.holds == 0);
    CHECK(r->flags == 0 && !r->depth.image && r->jitter[0] == 0 && r->mv_scale[0] == 1);   // (the next frame's record)
    CHECK(!gfxhost__fg_needs_fifo());   // (the test backend does not ask for FIFO)

    // a repeat present: nothing closes, the record stays open
    gfxhost__fg_cut();
    gfxhost__fg_present(&env, 8, 8, true);
    CHECK(tb.frame_ends == 1 && tb.rotates == 1 && (r->flags & GFXHOST_FG_CUT));
    gfxhost__fg_present(&env, 8, 8, false);
    CHECK(tb.frame_ends == 2 && (tb.seen.flags & GFXHOST_FG_CUT) && r->flags == 0);

    // on at 120 Hz (NXGLUE_DEBUG_FACT=interp_hz): the first frame learns the interval, then one in-between a frame at t 0.5,
    // held and restored around it, one window composition, no GPU budget known (infinite)
    tb.want = GFXHOST_FG_ON;
    gfxhost__fg_present(&env, 9, 9, false);
    CHECK(tb.makes == 0 && tb.last_images == 0);
    T += 16666667;
    gfxhost__fg_present(&env, 10, 10, false);
    CHECK(tb.last_mids == 1 && isinf(tb.last_budget) && tb.makes == 1 && fabsf(tb.t[0] - 0.5f) < 1e-6f);
    CHECK(w.holds == 1 && w.restores == 1 && w.mids == 1 && tb.unlocks == 1 && tb.last_images == 1);
    // the frame's own present right after: spaced about a 120 Hz period (0.97 / 120 s) after the in-between
    int waits0 = w.waits;
    gfxhost__fg_space();
    CHECK(w.waits == waits0 + 1 && w.waited > 7500000 && w.waited < 8100000);

    // refusals: no GPU time (the backend allows none), not ready, locked, no usable frame, no placed image
    T += 16666667;
    tb.cap = 0;
    gfxhost__fg_present(&env, 11, 11, false);
    CHECK(tb.makes == 1 && tb.last_images == 0 && w.holds == 1);
    tb.cap = 3, tb.ready = false;
    T += 16666667;
    gfxhost__fg_present(&env, 12, 12, false);
    CHECK(tb.makes == 1 && tb.last_images == 0 && w.holds == 1 && tb.unlocks == 1);
    tb.ready = true, tb.lock = false;
    T += 16666667;
    gfxhost__fg_present(&env, 13, 13, false);
    CHECK(tb.makes == 1 && tb.last_images == 0 && tb.unlocks == 1);
    tb.lock = true, tb.usable = false;
    int mc = tb.mids_calls;
    T += 16666667;
    gfxhost__fg_present(&env, 14, 14, false);
    CHECK(tb.mids_calls == mc && tb.last_images == 0);
    tb.usable = true, env.can_mid = false;
    T += 16666667;
    gfxhost__fg_present(&env, 15, 15, false);
    CHECK(tb.mids_calls == mc && tb.makes == 1);
    env.can_mid = true;
    T += 16666667;
    gfxhost__fg_present(&env, 16, 16, false);
    CHECK(tb.makes == 2 && tb.last_images == 1);

    // no backend (the default since stage-A 3c: nothing registers one): off, no FIFO, a present calls nothing
    gfxhost__fg_register(NULL);
    CHECK(gfxhost__fg_backend() == NULL && gfxhost__fg_wanted() == GFXHOST_FG_OFF && !gfxhost__fg_needs_fifo());
    int h0 = w.holds;
    gfxhost__fg_present(&env, 17, 17, false);
    CHECK(w.holds == h0);

    printf(fails ? "t_core_fg: %d FAILED\n" : "t_core_fg: PASS\n", fails);
    return fails != 0;
}
