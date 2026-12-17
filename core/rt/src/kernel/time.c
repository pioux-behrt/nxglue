// Ticks, deadlines, the kernel wait. SPDX-License-Identifier: MIT
#include "internal.h"

__thread uint64_t nxrt_blocked;
pthread_cond_t nxrt_nothread_cond;
static bool nothread_ready;

uint64_t nxrt_blocked_ns(void) { return nxrt_blocked; }
void nxrt_blocked_add(uint64_t ns) { nxrt_blocked += ns; }

// Wait deadlines are on the monotonic clock: a wall-clock step (NTP at board boot, no RTC) must not fire a timed
// wait early or stretch it. (macOS has no condattr clock, and Windows' winpthreads takes every deadline on the wall
// clock whatever the attribute says (a monotonic deadline is long past there: G0 wine-unit, W3): their timed waits
// stay on the wall clock.)
#if defined(__APPLE__) || defined(_WIN32)
#define WAIT_WALL 1
#else
#define WAIT_WALL 0
#endif
void nxrt_cond_init(pthread_cond_t *cv) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
#if !WAIT_WALL
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(cv, &a);
    pthread_condattr_destroy(&a);
}

void nxrt_time_init(void) {
    if (!nothread_ready) { nothread_ready = true; nxrt_cond_init(&nxrt_nothread_cond); }
}

void nxrt_deadline(struct timespec *ts, int64_t timeout_ns) {
    // (the clock the condition variables wait on: monotonic; the wall clock where WAIT_WALL says so)
    uint64_t now = WAIT_WALL ? nxplat_wall_ns() : nxplat_now_ns();
    ts->tv_sec = (time_t)(now / 1000000000ull), ts->tv_nsec = (long)(now % 1000000000ull);
    int64_t sec = timeout_ns / 1000000000;
    if (sec > 1000000000) sec = 1000000000;   // (decades: keeps time_t arithmetic in range)
    ts->tv_sec += (time_t)sec;
    ts->tv_nsec += (long)(timeout_ns % 1000000000);
    if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
}

uint64_t nxrt_ticks(void) {
    uint64_t ns = nxrt_now();
    double scale = nxrt_k.knob.tick_scale;
    if (scale != 1.0 && scale > 0) ns = (uint64_t)((double)ns * scale);
    return (uint64_t)((__uint128_t)ns * 192 / 10000);   // 19.2 MHz
}

// Sleep on the current thread's condition. The time counts as blocked (idle, not work): frame pacing takes the
// presenting thread's. The core's other threads run meanwhile; the gate is taken back on the way to guest code.
bool nxrt_kwait(int64_t timeout_ns, const struct timespec *ts) {
    KThread *t = nxrt_cur;
    pthread_cond_t *cv = t ? &t->cond : &nxrt_nothread_cond;
    nxrt_gate_leave(t);
    uint64_t t0 = nxrt_now();
    bool r = true;
    nxrt_safe_enter(t);   // (a paused thread blocked here is stopped already: suspend.c)
    nxrt_klock_depth--;
    if (timeout_ns < 0) pthread_cond_wait(cv, &nxrt_klock);
    else r = pthread_cond_timedwait(cv, &nxrt_klock, ts) == 0;
    nxrt_klock_depth++;
    nxrt_safe_leave_locked(t);
    nxrt_blocked += nxrt_now() - t0;
    return r;
}
