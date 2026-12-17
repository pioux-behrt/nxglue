// SPDX-License-Identifier: MIT
// poolquit.h: quitting with shader builds in flight (exec.c: the build workers and the translator; device.c
// backend_quit). backend_quit runs before exit(), and exit() runs the driver's own exit handlers and destructors
// (libmali's, registered when the instance loaded it, run before ours): a worker still inside a pipeline compile
// then crashed in the driver (Mali libmali: SIGSEGV in cmpbe_v2_compile_multiple_shaders after
// "quit (signal 2)", 3 of 3 runs). So at quit: no queued job is taken any more (they
// are dropped: the process ends), and the jobs that run are waited for, up to a deadline, before the GPU idle wait.
// Each queue keeps one PoolQuit under its own lock: the worker counts the job it took and the one it finished in the
// lock it holds anyway, so a build costs nothing more. Header-only, so tests/core/t_core_poolquit.c builds it alone.
#pragma once
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    uint32_t busy;        // jobs running now (under the queue's lock)
    bool quit;            // set once (pq_quit_wait): no job is taken any more; also read without the lock (pq_quitting)
    pthread_cond_t idle;  // a job ended after the quit
} PoolQuit;
#define PQ_INIT {0, false, PTHREAD_COND_INITIALIZER}

// (a worker, the queue's lock held) true: take no job, end
static inline bool pq_stopped(const PoolQuit *p) { return p->quit; }
// (a worker, the queue's lock held) it took a job / the job it took ended
static inline void pq_take(PoolQuit *p) { p->busy++; }
static inline void pq_done(PoolQuit *p) {
    p->busy--;
    if (p->quit) pthread_cond_broadcast(&p->idle);  // (only once quitting)
}
// (any thread, no lock) quitting: a job that waits for another job (queued, so never run now) gives up
static inline bool pq_quitting(const PoolQuit *p) { return __atomic_load_n(&p->quit, __ATOMIC_RELAXED); }

// the CLOCK_REALTIME time ms from now (pthread_cond_timedwait's clock)
static inline struct timespec pq_deadline(uint32_t ms) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) t.tv_sec++, t.tv_nsec -= 1000000000L;
    return t;
}
// (quitting, the queue's lock held) no job is taken from now on; waits while more than self jobs run (self: 1 when
// the caller is itself one of the queue's workers, in a job) or until the deadline. Returns the jobs still running
// (not counting the caller's own): 0 = all joined.
static inline uint32_t pq_quit_wait(PoolQuit *p, pthread_mutex_t *lock, uint32_t self, const struct timespec *deadline) {
    __atomic_store_n(&p->quit, true, __ATOMIC_RELAXED);
    while (p->busy > self)
        if (pthread_cond_timedwait(&p->idle, lock, deadline) == ETIMEDOUT) break;
    return p->busy > self ? p->busy - self : 0;
}
