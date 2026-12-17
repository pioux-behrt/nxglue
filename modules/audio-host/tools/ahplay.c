// tools/ahplay.c: the G3 smoke tool. A tone (or silence) through audio-host's library output on the SDL3 back end,
// paced like the renderer (one 240-frame block per 5 ms tick, the queue kept at 2 pacing periods + 1 block), for N
// seconds. Prints the profile, the calibration, the device, and at the end the underruns (queue empty while playing),
// the queue range, the pacing thread's late wake-ups and the frames played. No ears needed: the numbers are the result.
//   ahplay [-s seconds] [-a amplitude 0..1, 0 = silence] [-f hz] [-l] (list devices and exit)
//          [-r] (the pacing thread asks for real time as the producers do: src/front/rt.c) [-L n] (n busy threads at
//          normal priority beside it: the CPU-load stress of the AUDIO_RT A/B) [-P run_us:sleep_us] (the busy threads
//          run and sleep in bursts, as game workers do, instead of spinning)
// Settings as the library reads them (NXGLUE_AUDIO_LATENCY, _API, _CACHE, ...). SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "audiohost_out.h"
#include "audiohost_out_sdl.h"
#include "../src/front/nxglue_debug.h"

int audiohost__thread_rt(uint64_t period_ns, int *err);   // (libaudiohost.a, src/front/rt.c: the producers' request)
static volatile int g_stop;
static long g_run_us, g_sleep_us;   // -P: bursts (0 = spin)
static uint64_t mono(void);
static void *burn(void *arg) {   // a busy thread: floating point work; with -P in bursts of run_us, then sleep_us
    volatile double x = 1.0 + (double)(uintptr_t)arg;
    while (!g_stop) {
        if (!g_run_us) { for (int i = 0; i < 100000; i++) x = x * 1.0000001 + 1e-9; continue; }
        uint64_t end = mono() + (uint64_t)g_run_us * 1000;
        while (mono() < end) for (int i = 0; i < 1000; i++) x = x * 1.0000001 + 1e-9;
        struct timespec ts = {0, g_sleep_us * 1000};
        nanosleep(&ts, NULL);
    }
    return NULL;
}
static void lg(void *ctx, int level, const char *m) { (void)ctx, (void)level; printf("%s\n", m); fflush(stdout); }
static uint64_t mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
int main(int argc, char **argv) {
    double secs = 10, amp = 0.03, hz = 440;
    int list = 0, opt, rt = 0, load = 0;
    while ((opt = getopt(argc, argv, "s:a:f:lrL:P:")) != -1) {
        if (opt == 'r') rt = 1;
        else if (opt == 'P') sscanf(optarg, "%ld:%ld", &g_run_us, &g_sleep_us);
        else if (opt == 'L') load = atoi(optarg);
        else if (opt == 's') secs = atof(optarg);
        else if (opt == 'a') amp = atof(optarg);
        else if (opt == 'f') hz = atof(optarg);
        else if (opt == 'l') list = 1;
    }
    AudiohostOutConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.backend = audiohost_out_backend_sdl(), c.log = lg;
    c.cache_dir = nxglue_getenv("NXGLUE_DEBUG_TEST:ahplay_cache_dir");
    uint64_t t0 = mono();
    AudiohostOutput *o = NULL;
    if (audiohost_out_create(&c, &o) != 0) { printf("ahplay: create failed\n"); return 2; }
    printf("ahplay: create %.0f ms\n", (mono() - t0) / 1e6);
    const char *names[16];
    uint32_t n = audiohost_out_devices(o, names, 16);
    for (uint32_t i = 0; i < n; i++) printf("ahplay: device %u \"%s\"\n", i, names[i]);
    AudiohostOutCurrent cur;
    memset(&cur, 0, sizeof cur), cur.size = sizeof cur;
    audiohost_out_current(o, &cur);
    printf("ahplay: driver \"%s\" device \"%s\" os_default \"%s\" period %u latency %s\n", cur.driver, cur.device,
           cur.os_default, cur.period, cur.latency);
    if (list) { audiohost_out_destroy(o); return 0; }
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "ahplay", 48000, 2);
    if (!s) { printf("ahplay: no stream (silent)\n"); audiohost_out_destroy(o); return 3; }
    pthread_t burners[64];   // (started before the request and with an explicit normal policy: never real time)
    if (load > 64) load = 64;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_OTHER);
    for (int i = 0; i < load; i++) pthread_create(&burners[i], &at, burn, (void *)(uintptr_t)i);
    pthread_attr_destroy(&at);
    if (rt) {
        int err = 0, got = audiohost__thread_rt(5000000, &err);
        printf("ahplay: real time %s (%s)\n", got == 2 ? "on" : got == 1 ? "refused, nice -10" : "refused, normal priority",
               err ? strerror(err) : "-");
    } else {
        printf("ahplay: real time not asked\n");
    }
    printf("ahplay: load %d busy threads (%s %ld us run / %ld us sleep)\n", load, g_run_us ? "bursts" : "spin", g_run_us, g_sleep_us);
    enum { N = 240 };
    float buf[2 * N];
    double ph = 0;
    uint64_t played = 0, start = mono(), tick = start;
    uint32_t qmin = UINT32_MAX, qmax = 0, under = 0, last_q = 0, target = 0;
    int primed = 0;
    uint64_t late_max = 0, late_2 = 0, late_5 = 0, wakes = 0;
    while (mono() - start < (uint64_t)(secs * 1e9)) {
        uint32_t q = k->queued(k->ctx, s), p = k->period(k->ctx, s);
        target = 2 * (p ? p : 1024) + N;
        if (q != AUDIOHOST_OUT_NO_QUEUE) {
            if (primed) {
                if (q < qmin) qmin = q;
                if (q > qmax) qmax = q;
                if (!q && last_q) under++;
            }
            last_q = q;
            for (int b = 0; q < target && b < 4; b++, q += N) {
                for (int i = 0; i < N; i++) {
                    float v = (float)(amp * sin(ph));
                    ph += 2 * M_PI * hz / 48000.0;
                    buf[2 * i] = buf[2 * i + 1] = v;
                }
                k->submit(k->ctx, s, buf, N);
                played += N;
            }
            if (!primed && mono() - start > 1000000000ull) primed = 1;   // (pass = after the first second)
        }
        tick += 5000000ull;
        struct timespec ts = {(time_t)(tick / 1000000000ull), (long)(tick % 1000000000ull)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
        uint64_t now = mono(), late = now > tick ? now - tick : 0;
        if (primed) {
            wakes++;
            if (late > late_max) late_max = late;
            if (late > 2000000) late_2++;
            if (late > 5000000) late_5++;
        }
        if (now > tick + 50000000ull) tick = now;   // (a long stall: no burst of catch-up ticks)
    }
    g_stop = 1;
    for (int i = 0; i < load; i++) pthread_join(burners[i], NULL);
    printf("ahplay: wakes %llu late max %.2f ms, over 2 ms %llu, over 5 ms %llu\n", (unsigned long long)wakes, late_max / 1e6,
           (unsigned long long)late_2, (unsigned long long)late_5);
    audiohost_out_current(o, &cur);
    printf("ahplay: result secs %.1f frames %llu (%.2f s) underruns %u queue min %u max %u target %u period %u device \"%s\"\n",
           secs, (unsigned long long)played, played / 48000.0, under, qmin == UINT32_MAX ? 0 : qmin, qmax, target,
           cur.period, cur.device);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
    return 0;
}
