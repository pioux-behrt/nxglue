// gfx-host: the display clock, run by the VSYNC thread (GFXHOST_ROLE_VSYNC). The thread counts
// display refreshes at the display's period: the swapchain's (VK_GOOGLE_display_timing's refresh duration, where
// the device has it) while one exists, else a nominal 60 Hz (D20). What waits for a refresh waits for its tick: the
// FIXED pacer with display_ticks (frames.c), and the guest's vsync waits when they come (C4: cancel_waits wakes
// them). Without the thread (GFXHOST_TEST_MANUAL_RENDER) nothing ticks and the pacer counts refreshes by time.
// SPDX-License-Identifier: MIT
#include "api.h"

#include <errno.h>
#include <time.h>

#define GFXHOST__REFRESH_MIN_NS 2000000ull     // 500 Hz: a shorter "refresh" is not believed (nominal instead)
#define GFXHOST__REFRESH_MAX_NS 100000000ull   // 10 Hz: nor a longer one

void gfxhost__vsync_init(GfxhostInstance *inst) {
    pthread_mutex_init(&inst->vs_mu, NULL);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&inst->vs_cv, &a);
    pthread_condattr_destroy(&a);
    atomic_store(&inst->refresh_ns, GFXHOST__NOMINAL_REFRESH_NS);
}
void gfxhost__vsync_fini(GfxhostInstance *inst) {
    pthread_cond_destroy(&inst->vs_cv);
    pthread_mutex_destroy(&inst->vs_mu);
}

uint64_t gfxhost__refresh_ns(GfxhostInstance *inst) { return atomic_load(&inst->refresh_ns); }

int gfxhost__refresh_set(GfxhostInstance *inst, uint64_t ns) {
    int ok = ns >= GFXHOST__REFRESH_MIN_NS && ns <= GFXHOST__REFRESH_MAX_NS;
    atomic_store(&inst->refresh_ns, ok ? ns : GFXHOST__NOMINAL_REFRESH_NS);
    return ok;
}

void gfxhost__vsync_run(GfxhostInstance *inst) {
    uint64_t next = gfxhost__now_ns(inst);
    pthread_mutex_lock(&inst->vs_mu);
    inst->vs_running = 1;
    inst->vs_ticks = 1;   // (the clock's start is tick 1: 0 stays "no clock" in fr_last_tick)
    while (!inst->vs_leave) {
        uint64_t p = gfxhost__refresh_ns(inst), now = gfxhost__now_ns(inst);
        next += p;
        if (next + p < now) next = now + p;   // (more than a refresh behind, a stalled thread: resynced, no burst)
        pthread_mutex_unlock(&inst->vs_mu);
        gfxhost__sleep_until(inst, next);
        pthread_mutex_lock(&inst->vs_mu);
        inst->vs_ticks++;
        pthread_cond_broadcast(&inst->vs_cv);
    }
    inst->vs_running = 0;
    pthread_cond_broadcast(&inst->vs_cv);
    pthread_mutex_unlock(&inst->vs_mu);
}

void gfxhost__vsync_leave(GfxhostInstance *inst) {
    pthread_mutex_lock(&inst->vs_mu);
    inst->vs_leave = 1;
    pthread_cond_broadcast(&inst->vs_cv);
    pthread_mutex_unlock(&inst->vs_mu);
}

int gfxhost__vsync_tick(GfxhostInstance *inst, uint64_t *tick) {
    pthread_mutex_lock(&inst->vs_mu);
    int on = inst->vs_running;
    *tick = inst->vs_ticks;
    pthread_mutex_unlock(&inst->vs_mu);
    return on;
}

int gfxhost__vsync_wait(GfxhostInstance *inst, uint64_t tick, uint64_t timeout_ns) {
    struct timespec dl;
    clock_gettime(CLOCK_MONOTONIC, &dl);
    uint64_t ns = (uint64_t)dl.tv_nsec + timeout_ns % 1000000000u;
    dl.tv_sec += (time_t)(timeout_ns / 1000000000u + ns / 1000000000u);
    dl.tv_nsec = (long)(ns % 1000000000u);
    pthread_mutex_lock(&inst->vs_mu);
    int r = 0;
    uint64_t gen = gfxhost__cancel_gen(inst);   // (cancel_waits ends it, C4)
    while (inst->vs_running && !inst->vs_leave && inst->vs_ticks < tick && gfxhost__cancel_gen(inst) == gen)
        if (pthread_cond_timedwait(&inst->vs_cv, &inst->vs_mu, &dl) == ETIMEDOUT) break;
    r = inst->vs_ticks >= tick;
    pthread_mutex_unlock(&inst->vs_mu);
    return r;
}

// The swapchain's present mode (D24) from the GFXHOST_VK_PRESENT knob, among the modes the surface offers: MAILBOX
// by default (the library paces; FIFO made every submission queue behind the one waiting for an image, so a busy
// compositor slowed the game: LAS Recomp's measured default), fifo / immediate on request; FIFO when the mode isn't offered
// (always there). *known 0: the knob's value is not one of the three (the default is used)
uint32_t gfxhost__present_mode_pick(const char *knob, const uint32_t *modes, uint32_t n, int *known) {
    uint32_t want = VK_PRESENT_MODE_MAILBOX_KHR;
    *known = 1;
    if (knob && !strcmp(knob, "fifo")) want = VK_PRESENT_MODE_FIFO_KHR;
    else if (knob && !strcmp(knob, "immediate")) want = VK_PRESENT_MODE_IMMEDIATE_KHR;
    else if (knob && strcmp(knob, "mailbox")) *known = 0;
    for (uint32_t i = 0; i < n; i++)
        if (modes[i] == want) return want;
    return VK_PRESENT_MODE_FIFO_KHR;
}
