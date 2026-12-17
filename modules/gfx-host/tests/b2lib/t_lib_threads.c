// White-box tests of the worker pools (src/api/threads.c): jobs run on the
// library's own workers, destroy drops queued jobs and returns only after the running one ended, a placement part
// the OS refuses is reported per thread and logged once, the pool size rules, and the thread table as a create
// fault phase. The black-box side is tests/b2/t_threads.c and t_create.c t_destroy_joins_threads.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include <stdatomic.h>
#include <sys/syscall.h>

static uint8_t g_code[32][256];
static GfxhostShaderBlob blob(unsigned which) {
    for (unsigned i = 0; i < 256; i++) g_code[which][i] = (uint8_t)(i * 13 + which * 7 + 1);
    GfxhostShaderBlob b = { .size = sizeof b, .stage = GFXHOST_STAGE_FS, .code = g_code[which], .len = 256,
                          .const_offset = 192, .const_size = 64 };
    return b;
}

static atomic_uint g_calls;
static atomic_uint g_on_worker;            // calls made on a thread gfxhost_threads lists
static uint64_t g_tids[64];
static uint32_t g_ntids;
static unsigned g_sleep_ms;
static void on_shader(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) {
    (void)c, (void)s, (void)e;
    uint64_t me = (uint64_t)syscall(SYS_gettid);
    for (uint32_t i = 0; i < g_ntids; i++)
        if (g_tids[i] == me) atomic_fetch_add(&g_on_worker, 1);
    if (g_sleep_ms) {
        struct timespec ts = { 0, (long)g_sleep_ms * 1000000L };
        nanosleep(&ts, NULL);
    }
    atomic_fetch_add(&g_calls, 1);
}

static GfxhostInstance *setup(B2Env *e, GfxhostPlugin *p, const GfxhostPlugin **pl) {
    atomic_store(&g_calls, 0);
    atomic_store(&g_on_worker, 0);
    b2_env_init(e, 0);
    b2_plugin(p, "b2-workers");
    p->interest = GFXHOST_WANT_SHADER;
    p->on_shader = on_shader;
    p->flags = GFXHOST_PLUGIN_CONCURRENT_OK;
    pl[0] = p;
    e->cfg.plugins = pl;
    e->cfg.plugin_count = 1;
    e->cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(e);
    GfxhostThreadInfo t[64];
    memset(t, 0, sizeof t);
    g_ntids = gfxhost_threads(inst, t, 64);
    CHECK(g_ntids > 0 && g_ntids <= 64);
    for (uint32_t i = 0; i < g_ntids; i++) g_tids[i] = t[i].os_tid;
    return inst;
}

static void t_lib_workers_run_prep_jobs(void) {   // : BACKGROUND jobs run on the library's workers
    g_sleep_ms = 0;
    B2Env e;
    GfxhostPlugin p;
    const GfxhostPlugin *pl[1];
    GfxhostInstance *inst = setup(&e, &p, pl);
    GfxhostShaderBlob b[16];
    for (unsigned i = 0; i < 16; i++) b[i] = blob(i);
    CHECK_RES(gfxhost_prep_add(inst, b, 16, 0), GFXHOST_OK);
    for (int i = 0; i < 500 && atomic_load(&g_calls) < 16; i++) {
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    EXPECT_EQ(atomic_load(&g_calls), 16);
    EXPECT_EQ(atomic_load(&g_on_worker), 16);           // never on the calling thread
    gfxhost__clear_error();
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 0);             // and run_jobs stays a SYNC_WORKERS call
    EXPECT(strstr(b2_err_text(NULL), "GFXHOST_E_UNSUPPORTED") != NULL);
    b2_destroy(&e);
}

static void t_lib_destroy_drops_queued(void) {   // §1.2 destroy Post: queued jobs dropped, no callback after return
    g_sleep_ms = 40;
    B2Env e;
    GfxhostPlugin p;
    const GfxhostPlugin *pl[1];
    GfxhostInstance *inst = setup(&e, &p, pl);
    GfxhostShaderBlob b[32];
    for (unsigned i = 0; i < 32; i++) b[i] = blob(i);
    CHECK_RES(gfxhost_prep_add(inst, b, 32, 0), GFXHOST_OK);
    b2_destroy(&e);
    unsigned at_return = atomic_load(&g_calls);
    struct timespec ts = { 0, 150 * 1000 * 1000 };
    nanosleep(&ts, NULL);
    EXPECT_EQ(atomic_load(&g_calls), at_return);        // nothing ran after destroy returned
    EXPECT(at_return < 32);                              // and the queue was dropped, not drained
    g_sleep_ms = 0;
}

static void t_lib_placement_refused_logged_once(void) {   // §1.4 r10: per-thread report, one WARN per part
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostThreadPlacement p = { .size = sizeof p, .role = GFXHOST_ROLE_SHADER_WORKER, .priority = GFXHOST_PRIO_INHERIT,
                               .max_threads = 3 };
    p.cpu_mask[3] = 1ull << 63;                          // CPU 255: in no test machine's set
    e.cfg.threads = &p;
    e.cfg.thread_count = 1;
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    GfxhostInstance *inst = b2_create(&e);
    GfxhostThreadInfo t[64];
    memset(t, 0, sizeof t);
    uint32_t n = gfxhost_threads(inst, t, 64), shader = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (t[i].role != GFXHOST_ROLE_SHADER_WORKER) {
            EXPECT_EQ(t[i].placement, 0);                // the other pool asked nothing
            continue;
        }
        shader++;
        EXPECT_EQ(t[i].placement, GFXHOST_PLACED_CPU_FAILED);
    }
    EXPECT_EQ(shader, 1);                                // a mask with no usable CPU still gets one worker
    EXPECT_EQ(b2_log_count[GFXHOST_LOG_WARN] - warns, 1);
    b2_destroy(&e);
}

static void t_lib_pool_sizes(void) {   // CONTRACTS §1.4: 1 .. one per CPU of the set; max_threads caps
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostThreadInfo t[64];
    memset(t, 0, sizeof t);
    uint32_t n = gfxhost_threads(inst, t, 64), shader = 0, pipe = 0, render = 0, vsync = 0;
    for (uint32_t i = 0; i < n; i++) {
        shader += t[i].role == GFXHOST_ROLE_SHADER_WORKER;
        pipe += t[i].role == GFXHOST_ROLE_PIPELINE_WORKER;
        render += t[i].role == GFXHOST_ROLE_RENDER;
        vsync += t[i].role == GFXHOST_ROLE_VSYNC;
        EXPECT(strncmp(t[i].name, "nvnh-", 5) == 0);
    }
    EXPECT(shader >= 1 && shader <= 4 && (long)shader <= cpus);
    EXPECT(pipe >= 1 && pipe <= 2 && (long)pipe <= cpus);
    EXPECT_EQ(render, 1);                                // C2b (D19): one RENDER thread, after the pools
    EXPECT_EQ(vsync, 1);                                 // (D24) and one VSYNC thread
    EXPECT_EQ(n, shader + pipe + render + vsync);        // (I/O: H7)
    EXPECT_EQ(inst->thr_workers, shader + pipe);
    pthread_mutex_lock(&inst->lock);
    EXPECT_EQ(inst->thr[0].role, GFXHOST_ROLE_SHADER_WORKER);   // scheduler worker 0 (CRITICAL's) is a shader worker
    EXPECT_EQ(inst->thr[0].worker, 0);
    pthread_mutex_unlock(&inst->lock);
    b2_destroy(&e);
}

static void t_lib_threads_fault_phase(void) {   // CONTRACTS §4 GFXHOST_FAULT_ALLOC: the thread table, all or nothing
    unsigned base = b2_thread_count();
    B2Env e;
    b2_env_init(&e, 0);
    uint64_t n = b2_create_allocs(&e);
    unsigned threads = 0;
    for (uint32_t k = 0; k < n; k++) {
        b2_fail_alloc(&e, k);
        GfxhostInstance *inst = NULL;
        CHECK_RES(gfxhost_create(&e.cfg, &inst), GFXHOST_E_NO_MEMORY);
        threads += strstr(b2_err_text(NULL), "(threads)") != NULL;
    }
    EXPECT_EQ(threads, 1);
    EXPECT_EQ(b2_thread_count_settled(base), base);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_workers_run_prep_jobs, " (white-box)"),
    TH_CASE(t_lib_destroy_drops_queued, "CONTRACTS §1.2 destroy Post (white-box)"),
    TH_CASE(t_lib_placement_refused_logged_once, "CONTRACTS §1.4 r10 (white-box)"),
    TH_CASE(t_lib_pool_sizes, "CONTRACTS §1.4 worker counts (white-box)"),
    TH_CASE(t_lib_threads_fault_phase, "CONTRACTS §4 GFXHOST_FAULT_ALLOC (white-box)"),
};
TH_MAIN(cases)
