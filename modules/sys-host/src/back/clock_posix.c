// src/back/clock_posix.c: the real clock (CLOCK_MONOTONIC, CLOCK_REALTIME) and timers (one thread each).
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE 1
#include "nxplat_thread.h"   // (shared/plat)
#include "nxplat_time.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "syshost_back.h"

static const SyshostBackRealtimeHooks *g_rt;
void syshost__back_set_realtime_hooks(const SyshostBackRealtimeHooks *h) { g_rt = h; }

static uint64_t mono_ns(void *ctx) {
    (void)ctx;
    return nxplat_now_ns();
}
static int64_t wall_s(void *ctx) {
    (void)ctx;
    return (int64_t)(nxplat_wall_ns() / 1000000000ull);
}
static void sleep_until(void *ctx, uint64_t deadline) {
    (void)ctx;
    nxplat_sleep_until_ns(deadline);
}

#define MAX_TIMERS 16
typedef struct Timer {
    pthread_t th;
    int used;
    volatile int quit;
    uint64_t period;
    void (*fn)(void *);
    void *user;
    char name[16];
} Timer;
static Timer timers[MAX_TIMERS];
static pthread_mutex_t timers_lock = PTHREAD_MUTEX_INITIALIZER;

static void *timer_main(void *arg) {
    Timer *t = (Timer *)arg;
    nxplat_thread_name(t->name);
    // The display's vsync timer (HH_VSYNC_TIMER_NAME, front/svc_core.c) is the library's vsync thread: marked like a
    // port's runtime/hle/vi.c timer (syshost_plat_thread_realtime) and waiting on the platform clock, so the bench uncap
    // (NXGLUE_BENCH=uncap: fixed tick + its "[bench] uncap vsync-event:" proof line) covers ports on the library's nn::vi
    // too. Off: the same 60 Hz waits as before (syshost_plat_sleep_until_ns = clock_nanosleep on Linux).
    const SyshostBackRealtimeHooks *rt = strcmp(t->name, HH_VSYNC_TIMER_NAME) == 0 ? g_rt : NULL;
    const int vsync = rt != NULL;
    if (vsync) rt->mark();
    uint64_t next = (vsync ? rt->now_ns() : mono_ns(NULL)) + t->period;
    while (!__atomic_load_n(&t->quit, __ATOMIC_ACQUIRE)) {
        if (vsync) rt->sleep_until_ns(next);
        else sleep_until(NULL, next);
        if (__atomic_load_n(&t->quit, __ATOMIC_ACQUIRE)) break;
        t->fn(t->user);
        next += t->period;
        uint64_t now = vsync ? rt->now_ns() : mono_ns(NULL);
        if (next + t->period * 8 < now) next = now;   // (a long stall: no burst of catch-up ticks)
    }
    return NULL;
}
static uint32_t timer_start(void *ctx, const char *name, uint64_t period, void (*fn)(void *), void *user) {
    (void)ctx;
    if (!period || !fn) return 0;
    pthread_mutex_lock(&timers_lock);
    uint32_t id = 0;
    for (uint32_t i = 0; i < MAX_TIMERS; i++)
        if (!timers[i].used) { id = i + 1; break; }
    if (id) {
        Timer *t = &timers[id - 1];
        memset(t, 0, sizeof *t);
        t->used = 1, t->period = period, t->fn = fn, t->user = user;
        snprintf(t->name, sizeof t->name, "%s", name ? name : "syshost");
        if (pthread_create(&t->th, NULL, timer_main, t) != 0) t->used = 0, id = 0;
    }
    pthread_mutex_unlock(&timers_lock);
    return id;
}
static void timer_stop(void *ctx, uint32_t id) {
    (void)ctx;
    if (!id || id > MAX_TIMERS || !timers[id - 1].used) return;
    Timer *t = &timers[id - 1];
    __atomic_store_n(&t->quit, 1, __ATOMIC_RELEASE);
    pthread_join(t->th, NULL);
    pthread_mutex_lock(&timers_lock);
    t->used = 0;
    pthread_mutex_unlock(&timers_lock);
}

static const SyshostBackClock posix_clock = { NULL, mono_ns, wall_s, sleep_until, timer_start, timer_stop };
const SyshostBackClock *syshost__back_clock_posix(void) { return &posix_clock; }
