// src/front/session.c: the renderer session: its frames (rendered when started, silence when stopped), the output
// stream, the audren timer and its pacing rule, the hash log (moved, AH2). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include "front_internal.h"

static void *g_resolve(void *user, uint64_t addr, uint64_t size, int write) {
    AudiohostInstance *inst = ((Renderer *)user)->inst;
    return inst->host.g2h(inst->host.ctx, addr, size, write);
}
static void g_log(void *user, const char *msg) { audiohost__log(((Renderer *)user)->inst, AUDIOHOST_LOG_INFO, "%s", msg); }
void audiohost__renderer_bind(Renderer *r) {
    r->g.resolve = g_resolve, r->g.user = r, r->g.aux = audiohost__aux_process, r->g.logf = g_log;
}

// ------------------------------------------------------------------ the renderer's frames
static void sink_put(Renderer *r, const float *f, uint32_t n) {
    AudiohostOut *k = r->inst->sink;
    if (r->stream) k->submit(k->ctx, r->stream, f, n);
    if (r->hash_log) {   // (the same line as the ports' older renderers logged: runs compare by grep)
        r->hash = audiohost_out_fnv1a64(r->hash, f, (size_t)n * (r->out_ch ? r->out_ch : 2) * sizeof(float));
        if (++r->hashed_frames % 256 == 0)
            LOGI(r, "[audren] hash f%llu %016llx", (unsigned long long)r->hashed_frames, (unsigned long long)r->hash);
    }
}
// one frame: rendered when started, silence when stopped (both go out)
void audiohost__renderer_frame(Renderer *r) {
    uint32_t N = r->g.sample_count > 4096 ? 4096 : r->g.sample_count;
    pthread_mutex_lock(&r->lock);
    if (r->state == 0) {
        r->g.reverb_on = atomic_load(&r->inst->reverb);
        render_frame(&r->g, r->out);
        r->g.elapsed_frames++;
    } else {
        memset(r->out, 0, N * (r->out_ch ? r->out_ch : 2) * sizeof(float));
    }
    pthread_mutex_unlock(&r->lock);
    sink_put(r, r->out, N);
}
// NXGLUE_DEBUG_TEST=audio_lockstep (svc/audren.c renders one frame right after each RequestUpdate; the timer only signals the
// event), so the frames depend on the guest's update sequence alone, not on thread timing: two builds compare by hash.
// queued audio to keep ahead of the device: >= 2 device periods (as the legacy target: 4 frames at least)
static uint32_t renderer_target(Renderer *r, uint32_t N) {
    AudiohostOut *k = r->inst->sink;
    uint32_t t = 4 * N, p = r->stream ? k->period(k->ctx, r->stream) : 0;
    if (p && 2 * p + N > t) t = 2 * p + N;
    if (t != r->target) {
        r->target = t;
        if (p) LOGI(r, "[audren] device period %u frames; queue target %u samples", p, t);
    }
    return t;
}
static uint64_t renderer_period(const Renderer *r) { return (uint64_t)r->g.sample_count * 1000000000ull / r->g.sample_rate; }
// The audren timer, every frame period (sample_count / sample_rate): with a device queue, render while the queue is
// below its target (at most 4 frames a tick: a device change refills quickly, a stall does not burst); without one,
// one frame a tick (real time). The event is signalled once per frame.
void audiohost__renderer_tick(void *user) {
    Renderer *r = (Renderer *)user;
    AudiohostInstance *inst = r->inst;
    if (!r->named) {
        r->named = 1;
        if (inst->host.thread_name) inst->host.thread_name(inst->host.ctx, "audren");
        if (r->rt) audiohost__producer_rt(inst, &r->prt, "audren", renderer_period(r));
    }
    uint64_t t0 = r->prt.on ? inst->clock->monotonic_ns(inst->clock->ctx) : 0;
    if (r->lockstep) { event_signal(inst, r->event_id); return; }
    uint32_t N = r->g.sample_count > 4096 ? 4096 : r->g.sample_count;
    AudiohostOut *k = inst->sink;
    uint32_t q = r->stream ? k->queued(k->ctx, r->stream) : AUDIOHOST_OUT_NO_QUEUE;
    int n = 1;
    if (q != AUDIOHOST_OUT_NO_QUEUE) {
        uint32_t target = renderer_target(r, N);
        if (q == 0 && r->submitted) r->underruns++, r->underruns_total++;   // (the device ran dry: a gap was heard)
        for (n = 0; q < target && n < 4; n++) q += N;
    }
    uint64_t window = (uint64_t)r->g.sample_rate * 10 / N;   // ticks in 10 s
    if (++r->ticks >= window) {
        if (r->underruns) LOGI(r, "[audren] underruns: %u in the last 10 s (%llu in all)", r->underruns, (unsigned long long)r->underruns_total);
        r->ticks = 0, r->underruns = 0;
    }
    for (int i = 0; i < n; i++) {
        audiohost__renderer_frame(r);
        event_signal(inst, r->event_id);
    }
    r->submitted += (uint64_t)n;
    if (r->prt.on) audiohost__producer_rt_tick(inst, &r->prt, "audren", inst->clock->monotonic_ns(inst->clock->ctx) - t0, renderer_period(r));
}

void audiohost__renderer_free(Renderer *r) {
    AudiohostInstance *inst = r->inst;
    if (r->timer) inst->clock->timer_stop(inst->clock->ctx, r->timer);
    if (r->stream) inst->sink->close(inst->sink->ctx, r->stream);
    graph_free(&r->g);
    pthread_mutex_destroy(&r->lock);
    free(r);
}
