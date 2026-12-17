// White-box tests of the worker scheduler (src/api/sched.c): class order, aging on the platform
// clock, deficit round-robin across buckets, coalescing, staleness, the reserved worker and the I/O cap. They drive
// a scheduler of their own (buckets 0..2) with test jobs whose cost is their amount, on a live instance's clock.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static uint64_t g_now;
static uint64_t clock_now(void *ctx) { (void)ctx; return g_now; }
static void clock_sleep(void *ctx, uint64_t t) { (void)ctx; if (t > g_now) g_now = t; }

static GfxhostPlatform g_plat = { .size = sizeof(GfxhostPlatform), .now_ns = clock_now, .sleep_until_ns = clock_sleep };

typedef struct Ran { uint32_t n; uint64_t arg[64]; uint32_t dropped; } Ran;
static Ran g_ran;
static void run_rec(GfxhostInstance *inst, GfxhostJob *j, uint32_t w) {
    (void)inst, (void)w;
    if (g_ran.n < 64) g_ran.arg[g_ran.n] = j->arg;
    g_ran.n++;
}
static void drop_rec(GfxhostInstance *inst, GfxhostJob *j) { (void)inst, (void)j; g_ran.dropped++; }
static int always_stale(GfxhostInstance *inst, const GfxhostJob *j) { (void)inst, (void)j; return 1; }

static GfxhostInstance *setup(B2Env *e, GfxhostSched *s) {
    memset(&g_ran, 0, sizeof g_ran);
    g_now = 1000;
    b2_env_init(e, B2_SYNC);
    e->host.platform = &g_plat;
    GfxhostInstance *inst = b2_create(e);
    CHECK(gfxhost__sched_init(s, 3) == 0);
    return inst;
}
static GfxhostJob *job(GfxhostInstance *inst, uint32_t cls, uint32_t bucket, uint64_t cost, uint64_t arg) {
    pthread_mutex_lock(&inst->lock);
    GfxhostJob *j = gfxhost__job_new(inst, GFXHOST__JK_TEST, cls, bucket);
    pthread_mutex_unlock(&inst->lock);
    CHECK(j != NULL);
    j->amount = cost;
    j->arg = arg;
    j->run = run_rec;
    j->drop = drop_rec;
    return j;
}
static void push(GfxhostInstance *inst, GfxhostSched *s, GfxhostJob *j, int want) {
    CHECK_EQ(gfxhost__sched_push(inst, s, j), want);
}
static void done(B2Env *e, GfxhostSched *s) {
    gfxhost__sched_fini(e->inst, s);
    b2_destroy(e);
}

static void t_lib_sched_class_order(void) {   // : strict priority between classes, FIFO within a bucket
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 1), 1);
    push(inst, &s, job(inst, GFXHOST_JOB_VISIBLE, 0, 10, 2), 1);
    push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 3), 1);
    push(inst, &s, job(inst, GFXHOST_JOB_CRITICAL, 0, 10, 4), 1);
    uint64_t d[3];
    EXPECT_EQ(gfxhost__sched_depth(&s, d), 4);
    EXPECT_EQ(d[0], 1);
    EXPECT_EQ(d[1], 1);
    EXPECT_EQ(d[2], 2);
    EXPECT_EQ(gfxhost__sched_run(inst, &s, 0), 4);
    CHECK_EQ(g_ran.n, 4);
    EXPECT_EQ(g_ran.arg[0], 4);
    EXPECT_EQ(g_ran.arg[1], 2);
    EXPECT_EQ(g_ran.arg[2], 1);
    EXPECT_EQ(g_ran.arg[3], 3);
    EXPECT_EQ(g_ran.dropped, 4);                             // drop frees every payload, run or not
    EXPECT_EQ(s.started[2], 2);
    done(&e, &s);
}

static void t_lib_sched_aging(void) {   //  / CONTRACTS §6: BACKGROUND -> VISIBLE after 1 s, VISIBLE -> CRITICAL 250 ms
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 1, 10, 7), 1);
    // two workers: worker 0 is reserved for CRITICAL, so it takes the job only once it has aged up twice
    EXPECT(gfxhost__sched_take(inst, &s, 0, 2, 0) == NULL);
    g_now += GFXHOST__AGE_UP_NS + 1;
    EXPECT(gfxhost__sched_take(inst, &s, 0, 2, 0) == NULL);  // now VISIBLE
    EXPECT_EQ(s.aged_up[2], 1);
    EXPECT_EQ(s.depth[1], 1);
    g_now += GFXHOST__AGE_VISIBLE_NS + 1;
    GfxhostJob *j = gfxhost__sched_take(inst, &s, 0, 2, 0);   // now CRITICAL
    CHECK(j != NULL);
    EXPECT_EQ(j->cls, GFXHOST_JOB_CRITICAL);
    EXPECT_EQ(s.aged_up[1], 1);
    EXPECT_EQ(s.wait_max[0], GFXHOST__AGE_UP_NS + GFXHOST__AGE_VISIBLE_NS + 2);   // the wait is from the push
    gfxhost__sched_exec(inst, &s, j, 0);
    EXPECT_EQ(g_ran.n, 1);
    done(&e, &s);
}

static void t_lib_sched_drr(void) {   // : deficit round-robin across buckets, weighted by cost
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    for (uint64_t i = 0; i < 8; i++) {
        push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 1, 4000, 100 + i), 1);   // expensive jobs, bucket 1
        push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 2, 1000, 200 + i), 1);   // cheap jobs, bucket 2
    }
    uint64_t cost[3] = {0};
    for (int k = 0; k < 10; k++) {
        GfxhostJob *j = gfxhost__sched_take(inst, &s, 0, 1, 0);
        CHECK(j != NULL);
        cost[j->bucket] += j->cost_us;
        gfxhost__sched_exec(inst, &s, j, 0);
        // while both buckets have work, the cost each has been served stays within one job and one quantum
        uint64_t a = cost[1], b = cost[2], diff = a > b ? a - b : b - a;
        EXPECT(diff <= 4000 + GFXHOST__DRR_QUANTUM_US);
    }
    EXPECT(cost[1] >= 4000);                                 // the expensive bucket isn't starved
    EXPECT(cost[2] >= 4000);
    done(&e, &s);
}

static void t_lib_sched_coalesce(void) {   // : same (kind, key) merged, keeping the higher class
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    GfxhostJob *a = job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 1), *b = job(inst, GFXHOST_JOB_CRITICAL, 0, 10, 2);
    a->key = b->key = 0xabc;
    push(inst, &s, a, 1);
    push(inst, &s, b, 0);                                    // merged into a, which moves up to CRITICAL
    EXPECT_EQ(g_ran.dropped, 1);
    uint64_t d[3];
    EXPECT_EQ(gfxhost__sched_depth(&s, d), 1);
    EXPECT_EQ(d[0], 1);
    EXPECT_EQ(s.coalesced[0], 1);
    GfxhostJob *c = job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 3);   // a lower class merges and changes nothing
    c->key = 0xabc;
    push(inst, &s, c, 0);
    EXPECT_EQ(gfxhost__sched_run(inst, &s, 0), 1);
    EXPECT_EQ(g_ran.arg[0], 1);
    GfxhostJob *d2 = job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 4);  // the key is free again once a ran
    d2->key = 0xabc;
    push(inst, &s, d2, 1);
    done(&e, &s);
}

static void t_lib_sched_stale(void) {   // : a stale job is dropped before it runs, and counted
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    GfxhostJob *j = job(inst, GFXHOST_JOB_VISIBLE, 0, 10, 1);
    j->stale = always_stale;
    push(inst, &s, j, 1);
    push(inst, &s, job(inst, GFXHOST_JOB_VISIBLE, 0, 10, 2), 1);
    EXPECT_EQ(gfxhost__sched_run(inst, &s, 0), 1);
    EXPECT_EQ(g_ran.n, 1);
    EXPECT_EQ(g_ran.arg[0], 2);
    EXPECT_EQ(s.dropped_stale[1], 1);
    done(&e, &s);
}

static void t_lib_sched_io_cap(void) {   // : n = 2: one worker reserved for CRITICAL, I/O on at most n - 1
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    GfxhostJob *a = job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 1), *b = job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 2);
    a->io = b->io = 1;
    push(inst, &s, a, 1);
    push(inst, &s, b, 1);
    GfxhostJob *t1 = gfxhost__sched_take(inst, &s, 1, 2, 0);
    CHECK(t1 != NULL);
    EXPECT(gfxhost__sched_take(inst, &s, 1, 2, 0) == NULL); // the I/O cap (1)
    EXPECT(gfxhost__sched_take(inst, &s, 0, 2, 0) == NULL); // the reserved worker takes CRITICAL only
    gfxhost__sched_exec(inst, &s, t1, 1);
    GfxhostJob *t2 = gfxhost__sched_take(inst, &s, 1, 2, 0);
    CHECK(t2 != NULL);
    gfxhost__sched_exec(inst, &s, t2, 1);
    EXPECT_EQ(g_ran.n, 2);
    done(&e, &s);
}

static void t_lib_sched_stop(void) {   // stop drops what is queued and refuses new jobs
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 1), 1);
    gfxhost__sched_stop(inst, &s);
    EXPECT_EQ(g_ran.dropped, 1);
    EXPECT(gfxhost__sched_take(inst, &s, 0, 1, 1) == NULL); // a waiting take returns at once
    push(inst, &s, job(inst, GFXHOST_JOB_BACKGROUND, 0, 10, 2), -1);
    EXPECT_EQ(g_ran.n, 0);
    done(&e, &s);
}

static void t_lib_queue_stats_from_sched(void) {   // CONTRACTS §1.8 queue_stats: the instance's scheduler
    B2Env e;
    GfxhostSched s;
    GfxhostInstance *inst = setup(&e, &s);
    pthread_mutex_lock(&inst->lock);
    GfxhostJob *j = gfxhost__job_new(inst, GFXHOST__JK_TEST, GFXHOST_JOB_VISIBLE, 0);
    pthread_mutex_unlock(&inst->lock);
    CHECK(j != NULL);
    j->run = run_rec;
    push(inst, &inst->sched, j, 1);
    GfxhostQueueStats q[3];
    CHECK_EQ(gfxhost_queue_stats(inst, q, 3), 3);
    EXPECT_EQ(q[1].job_class, GFXHOST_JOB_VISIBLE);
    EXPECT_EQ(q[1].depth, 1);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 1);
    CHECK_EQ(gfxhost_queue_stats(inst, q, 3), 3);
    EXPECT_EQ(q[1].depth, 0);
    EXPECT_EQ(q[1].started, 1);
    done(&e, &s);
}

static const th_case cases[] = {
    TH_CASE(t_lib_sched_class_order, " classes (white-box)"),
    TH_CASE(t_lib_sched_aging, " aging; CONTRACTS §6 (white-box)"),
    TH_CASE(t_lib_sched_drr, " deficit round-robin (white-box)"),
    TH_CASE(t_lib_sched_coalesce, " coalescing (white-box)"),
    TH_CASE(t_lib_sched_stale, " staleness (white-box)"),
    TH_CASE(t_lib_sched_io_cap, " reserved worker, I/O cap (white-box)"),
    TH_CASE(t_lib_sched_stop, "; destroy drops queued jobs (white-box)"),
    TH_CASE(t_lib_queue_stats_from_sched, "CONTRACTS §1.8 queue_stats, run_jobs (white-box)"),
};
TH_MAIN(cases)
