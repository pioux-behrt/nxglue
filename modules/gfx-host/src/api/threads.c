// gfx-host: the library's worker threads (CONTRACTS §1.4 gfxhost_threads). Two
// pools, GFXHOST_ROLE_SHADER_WORKER and GFXHOST_ROLE_PIPELINE_WORKER, start at the end of create unless
// GFXHOST_CFG_SYNC_WORKERS; every worker draws from the one scheduler (the roles are pools, not queues), so
// the role decides placement and count only. Scheduler worker 0 is the first shader worker: with two or more
// workers it is the one reserved for CRITICAL jobs. Each thread applies its placement itself at start (the only way
// that works on every OS) and reports what didn't take effect before create returns. The RENDER thread (C2b,
// D19) starts with them unless GFXHOST_TEST_MANUAL_RENDER: placed the same way, it waits for the frame loop the core
// hands it (the C0 bridge until M1b) and runs it until destroy. The VSYNC thread (D24) starts with it and runs the
// display clock (vsync.c). The I/O thread comes with the cache store (H7).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <sys/resource.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

#include "api.h"

#define CALL "gfxhost_create"

static uint64_t os_tid(void) {
#ifdef __linux__
    return (uint64_t)syscall(SYS_gettid);
#elif defined(__APPLE__)
    uint64_t t = 0;
    pthread_threadid_np(NULL, &t);
    return t;
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}

// ---- the plan, made on the creating thread (its affinity is GFXHOST_CPU_ANY's set)
static const GfxhostThreadPlacement *placement_of(const GfxhostInstance *inst, uint32_t role) {
    for (uint32_t i = 0; i < inst->placement_count; i++)
        if (inst->placements[i].role == role) return &inst->placements[i];
    return NULL;
}

static uint32_t count_bits(const uint64_t *m, uint32_t words) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < words; i++) n += (uint32_t)__builtin_popcountll(m[i]);
    return n;
}

#ifdef __linux__
// GFXHOST_CPU_PERF / _EFFICIENT: the CPUs of the creator's set with the highest / lowest cpu_capacity; the whole set
// when the capacities are alike or unreadable (Linux row)
static void kind_set(uint32_t kind, const uint64_t *creator, uint64_t *out) {
    long cap[GFXHOST__MAX_CPUS];
    long best = -1;
    int alike = 1, any = 0;
    for (uint32_t c = 0; c < GFXHOST__MAX_CPUS; c++) {
        cap[c] = -1;
        if (!(creator[c / 64] >> (c % 64) & 1)) continue;
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%u/cpu_capacity", c);
        FILE *f = fopen(path, "r");
        if (!f || fscanf(f, "%ld", &cap[c]) != 1) cap[c] = -1;
        if (f) fclose(f);
        if (cap[c] < 0) { alike = 1, any = 0; break; }   // one unreadable: treat them as alike
        if (any && cap[c] != best) alike = 0;
        if (!any || (kind == GFXHOST_CPU_PERF ? cap[c] > best : cap[c] < best)) best = cap[c];
        any = 1;
    }
    memcpy(out, creator, GFXHOST__MAX_CPUS / 8);
    if (alike || !any) return;
    memset(out, 0, GFXHOST__MAX_CPUS / 8);
    for (uint32_t c = 0; c < GFXHOST__MAX_CPUS; c++)
        if (cap[c] == best) out[c / 64] |= 1ull << (c % 64);
}
#endif

// The provisional device policy for a pool's size when max_threads is 0 (CONTRACTS §1.4: 1 .. one per CPU of the
// role's set): shader workers leave a CPU for the render thread and stop at 4; pipeline workers take a quarter of
// the set, 1 or 2. max_threads caps it.
static uint32_t pool_size(uint32_t role, uint32_t cpus, uint32_t cap) {
    if (!cpus) cpus = 1;
    uint32_t n = role == GFXHOST_ROLE_SHADER_WORKER ? (cpus > 1 ? cpus - 1 : 1) : cpus / 4;
    uint32_t hi = role == GFXHOST_ROLE_SHADER_WORKER ? 4 : 2;
    if (n < 1) n = 1;
    if (n > hi) n = hi;
    if (n > cpus) n = cpus;
    if (cap && n > cap) n = cap;
    return n;
}

static const char *role_tag(uint32_t role) {
    return role == GFXHOST_ROLE_SHADER_WORKER ? "shader" : role == GFXHOST_ROLE_RENDER ? "render" : "pipe";
}

// Plans the pools into inst->thr (counted by the fault seam: create's last allocations before the threads start).
// a role's thread before its index: placement from the config (the CPUs it may use: the return)
static uint32_t role_template(GfxhostInstance *inst, uint32_t role, const uint64_t *creator, uint32_t ncreator,
                              GfxhostThr *out) {
    const GfxhostThreadPlacement *p = placement_of(inst, role);
    GfxhostThr t;
    memset(&t, 0, sizeof t);
    t.role = role;
    uint32_t cpus = ncreator;
    if (p && count_bits(p->cpu_mask, 4)) {   // exact: the OS's CPU numbers
        t.set_cpu = 1;
        memcpy(t.cpus, p->cpu_mask, sizeof p->cpu_mask);
        uint64_t both[4];
        for (int w = 0; w < 4; w++) both[w] = p->cpu_mask[w] & creator[w];
        cpus = count_bits(both, 4);
        if (!cpus) cpus = count_bits(p->cpu_mask, 4);
    } else if (p && p->cpu_kind != GFXHOST_CPU_ANY) {
        t.set_cpu = 1;
#ifdef __linux__
        kind_set(p->cpu_kind, creator, t.cpus);
        cpus = count_bits(t.cpus, GFXHOST__MAX_CPUS / 64);
#else
        (void)creator;
#endif
    }
    if (p && p->priority != GFXHOST_PRIO_INHERIT) t.set_nice = 1, t.nice = p->priority;
    else if (p && p->prio_class != GFXHOST_PRIO_CLASS_INHERIT) {   //  Linux row
        static const int nice[5] = { 0, 10, 0, -5, -10 };
        t.set_nice = 1, t.nice = nice[p->prio_class];
    }
    *out = t;
    return cpus;
}

GfxhostResult gfxhost__threads_plan(GfxhostInstance *inst) {
    int workers = !(inst->flags & GFXHOST_CFG_SYNC_WORKERS);              // §4: no worker thread
    int render = !(inst->test_flags & GFXHOST__TEST_MANUAL_RENDER);       // §4: frames run by the test
    if (!workers && !render) return GFXHOST_OK;
    uint64_t creator[GFXHOST__MAX_CPUS / 64] = {0};
    uint32_t ncreator = 0;
#ifdef __linux__
    cpu_set_t cs;
    CPU_ZERO(&cs);
    if (sched_getaffinity(0, sizeof cs, &cs) == 0)
        for (uint32_t c = 0; c < GFXHOST__MAX_CPUS && c < CPU_SETSIZE; c++)
            if (CPU_ISSET(c, &cs)) creator[c / 64] |= 1ull << (c % 64);
    ncreator = count_bits(creator, GFXHOST__MAX_CPUS / 64);
#endif
    if (!ncreator) {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        ncreator = n > 0 ? (uint32_t)n : 1;
    }
    static const uint32_t roles[4] = { GFXHOST_ROLE_SHADER_WORKER, GFXHOST_ROLE_PIPELINE_WORKER, GFXHOST_ROLE_RENDER,
                                       GFXHOST_ROLE_VSYNC };
    GfxhostThr plan[2 * 4 + 2];
    uint32_t n = 0;
    if (workers) {   // (D34) the I/O thread's placement, for the thread started on demand (io.c)
        role_template(inst, GFXHOST_ROLE_IO, creator, ncreator, &inst->io_thr);
        snprintf(inst->io_thr.name, sizeof inst->io_thr.name, "nvnh-io");
        inst->io_on = 1;
    }
    for (uint32_t r = workers ? 0 : 2; r < (render ? 4u : 2u); r++) {   // (the workers first: index = worker)
        const GfxhostThreadPlacement *p = placement_of(inst, roles[r]);
        GfxhostThr t;
        uint32_t cpus = role_template(inst, roles[r], creator, ncreator, &t);
        if (r == 2) inst->thr_workers = n;
        uint32_t k = r >= 2 ? 1 : pool_size(t.role, cpus, p ? p->max_threads : 0);   // (one RENDER, one VSYNC thread)
        for (uint32_t i = 0; i < k; i++) {
            plan[n] = t;
            plan[n].index = i;
            plan[n].worker = n;
            if (r == 2) snprintf(plan[n].name, sizeof plan[n].name, "nvnh-translate");
            else if (r == 3) snprintf(plan[n].name, sizeof plan[n].name, "nvnh-vsync");
            else snprintf(plan[n].name, sizeof plan[n].name, "nvnh-%s-%u", role_tag(t.role), i);
            n++;
        }
    }
    pthread_mutex_lock(&inst->lock);
    inst->thr = gfxhost__calloc(&inst->fs, n, sizeof *inst->thr);
    pthread_mutex_unlock(&inst->lock);
    if (!inst->thr) return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "the thread table (threads)");
    memcpy(inst->thr, plan, n * sizeof *plan);
    inst->thr_count = n;
    if (!render) inst->thr_workers = n;
    return GFXHOST_OK;
}

// logged once per (role, part) per instance (§1.4 r10)
static void warn_once(GfxhostInstance *inst, const GfxhostThr *t, uint32_t part, const char *what, int err) {
    uint32_t bit = 1u << (t->role * 2 + (part == GFXHOST_PLACED_PRIO_FAILED));
    if (atomic_fetch_or(&inst->thr_warned, bit) & bit) return;
    gfxhost__log(inst, GFXHOST_LOG_WARN, "thread %s: %s not applied (%s): it runs without it", t->name, what,
               err ? strerror(err) : "not available on this OS");
}

// in the new thread: its name and placement; the os tid and what didn't take effect
uint32_t gfxhost__thread_place(GfxhostThr *t, uint64_t *tid_out) {
    GfxhostInstance *inst = t->inst;
#ifdef __linux__
    pthread_setname_np(pthread_self(), t->name);
#elif defined(__APPLE__)
    pthread_setname_np(t->name);
#endif
    uint32_t placed = 0;
    if (t->set_cpu) {
#ifdef __linux__
        cpu_set_t cs;
        CPU_ZERO(&cs);
        for (uint32_t c = 0; c < GFXHOST__MAX_CPUS && c < CPU_SETSIZE; c++)
            if (t->cpus[c / 64] >> (c % 64) & 1) CPU_SET(c, &cs);
        if (sched_setaffinity(0, sizeof cs, &cs) != 0) placed |= GFXHOST_PLACED_CPU_FAILED, warn_once(inst, t, GFXHOST_PLACED_CPU_FAILED, "CPU placement", errno);
#else
        placed |= GFXHOST_PLACED_CPU_FAILED;
        warn_once(inst, t, GFXHOST_PLACED_CPU_FAILED, "CPU placement", 0);
#endif
    }
    uint64_t tid = os_tid();
    if (t->set_nice) {
#ifdef __linux__
        if (setpriority(PRIO_PROCESS, (id_t)tid, t->nice) != 0)   // per-thread nice on Linux / Android
            placed |= GFXHOST_PLACED_PRIO_FAILED, warn_once(inst, t, GFXHOST_PLACED_PRIO_FAILED, "priority", errno);
#else
        placed |= GFXHOST_PLACED_PRIO_FAILED;
        warn_once(inst, t, GFXHOST_PLACED_PRIO_FAILED, "priority", 0);
#endif
    }
    *tid_out = tid;
    return placed;
}

static void *worker_main(void *arg) {
    GfxhostThr *t = arg;
    GfxhostInstance *inst = t->inst;
    uint64_t tid = 0;
    uint32_t placed = gfxhost__thread_place(t, &tid);
    pthread_mutex_lock(&inst->lock);
    t->os_tid = tid;
    t->placement = placed;
    t->started = 1;
    inst->thr_ready++;
    pthread_cond_broadcast(&inst->thr_cv);
    if (t->role == GFXHOST_ROLE_RENDER) {   // (D19) the frame loop it is handed, until destroy
        for (;;) {
            while (!inst->rt_leave && !inst->rt_fn) pthread_cond_wait(&inst->thr_cv, &inst->lock);
            if (!inst->rt_fn) break;   // leaving, with no loop to run
            void *(*fn)(void *) = inst->rt_fn;
            inst->rt_fn = NULL;
            pthread_mutex_unlock(&inst->lock);
            fn(NULL);   // (returns once the core's gfxhost__rq_join asks it to: destroy's bridge stop)
            pthread_mutex_lock(&inst->lock);
        }
        pthread_mutex_unlock(&inst->lock);
        return NULL;
    }
    pthread_mutex_unlock(&inst->lock);
    if (t->role == GFXHOST_ROLE_VSYNC) {   // (D24) the display clock, until destroy
        gfxhost__vsync_run(inst);
        return NULL;
    }
    for (;;) {
        GfxhostJob *j = gfxhost__sched_take(inst, &inst->sched, t->worker, inst->thr_workers, 1);
        if (!j) break;   // stopping
        gfxhost__sched_exec(inst, &inst->sched, j, t->worker);
    }
    return NULL;
}

// Starts the planned threads and waits until each has applied its placement. On failure the started ones are
// stopped and joined (the scheduler is stopped: queued jobs dropped), and the result is E_NO_MEMORY.
GfxhostResult gfxhost__threads_start(GfxhostInstance *inst) {
    uint32_t started = 0;
    int err = 0;
    for (; started < inst->thr_count; started++) {
        GfxhostThr *t = &inst->thr[started];
        t->inst = inst;
        if ((err = pthread_create(&t->th, NULL, worker_main, t)) != 0) break;
        t->joinable = 1;
    }
    pthread_mutex_lock(&inst->lock);
    while (inst->thr_ready < started) pthread_cond_wait(&inst->thr_cv, &inst->lock);
    pthread_mutex_unlock(&inst->lock);
    if (started == inst->thr_count) return GFXHOST_OK;
    gfxhost__threads_join(inst);
    return gfxhost__fail(GFXHOST_E_NO_MEMORY, CALL, "starting thread %s: %s (threads)", inst->thr[started].name,
                       strerror(err));
}

// Stops the scheduler (queued jobs dropped, waiting workers woken) and joins every worker; a job running now ends
// first. After it no worker-lane callback runs (§1.2 destroy Post).
void gfxhost__threads_join(GfxhostInstance *inst) {
    gfxhost__io_stop(inst);   // (D34: its pending work dropped; destroy saves itself)
    gfxhost__sched_stop(inst, &inst->sched);
    pthread_mutex_lock(&inst->lock);   // (the RENDER thread: a loop it runs has returned by now, D19)
    inst->rt_leave = 1;
    pthread_cond_broadcast(&inst->thr_cv);
    pthread_mutex_unlock(&inst->lock);
    gfxhost__vsync_leave(inst);   // (the VSYNC thread: within one refresh)
    for (uint32_t i = 0; i < inst->thr_count; i++)
        if (inst->thr[i].joinable) {
            pthread_join(inst->thr[i].th, NULL);
            inst->thr[i].joinable = 0;
        }
}

int gfxhost__render_host(GfxhostInstance *inst, void *(*fn)(void *), pthread_t *th) {
    int r = -1;
    pthread_mutex_lock(&inst->lock);
    for (uint32_t i = inst->thr_workers; i < inst->thr_count; i++) {
        GfxhostThr *t = &inst->thr[i];
        if (t->role != GFXHOST_ROLE_RENDER || !t->started || !t->joinable || inst->rt_leave || inst->rt_taken) continue;
        inst->rt_fn = fn, inst->rt_taken = 1;
        *th = t->th;
        pthread_cond_broadcast(&inst->thr_cv);
        r = 0;
        break;
    }
    pthread_mutex_unlock(&inst->lock);
    return r;
}

uint32_t gfxhost__threads_list(GfxhostInstance *inst, GfxhostThreadInfo *out, uint32_t max) {
    pthread_mutex_lock(&inst->lock);
    uint32_t n = 0;
    for (uint32_t i = 0; i < inst->thr_count; i++) {
        const GfxhostThr *t = &inst->thr[i];
        if (!t->started || !t->joinable) continue;
        if (n < max) {
            memset(&out[n], 0, sizeof out[n]);
            out[n].size = (uint32_t)sizeof out[n];
            out[n].role = t->role;
            out[n].os_tid = t->os_tid;
            out[n].index = t->index;
            out[n].placement = t->placement;
            snprintf(out[n].name, sizeof out[n].name, "%s", t->name);
        }
        n++;
    }
    pthread_mutex_unlock(&inst->lock);
    GfxhostThreadInfo io;   // (D34) the I/O thread while it runs
    if (gfxhost__io_info(inst, &io)) {
        if (n < max) out[n] = io;
        n++;
    }
    return n;
}
