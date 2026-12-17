// gfx-host: the I/O thread (GFXHOST_ROLE_IO, CONTRACTS §1.8 EV_THREAD). Cache
// work that has no reason to wait for destroy runs on one thread started on demand: the housekeeping scan once a
// run (temp files of ended processes, the size index made true, a prune when over the cap) and the periodic
// pipeline-cache merge-save during a long run. The thread starts when work is queued, is placed like the others
// (its role's GfxhostThreadPlacement), is listed by gfxhost_threads while it runs, and ends after
// GFXHOST__IO_IDLE_MS with nothing to do; both its start and its end send GFXHOST_EV_THREAD (a = its role, b = 1
// started / 0 ended), since both happen after create returned. Under GFXHOST_CFG_SYNC_WORKERS there is no thread:
// the work runs on the thread that queued it (§4: one deterministic sequence). Destroy stops it first (pending
// work dropped: destroy saves itself) and joins it, sending nothing (the queues are closing).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "api.h"

#define GFXHOST__IO_IDLE_MS 500u

static void io_work(GfxhostInstance *inst, uint32_t bits) {
    if (bits & GFXHOST__IO_SEEN) gfxhost__seen_flush(inst, 0);
    if (bits & GFXHOST__IO_PCACHE) gfxhost__pcache_save(inst, 0, "cache (I/O thread)");
    if (bits & GFXHOST__IO_HOUSEKEEP) gfxhost__cache_prune(inst, 0);
    else if (bits & GFXHOST__IO_PCACHE) gfxhost__cache_account(inst, 0);
}

static void *io_main(void *arg) {
    GfxhostInstance *inst = arg;
    GfxhostThr *t = &inst->io_thr;
    uint64_t tid = 0;
    uint32_t placed = gfxhost__thread_place(t, &tid);
    pthread_mutex_lock(&inst->io_mu);
    t->os_tid = tid, t->placement = placed, t->started = 1;
    pthread_mutex_unlock(&inst->io_mu);
    gfxhost__event_post(inst, GFXHOST__EV_THREAD_KIND, GFXHOST_ROLE_IO, 1);
    pthread_mutex_lock(&inst->io_mu);
    for (;;) {
        if (inst->io_stop) break;
        if (inst->io_pending) {
            uint32_t bits = inst->io_pending;
            inst->io_pending = 0;
            pthread_mutex_unlock(&inst->io_mu);
            io_work(inst, bits);
            pthread_mutex_lock(&inst->io_mu);
            continue;
        }
        struct timespec dl;
        clock_gettime(CLOCK_MONOTONIC, &dl);
        dl.tv_nsec += (long)GFXHOST__IO_IDLE_MS * 1000000L;
        dl.tv_sec += dl.tv_nsec / 1000000000L, dl.tv_nsec %= 1000000000L;
        int r = 0;
        while (!inst->io_stop && !inst->io_pending && r != ETIMEDOUT) r = pthread_cond_timedwait(&inst->io_cv, &inst->io_mu, &dl);
        if (r == ETIMEDOUT && !inst->io_pending) break;   // idle: the thread ends
    }
    int stopping = inst->io_stop;
    t->started = 0, inst->io_ended = 1;   // (joined by the next start or by destroy)
    pthread_mutex_unlock(&inst->io_mu);
    if (!stopping) gfxhost__event_post(inst, GFXHOST__EV_THREAD_KIND, GFXHOST_ROLE_IO, 0);
    return NULL;
}

void gfxhost__io_init(GfxhostInstance *inst) {
    pthread_mutex_init(&inst->io_mu, NULL);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&inst->io_cv, &a);
    pthread_condattr_destroy(&a);
}

void gfxhost__io_fini(GfxhostInstance *inst) {
    pthread_cond_destroy(&inst->io_cv);
    pthread_mutex_destroy(&inst->io_mu);
}

// Queues work (GFXHOST__IO_*): to the I/O thread, started if it isn't running; inline without one (SYNC_WORKERS).
// A start that fails runs the work inline too (logged once).
void gfxhost__io_kick(GfxhostInstance *inst, uint32_t bits) {
    if (!inst->io_on) {
        io_work(inst, bits);
        return;
    }
    pthread_mutex_lock(&inst->io_mu);
    if (inst->io_stop) {
        pthread_mutex_unlock(&inst->io_mu);
        return;
    }
    inst->io_pending |= bits;
    if (inst->io_running && !inst->io_ended) {
        pthread_cond_signal(&inst->io_cv);
        pthread_mutex_unlock(&inst->io_mu);
        return;
    }
    if (inst->io_running) {   // ended: join it before a new one (it does nothing after marking itself ended)
        pthread_join(inst->io_thr.th, NULL);
        inst->io_running = 0, inst->io_ended = 0;
    }
    inst->io_thr.inst = inst;
    int err = pthread_create(&inst->io_thr.th, NULL, io_main, inst);
    if (!err) inst->io_running = 1, inst->io_starts++;
    uint32_t left = err ? inst->io_pending : 0;
    if (err) inst->io_pending = 0;
    pthread_mutex_unlock(&inst->io_mu);
    if (err) {
        gfxhost__log(inst, GFXHOST_LOG_WARN, "cache: the I/O thread couldn't start (%s): its work runs here", strerror(err));
        io_work(inst, left);
    }
}

// destroy (threads_join): pending work dropped, the thread joined, no event
void gfxhost__io_stop(GfxhostInstance *inst) {
    if (!inst->io_on) return;
    pthread_mutex_lock(&inst->io_mu);
    inst->io_stop = 1;
    inst->io_pending = 0;
    pthread_cond_broadcast(&inst->io_cv);
    int running = inst->io_running;
    inst->io_running = 0;
    pthread_mutex_unlock(&inst->io_mu);
    if (running) pthread_join(inst->io_thr.th, NULL);
}

void gfxhost__io_housekeep(GfxhostInstance *inst) {
    if (!atomic_exchange(&inst->io_housekept, 1)) gfxhost__io_kick(inst, GFXHOST__IO_HOUSEKEEP);
}

// the pipeline cache is merge-saved every GFXHOST__IO_PC_EVERY_S during a run, so a crash keeps most of it (the
// stage-A core's saver did the same every 3 minutes); a save with nothing new writes nothing
#define GFXHOST__IO_PC_EVERY_S 180u
void gfxhost__io_frame(GfxhostInstance *inst) {
    gfxhost__io_housekeep(inst);
    if (atomic_exchange(&inst->seen_dirty, 0)) gfxhost__io_kick(inst, GFXHOST__IO_SEEN);   // (D37) new seen records
    uint64_t now = gfxhost__now_ns(NULL), last = atomic_load(&inst->io_last_pc_ns);
    if (now - last < (uint64_t)GFXHOST__IO_PC_EVERY_S * 1000000000u) return;
    if (atomic_compare_exchange_strong(&inst->io_last_pc_ns, &last, now)) gfxhost__io_kick(inst, GFXHOST__IO_PCACHE);
}

int gfxhost__io_info(GfxhostInstance *inst, GfxhostThreadInfo *out) {
    if (!inst->io_on) return 0;
    pthread_mutex_lock(&inst->io_mu);
    const GfxhostThr *t = &inst->io_thr;
    int live = inst->io_running && !inst->io_ended && t->started;
    if (live) {
        memset(out, 0, sizeof *out);
        out->size = (uint32_t)sizeof *out;
        out->role = t->role, out->os_tid = t->os_tid, out->index = 0, out->placement = t->placement;
        snprintf(out->name, sizeof out->name, "%s", t->name);
    }
    pthread_mutex_unlock(&inst->io_mu);
    return live;
}
