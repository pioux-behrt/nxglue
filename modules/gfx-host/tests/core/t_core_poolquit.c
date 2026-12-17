// tests/core/t_core_poolquit.c: quitting with builds in flight (src/nvn/vulkan/poolquit.h, as exec.c's worker and
// gfxhost__exec_quit use it): after the quit no queued job starts; every job that was running has ended when the
// wait returns; a job that does not end in time is reported, the wait still returns at the deadline; a worker that
// quits from inside its own job does not wait for itself. Real threads, no GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "vulkan/joblane.h"
#include "vulkan/poolquit.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>

// the pool: exec.c's worker loop, with the same lock order
static JobLanes q;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static PoolQuit pq = PQ_INIT;
static __thread int t_worker;
static _Atomic int started, ended, after_quit;
static _Atomic bool quit_done;
static void *worker(void *a) {
    (void)a;
    t_worker = 1;
    for (bool ran = false;; ran = true) {
        pthread_mutex_lock(&lock);
        if (ran) pq_done(&pq);
        LaneJob *j = NULL;
        while (!pq_stopped(&pq) && !(j = jl_pop(&q, false))) pthread_cond_wait(&cond, &lock);
        if (!j) { pthread_mutex_unlock(&lock); return NULL; }
        pq_take(&pq);
        pthread_mutex_unlock(&lock);
        j->fn(j->arg);
        free(j);
    }
}
static void push(void (*fn)(void *), void *arg) {
    LaneJob *j = malloc(sizeof *j);
    *j = (LaneJob){fn, arg, NULL, NULL};
    pthread_mutex_lock(&lock);
    jl_push(&q, j, LANE_CRIT);
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&lock);
}
static uint32_t quit(uint32_t ms, uint32_t *queued) {
    struct timespec dl = pq_deadline(ms);
    pthread_mutex_lock(&lock);
    if (queued) *queued = q.n[LANE_CRIT];
    pthread_cond_broadcast(&cond);
    uint32_t left = pq_quit_wait(&pq, &lock, t_worker, &dl);
    pthread_mutex_unlock(&lock);
    atomic_store(&quit_done, true);
    return left;
}
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
static pthread_t th[8];
static void start(int n) { for (int i = 0; i < n; i++) CHECK(pthread_create(&th[i], NULL, worker, NULL) == 0); }
static void join(int n) { for (int i = 0; i < n; i++) pthread_join(th[i], NULL); }

static void compile(void *a) {  // (a driver compile: 30 ms)
    (void)a;
    if (atomic_load(&quit_done)) atomic_fetch_add(&after_quit, 1);
    atomic_fetch_add(&started, 1);
    usleep(30000);
    atomic_fetch_add(&ended, 1);
}
static void t_quit_joins_running_drops_queued(void) {
    start(4);
    for (int i = 0; i < 64; i++) push(compile, NULL);
    while (atomic_load(&started) < 4) usleep(1000);  // (builds in flight)
    uint32_t queued = 0;
    uint64_t t0 = now_ms();
    CHECK(quit(2000, &queued) == 0);
    int s = atomic_load(&started), e = atomic_load(&ended);
    CHECK(e == s);                    // (every running build ended before the wait returned)
    CHECK(s < 64 && queued > 0);      // (the rest were dropped)
    CHECK(now_ms() - t0 < 1000);      // (one build's time, not the queue's)
    usleep(100000);
    CHECK(atomic_load(&started) == s && atomic_load(&after_quit) == 0);  // (nothing starts after the quit)
    join(4);                           // (the workers ended: an owned core joins them)
    CHECK(pq.busy == 0);
}

static _Atomic bool release;
static void stuck(void *a) { (void)a; atomic_fetch_add(&started, 1); while (!atomic_load(&release)) usleep(1000); atomic_fetch_add(&ended, 1); }
static void t_quit_deadline(void) {
    start(2);
    push(stuck, NULL);
    push(compile, NULL);
    while (atomic_load(&started) < 2) usleep(1000);
    uint64_t t0 = now_ms();
    CHECK(quit(150, NULL) == 1);       // (the compile ended, the stuck one is reported)
    uint64_t dt = now_ms() - t0;
    CHECK(dt >= 140 && dt < 1000);
    atomic_store(&release, true);
    join(2);
    CHECK(pq.busy == 0 && atomic_load(&ended) == 2);
}

static _Atomic uint32_t self_left = 99;
static void quitter(void *a) { (void)a; atomic_fetch_add(&started, 1); while (atomic_load(&started) < 3) usleep(1000); atomic_store(&self_left, quit(2000, NULL)); }
static void t_quit_from_a_job(void) {
    start(3);
    push(quitter, NULL);
    push(compile, NULL);
    push(compile, NULL);
    uint64_t t0 = now_ms();
    join(3);
    CHECK(atomic_load(&self_left) == 0);  // (waited for the two compiles, not for itself)
    CHECK(now_ms() - t0 < 1500);
    CHECK(atomic_load(&ended) == 2 && pq.busy == 0);
}

static void t_quit_idle_pool(void) {
    start(2);
    usleep(10000);
    uint64_t t0 = now_ms();
    CHECK(quit(2000, NULL) == 0 && now_ms() - t0 < 100);
    join(2);
}

static void t_quit_no_pool(void) { CHECK(quit(2000, NULL) == 0); }  // (NXGLUE_DEBUG_FEATURE=sync_shaders: no workers started)

static const th_case cases[] = {
    TH_CASE(t_quit_joins_running_drops_queued, "poolquit.h"),
    TH_CASE(t_quit_deadline, "poolquit.h"),
    TH_CASE(t_quit_from_a_job, "poolquit.h"),
    TH_CASE(t_quit_idle_pool, "poolquit.h"),
    TH_CASE(t_quit_no_pool, "poolquit.h"),
};
TH_MAIN(cases)
