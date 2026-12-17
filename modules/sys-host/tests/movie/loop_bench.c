// tests/movie/loop_bench.c: CPU cost of the host-side loop player (syshost_movie_loop.h) as the setup screen uses it:
// open, poll the newest frame at POLL_HZ (the screen's tick) for SECONDS, report the process's CPU % of one core (the
// worker's decode + RGBA conversion; the poll itself is a pointer swap) and the frame / late counts. Not part of
// `make test`; `make loop-bench` (no FFmpeg linked: the dispatcher loads it at run time, as in a port).
//   loop_bench FILE [SECONDS=30] [POLL_HZ=60] [MAX_W=1920] [MAX_H=1080]   (LOOP_BENCH_CPU=n: pin the process, and so the
//   worker it starts, to core n: boards without taskset)
// One line: "loop-bench file=... WxH method=... frames=... loops=... late=... wall_s=... cpu_s=... cpu_pct=...".
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "syshost_movie_loop.h"
#include <stdio.h>
#include <stdlib.h>
#include <sched.h>
#include <sys/resource.h>
#include <time.h>

static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }
static double cpu(void) {
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: loop_bench FILE [SECONDS] [POLL_HZ] [MAX_W] [MAX_H]\n"); return 2; }
    double secs = argc > 2 ? atof(argv[2]) : 30, hz = argc > 3 ? atof(argv[3]) : 60;
    uint32_t mw = argc > 4 ? (uint32_t)atoi(argv[4]) : 1920, mh = argc > 5 ? (uint32_t)atoi(argv[5]) : 1080;
    const char *pin = getenv("LOOP_BENCH_CPU");
    if (pin && *pin) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(atoi(pin), &set);
        if (sched_setaffinity(0, sizeof set, &set)) { perror("loop-bench: sched_setaffinity"); return 1; }
    }
    SyshostMovieLoop *l = NULL;
    double c0 = cpu();
    int rc = syshost_movie_loop_open(argv[1], mw, mh, &l);
    if (rc) { fprintf(stderr, "loop-bench: open failed (%d)\n", rc); return 1; }
    double open_cpu = cpu() - c0, t0 = now();
    c0 = cpu();
    uint64_t fresh = 0;
    while (now() - t0 < secs) {
        const uint8_t *px;
        uint64_t seq;
        if (syshost_movie_loop_frame(l, &px, NULL, NULL, NULL, &seq) == 1) fresh++;
        struct timespec ts = {0, (long)(1e9 / hz)};
        nanosleep(&ts, NULL);
    }
    double wall = now() - t0, c = cpu() - c0;
    SyshostMovieLoopStats s = {.size = sizeof s};
    syshost_movie_loop_stats(l, &s);
    printf("loop-bench cpu=%s file=%s %ux%u method=%s hw=%u frames=%llu seen=%llu loops=%llu late=%llu wall_s=%.2f cpu_s=%.2f cpu_pct=%.1f open_cpu_s=%.2f\n",
           pin && *pin ? pin : "any", argv[1], s.w, s.h, s.method, s.hw, (unsigned long long)s.frames, (unsigned long long)fresh, (unsigned long long)s.loops,
           (unsigned long long)s.late, wall, c, wall > 0 ? 100.0 * c / wall : 0, open_cpu);
    syshost_movie_loop_close(l);
    return 0;
}
