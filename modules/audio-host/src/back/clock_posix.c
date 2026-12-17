// src/back/clock_posix.c: the default clock: CLOCK_MONOTONIC, one thread per timer with absolute deadlines (no drift).
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE 1
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "audiohost_out.h"


static uint64_t mono_ns(void *ctx) {
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static int64_t wall_s(void *ctx) {
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec;
}
static void sleep_until(void *ctx, uint64_t deadline) {
    (void)ctx;
    struct timespec ts = { (time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull) };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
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
#if defined(__linux__)
    pthread_setname_np(pthread_self(), t->name);
#endif
    uint64_t next = mono_ns(NULL) + t->period;
    while (!__atomic_load_n(&t->quit, __ATOMIC_ACQUIRE)) {
        sleep_until(NULL, next);
        if (__atomic_load_n(&t->quit, __ATOMIC_ACQUIRE)) break;
        t->fn(t->user);
        next += t->period;
        uint64_t now = mono_ns(NULL);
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
        snprintf(t->name, sizeof t->name, "%s", name ? name : "audiohost");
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

static const AudiohostClock posix_clock = { NULL, mono_ns, wall_s, sleep_until, timer_start, timer_stop };
const AudiohostClock *audiohost_out_clock_posix(void) { return &posix_clock; }
