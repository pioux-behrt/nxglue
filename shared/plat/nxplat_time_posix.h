// shared/plat/nxplat_time_posix.h: nxplat_time.h on Linux, Android, macOS. SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <sched.h>
#include <time.h>
NXPLAT_FN uint64_t nxplat__ts_ns(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
NXPLAT_FN uint64_t nxplat_now_ns(void) { return nxplat__ts_ns(CLOCK_MONOTONIC); }
NXPLAT_FN uint64_t nxplat_wall_ns(void) { return nxplat__ts_ns(CLOCK_REALTIME); }
NXPLAT_FN uint64_t nxplat_thread_cpu_ns(void) { return nxplat__ts_ns(CLOCK_THREAD_CPUTIME_ID); }
NXPLAT_FN void nxplat_sleep_ns(uint64_t ns) {
    struct timespec ts = {.tv_sec = (time_t)(ns / 1000000000ull), .tv_nsec = (long)(ns % 1000000000ull)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}
NXPLAT_FN void nxplat_sleep_until_ns(uint64_t t) {
    struct timespec ts = {.tv_sec = (time_t)(t / 1000000000ull), .tv_nsec = (long)(t % 1000000000ull)};
#if NXPLAT_MACOS
    uint64_t now = nxplat_now_ns();
    if (t > now) nxplat_sleep_ns(t - now);
    (void)ts;
#else
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
#endif
}
NXPLAT_FN void nxplat_yield(void) { sched_yield(); }
