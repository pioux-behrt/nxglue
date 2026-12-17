// gfx-host: frames (CONTRACTS §1.8 stats, §2.5 the freeze at the first present, §3 serials and setter numbers, §4
// MANUAL_RENDER; decision D16). A frame has two moments:
//   recorded  the guest's present (nvnQueuePresentTexture, on its thread): the next present serial and guest frame,
//             the setter number under inst->lock (the lock gfxhost__setter_done takes, so setter n is in present P
//             exactly when it returned before P was recorded), and the freeze of an OPEN id at the first one;
//   executed  the frame's work submitted (the core's render thread, or gfxhost_test_run_frames under MANUAL_RENDER):
//             its GfxhostFrameRecord kept in a ring of GFXHOST_STATS_HISTORY, then EV_FRAME (lossy).
// Until M1b the moments come from the stage-A core through the C0 bridge (bridge.c), so only the instance the core is
// attached to has frames. present_record (lane R) needs a target to draw on: it comes with that target (C2b, D16).
// SPDX-License-Identifier: MIT
#include "api.h"

#include <string.h>
#include <time.h>

static int pending_full(const GfxhostInstance *inst) { return inst->fr_pend_n == GFXHOST__FRAMES_PENDING; }

void gfxhost__frame_recorded(GfxhostInstance *inst) {
    uint64_t *scratch = NULL;
    GfxhostJob *pw = NULL;
    pthread_mutex_lock(&inst->lock);
    // §2.5: OPEN -> FROZEN at the first recorded present (id_frozen_by 2; no code: OFF). The freeze's sort buffer and
    // prewarm job are made first, as prep_add makes them; without memory the id stays OPEN and the next present
    // tries again (logged: a present has no call to fail)
    int freeze = inst->cache.id_state == GFXHOST_ID_OPEN;
    if (freeze && inst->shader_count) {
        scratch = gfxhost__calloc(&inst->fs, inst->shader_count, sizeof *scratch);
        if (scratch && inst->cache.prewarm_state == GFXHOST_PREWARM_WAITING && !(pw = gfxhost__prewarm_job(inst)))
            gfxhost__free(scratch), scratch = NULL;
        if (!scratch) {
            freeze = 0;
            gfxhost__log(inst, GFXHOST_LOG_WARN, "frames: no memory for the freeze at present %llu: the id stays open",
                         (unsigned long long)inst->present_serial + 1);
        }
    }
    uint64_t serial = ++inst->present_serial;
    inst->guest_frame++;
    gfxhost__rules_at_present(inst, serial);   // (D27: plain enables of draw-time rules)
    if (pending_full(inst)) {   // (no frame ran for that long: the oldest record is dropped, logged once)
        inst->fr_pend_head = (inst->fr_pend_head + 1) % GFXHOST__FRAMES_PENDING, inst->fr_pend_n--;
        if (!inst->fr_pend_warned++) gfxhost__log(inst, GFXHOST_LOG_WARN, "frames: %u presents recorded and none run",
                                                  GFXHOST__FRAMES_PENDING);
    }
    GfxhostFramePending *p = &inst->fr_pend[(inst->fr_pend_head + inst->fr_pend_n++) % GFXHOST__FRAMES_PENDING];
    p->serial = serial, p->frame = inst->guest_frame, p->setter_seq = atomic_load(&inst->setter_seq);
    p->recorded_ns = gfxhost__now_ns(inst);
    p->out = inst->out, p->paced = 0;   // (D20: the setters with a number <= setter_seq, as one state)
    int layers = 0;
    if (freeze) {
        pw = gfxhost__id_freeze(inst, 2, serial, scratch, pw);
        layers = inst->cache.id_state == GFXHOST_ID_FROZEN && inst->cache.game_dir[0];
    }
    pthread_mutex_unlock(&inst->lock);
    gfxhost__free(scratch);
    gfxhost__rules_after_present(inst);   // (D39) EV_RETRANSLATED for the rules applied at this present
    if (!freeze) return;
    if (layers) gfxhost__layers_after_freeze(inst);
    if (pw) gfxhost__sched_push(inst, &inst->sched, pw);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0);
    gfxhost__io_housekeep(inst);   // (D34)
}

void gfxhost__out_init(GfxhostOut *o) {
    memset(o, 0, sizeof *o);
    o->crop[2] = o->crop[3] = 1.0f;
    o->filter = GFXHOST_FILTER_LINEAR;
    o->rotation = GFXHOST_ROTATE_0;
    o->pacing.size = (uint32_t)sizeof o->pacing, o->pacing.policy = GFXHOST_PACE_TRUTHFUL;
    o->scale.size = (uint32_t)sizeof o->scale, o->scale.mode = GFXHOST_SCALE_MATCH;
}

// NXGLUE_BENCH=uncap (CONTRACTS §1.22), read through the instance setting lookup (F5.4: no environment read here); see nvn/bench_unlock.h
static int bench_unlock(GfxhostInstance *inst) {
    static int v = -1;
    if (__builtin_expect(v < 0, 0)) {
        const char *e = gfxhost__setting_lookup(inst, "NXGLUE_BENCH", NULL);
        v = e && !strncmp(e, "uncap", 5) && (!e[5] || e[5] == ':') ? 1 : 0;
    }
    return v;
}

// The wait until a paced present may go (D20). FIXED (CONTRACTS §1.6 r12): one present every display_ticks display
// refreshes, else every target_interval_ns, from the previous executed frame, whatever the game's interval, never
// holding. With no display a refresh is GFXHOST__NOMINAL_REFRESH_NS. TRUTHFUL and HOLD wait for the display only,
// so with none they don't wait (the game's interval paces the swapchain from C3).
// With the display clock running (the VSYNC thread, D24) display_ticks counts its ticks: the frame goes at the n-th
// tick after the previous frame's, so presents line up with the refreshes; without it, n refresh periods of time.
static uint64_t pace_interval(GfxhostInstance *inst, const GfxhostPacing *p) {
    if (p->policy != GFXHOST_PACE_FIXED) return 0;
    return p->display_ticks ? (uint64_t)p->display_ticks * gfxhost__refresh_ns(inst) : p->target_interval_ns;
}
void gfxhost__sleep_until(GfxhostInstance *inst, uint64_t t) {
    if (inst->has_platform && inst->platform.sleep_until_ns) {
        inst->platform.sleep_until_ns(inst->platform.ctx, t);
        return;
    }
    for (int i = 0; i < 1000; i++) {   // (bounded: a port clock that doesn't move ends it after a thousand naps)
        uint64_t now = gfxhost__now_ns(inst);
        if (now >= t) return;
        uint64_t d = t - now;
        struct timespec ts = { (time_t)(d / 1000000000u), (long)(d % 1000000000u) };
        nanosleep(&ts, NULL);
    }
}
int gfxhost__frame_pace(GfxhostInstance *inst, GfxhostOut *out) {
    pthread_mutex_lock(&inst->lock);
    if (!inst->fr_pend_n) {
        if (out) gfxhost__out_init(out);
        pthread_mutex_unlock(&inst->lock);
        return 0;
    }
    GfxhostFramePending *p = &inst->fr_pend[inst->fr_pend_head];
    if (out) *out = p->out;
    int wait = !p->paced;
    p->paced = 1;
    uint64_t iv = pace_interval(inst, &p->out.pacing), last = inst->fr_last_ns, last_tick = inst->fr_last_tick;
    uint32_t ticks = p->out.pacing.policy == GFXHOST_PACE_FIXED ? p->out.pacing.display_ticks : 0;
    pthread_mutex_unlock(&inst->lock);
    if (!wait || !iv || !last || __builtin_expect(bench_unlock(inst), 0)) return 1;   // (NXGLUE_BENCH=uncap: no wait)
    uint64_t now_tick;
    if (ticks && last_tick && gfxhost__vsync_tick(inst, &now_tick)) {   // (bounded: a stalled clock can't hold a frame)
        gfxhost__vsync_wait(inst, last_tick + ticks, iv + 100000000u);
        return 1;
    }
    uint64_t gen = gfxhost__cancel_gen(inst), t = last + iv;   // (cancel_waits ends it, C4: naps of at most 2 ms)
    if (inst->has_platform && inst->platform.sleep_until_ns) {
        gfxhost__sleep_until(inst, t);   // (the port's sleep: not interruptible)
        return 1;
    }
    uint64_t now0 = gfxhost__now_ns(inst), naps = (t > now0 ? (t - now0) / 2000000u : 0) + 1000u;
    for (uint64_t i = 0; i < naps && gfxhost__cancel_gen(inst) == gen; i++) {   // (bounded: a clock that doesn't move)
        uint64_t now = gfxhost__now_ns(inst);
        if (now >= t) break;
        uint64_t d = t - now < 2000000u ? t - now : 2000000u;
        struct timespec ts = { 0, (long)d };
        nanosleep(&ts, NULL);
    }
    return 1;
}

// The render scale (D26, CONTRACTS §1.6 set_render_scale), relative to the presented texture's guest size gw x gh
// (the stage-A core scales each 16:9 render target by it): MATCH fits the output (ow x oh; none: 1), FIXED renders
// the presented texture at width x height, FACTOR multiplies the game's size. Each axis is kept to 1/16 .. 16 and to
// the 16384-pixel texture limit for the presented size.
#define GFXHOST__SCALE_MIN (1.0f / 16.0f)
#define GFXHOST__SCALE_MAX 16.0f
#define GFXHOST__TEX_MAX 16384.0f
int gfxhost__scale_compute(const GfxhostRenderScale *s, uint32_t gw, uint32_t gh, uint32_t ow, uint32_t oh,
                           float *sx, float *sy) {
    if (!gw || !gh) { *sx = *sy = 1.0f; return 0; }
    float x = 1.0f, y = 1.0f;
    if (s->mode == GFXHOST_SCALE_FIXED) x = (float)s->width / (float)gw, y = (float)s->height / (float)gh;
    else if (s->mode == GFXHOST_SCALE_FACTOR) x = y = s->factor;
    else if (ow && oh) {   // MATCH with an output: fitted, the game's shape kept
        float fx = (float)ow / (float)gw, fy = (float)oh / (float)gh;
        x = y = fx < fy ? fx : fy;
    }
    int clamped = 0;
    float lim_x = GFXHOST__TEX_MAX / (float)gw, lim_y = GFXHOST__TEX_MAX / (float)gh;
    if (x > lim_x) x = lim_x, clamped = 1;
    if (y > lim_y) y = lim_y, clamped = 1;
    if (x > GFXHOST__SCALE_MAX) x = GFXHOST__SCALE_MAX, clamped = 1;
    if (y > GFXHOST__SCALE_MAX) y = GFXHOST__SCALE_MAX, clamped = 1;
    if (x < GFXHOST__SCALE_MIN) x = GFXHOST__SCALE_MIN, clamped = 1;
    if (y < GFXHOST__SCALE_MIN) y = GFXHOST__SCALE_MIN, clamped = 1;
    *sx = x, *sy = y;
    return clamped;
}

void gfxhost__render_scale_of(GfxhostInstance *inst, uint32_t gw, uint32_t gh, float *sx, float *sy) {
    pthread_mutex_lock(&inst->lock);
    if (!inst->fr_pend_n) { pthread_mutex_unlock(&inst->lock); return; }
    GfxhostRenderScale s = inst->fr_pend[inst->fr_pend_head].out.scale;
    pthread_mutex_unlock(&inst->lock);
    uint32_t ow = 0, oh = 0;   // (attached: the output as the user sees it, D25; read without pt_mu: a size, once)
    if (inst->sc) {
        ow = inst->sc_turns & 1u ? inst->sc_h : inst->sc_w;
        oh = inst->sc_turns & 1u ? inst->sc_w : inst->sc_h;
    }
    if (gfxhost__scale_compute(&s, gw, gh, ow, oh, sx, sy) && !inst->scale_warned++)
        gfxhost__log(inst, GFXHOST_LOG_WARN, "frames: render scale %.3f x %.3f of a %ux%u presented texture is past "
                     "the limits (1/16 .. 16, 16384 pixels): clamped", (double)*sx, (double)*sy, gw, gh);
}

void gfxhost__frame_executed(GfxhostInstance *inst, uint64_t draws) {
    gfxhost__frame_pace(inst, NULL);   // (a frame whose target wasn't made: its wait is still due)
    pthread_mutex_lock(&inst->lock);
    if (!inst->fr_pend_n) { pthread_mutex_unlock(&inst->lock); return; }   // (dropped: pending_full)
    GfxhostFramePending p = inst->fr_pend[inst->fr_pend_head];
    inst->fr_pend_head = (inst->fr_pend_head + 1) % GFXHOST__FRAMES_PENDING, inst->fr_pend_n--;
    uint64_t now = gfxhost__now_ns(inst);
    GfxhostFrameRecord *r = &inst->fr_hist[p.serial % GFXHOST_STATS_HISTORY];
    memset(r, 0, sizeof *r);
    r->size = (uint32_t)sizeof *r;
    r->serial = p.serial, r->frame = p.frame, r->setter_seq_applied = p.setter_seq;
    r->draws = draws > UINT32_MAX ? UINT32_MAX : (uint32_t)draws;
    r->render_ns = now > p.recorded_ns ? now - p.recorded_ns : 0;
    r->presented_ns = now;
    r->present_interval_ns = inst->fr_last_ns && now > inst->fr_last_ns ? now - inst->fr_last_ns : 0;
    inst->fr_last_ns = now;
    uint64_t tick = 0;
    inst->fr_last_tick = gfxhost__vsync_tick(inst, &tick) ? tick : 0;   // (vs_mu inside inst->lock: never the reverse)
    inst->fr_done = p.serial;
    pthread_mutex_unlock(&inst->lock);
    gfxhost__event_post_frame(inst, GFXHOST__EV_FRAME_KIND, p.frame, p.serial, 0);
    gfxhost__io_frame(inst);   // (D34) the run's cache housekeeping, the periodic pipeline save
}

GfxhostResult gfxhost__frame_stats(GfxhostInstance *inst, uint64_t serial, GfxhostFrameRecord *out, const char *call) {
    pthread_mutex_lock(&inst->lock);
    uint64_t done = inst->fr_done;
    if (!serial) serial = done;
    if (!serial || serial > done || done - serial >= GFXHOST_STATS_HISTORY) {
        pthread_mutex_unlock(&inst->lock);
        if (!done) return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no frame %llu: no frame has finished", (unsigned long long)serial);
        return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no frame %llu: the finished ones are %llu..%llu", (unsigned long long)serial,
                             (unsigned long long)(done >= GFXHOST_STATS_HISTORY ? done - GFXHOST_STATS_HISTORY + 1 : 1),
                             (unsigned long long)done);
    }
    GfxhostFrameRecord r = inst->fr_hist[serial % GFXHOST_STATS_HISTORY];
    pthread_mutex_unlock(&inst->lock);
    uint32_t sz = out->size;   // (§0: a larger struct keeps its tail)
    memcpy(out, &r, sizeof r);
    out->size = sz;
    return gfxhost__ok(GFXHOST_OK);
}
