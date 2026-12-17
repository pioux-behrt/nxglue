// gfx-host internal: the one worker scheduler (CONTRACTS §1.8 run_jobs / queue_stats, §4 sync workers,
// §6 aging rows). Included by api.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdint.h>

typedef struct GfxhostInstance GfxhostInstance;
typedef struct GfxhostJob GfxhostJob;

// job kinds: the cost estimate and the measured average are per kind (table)
enum {
    GFXHOST__JK_TRANSLATE,     // a shader: on_shader, then translation (50 + 0.5 x instructions us)
    GFXHOST__JK_PREWARM,       // a prewarm / seed entry (as the pipeline build it causes: 2,000 us per stage)
    GFXHOST__JK_PIPELINE,      // a pipeline build (2,000 x stages us)
    GFXHOST__JK_IO,            // a save, merge or pack read (0.1 x KiB + 200 us); I/O-capable
    GFXHOST__JK_TEST,          // white-box tests: the estimate is the job's own amount (us)
    GFXHOST__JK_COUNT
};

struct GfxhostJob {
    GfxhostJob *prev, *next;   // in its (class, bucket) list while queued
    GfxhostJob *hnext;         // in the coalescing table while queued (key != 0)
    uint32_t kind;             // GFXHOST__JK_*
    uint32_t cls;              // GFXHOST_JOB_CRITICAL .. BACKGROUND, now
    uint32_t bucket;           // 0 = the library's own jobs, else the plugin id (deficit round-robin)
    uint32_t io;               // may do I/O: runs on at most N - 1 workers
    uint64_t key;              // coalescing key within kind (0 = never merged)
    uint64_t amount;           // the estimate's input (instructions, stages, KiB, or us for GFXHOST__JK_TEST)
    uint64_t cost_us;          // the estimate when queued
    uint64_t queued_ns;        // when pushed (wait statistics)
    uint64_t class_ns;         // when it entered its current class (aging)
    // the work. run is called with no library lock held; stale (optional) is asked just before run, and a stale
    // job is dropped (counted) without running; drop (optional) frees the payload of a job that never ran or ran.
    void (*run)(GfxhostInstance *inst, GfxhostJob *j, uint32_t worker_index);
    int (*stale)(GfxhostInstance *inst, const GfxhostJob *j);
    void (*drop)(GfxhostInstance *inst, GfxhostJob *j);
    void *payload;
    uint64_t arg;
};

#define GFXHOST__SCHED_CLASSES 3u
#define GFXHOST__SCHED_HASH 1024u
#define GFXHOST__DRR_QUANTUM_US 2000u   // one pipeline stage's estimate: a bucket's credit per round

typedef struct GfxhostSchedKind { uint64_t runs, avg_us; } GfxhostSchedKind;

typedef struct GfxhostSched {
    pthread_mutex_t lock;
    pthread_cond_t work;       // a job was queued, or the scheduler is stopping
    pthread_cond_t idle;       // a job finished (for waits on the queue draining)
    uint32_t buckets;          // plugin count + 1
    GfxhostJob **head, **tail; // [class * buckets + bucket]
    uint64_t *deficit;         // [class * buckets + bucket], us
    uint32_t cursor[GFXHOST__SCHED_CLASSES];
    GfxhostJob *hash[GFXHOST__SCHED_HASH];
    uint32_t running_io, running_total, stopping;
    uint64_t depth[GFXHOST__SCHED_CLASSES], running[GFXHOST__SCHED_CLASSES];
    uint64_t started[GFXHOST__SCHED_CLASSES], coalesced[GFXHOST__SCHED_CLASSES];
    uint64_t dropped_stale[GFXHOST__SCHED_CLASSES], aged_up[GFXHOST__SCHED_CLASSES];
    uint64_t wait_total[GFXHOST__SCHED_CLASSES], wait_max[GFXHOST__SCHED_CLASSES];
    GfxhostSchedKind kinds[GFXHOST__JK_COUNT];
} GfxhostSched;

// the aging limits (CONTRACTS §6, provisional: M1b)
#define GFXHOST__AGE_UP_NS       1000000000ull   // BACKGROUND -> VISIBLE after 1 s in its class
#define GFXHOST__AGE_VISIBLE_NS   250000000ull   // VISIBLE -> CRITICAL after 250 ms

int gfxhost__sched_init(GfxhostSched *s, uint32_t buckets);   // 0, or -1 (no memory)
// Drops every queued job (calls drop) and frees the tables; no job may be running (the workers are joined first).
void gfxhost__sched_fini(GfxhostInstance *inst, GfxhostSched *s);
// Stops waiting takers (gfxhost__sched_take returns NULL from then on) and drops every queued job.
void gfxhost__sched_stop(GfxhostInstance *inst, GfxhostSched *s);
// A zeroed job, counted as a host allocation (the caller holds inst->lock for the fault seam), or NULL.
GfxhostJob *gfxhost__job_new(GfxhostInstance *inst, uint32_t kind, uint32_t cls, uint32_t bucket);
// Queues j (ownership passes). A queued job with the same (kind, key) absorbs it instead: the queued one keeps the
// higher class, j is dropped and freed, and the class's coalesced count grows. Returns 1 queued, 0 merged, -1 the
// scheduler is stopping (j dropped).
int gfxhost__sched_push(GfxhostInstance *inst, GfxhostSched *s, GfxhostJob *j);
// The next job in scheduler order for worker w of n (n = 1: no reservation, no I/O cap; n >= 2: worker 0 takes
// only CRITICAL jobs, I/O jobs run on at most n - 1 workers at once). wait: block until one is there or the
// scheduler stops. Stale jobs found on the way are dropped. NULL: none (or stopping).
GfxhostJob *gfxhost__sched_take(GfxhostInstance *inst, GfxhostSched *s, uint32_t w, uint32_t n, int wait);
// Runs a taken job on this thread (lane P around it: the job sets the callback lanes itself), then frees it.
void gfxhost__sched_exec(GfxhostInstance *inst, GfxhostSched *s, GfxhostJob *j, uint32_t worker_index);
// SYNC_WORKERS: runs queued jobs on the calling thread in order until none is left or max ran (0: no limit).
uint32_t gfxhost__sched_run(GfxhostInstance *inst, GfxhostSched *s, uint32_t max);
// Waiting jobs now: total, and per class into depth[3] (NULL: not wanted).
uint64_t gfxhost__sched_depth(GfxhostSched *s, uint64_t depth[3]);
uint64_t gfxhost__now_ns(GfxhostInstance *inst);   // the platform clock (GfxhostPlatform.now_ns) or CLOCK_MONOTONIC
