// gfxhost_cancel_waits as a void call (CONTRACTS §1.2 row, §0 void rule), and from B3 C4
// its effect: a guest thread blocked in a library wait returns as on a timeout (CONTRACTS §1.2 r5).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

static void t_cancel_null(void) {   // §0: void calls ignore misuse
    gfxhost_cancel_waits(NULL);
    CHECK(1);
}

// With no waiter in B2 these pass against a no-op cancel_waits: smoke tests (no crash, the instance still works,
// a void call leaves the last error alone, §0). The wake-up itself is t_cancel_wakes_waiter.
static void t_cancel_no_waiters(void) {   // §1.2: no waiters is fine; later calls still work
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    b2_leave_error();
    size_t before = b2_err_len(NULL);
    CHECK(before > 0);
    gfxhost_cancel_waits(inst);
    gfxhost_cancel_waits(inst);
    EXPECT_EQ(b2_err_len(NULL), before);                  // §0: a void call neither sets nor clears it
    GfxhostCaps caps = { .size = sizeof caps };
    EXPECT_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    b2_destroy(&e);
}

static GfxhostInstance *g_inst;
static void *canceller(void *arg) {
    (void)arg;
    for (int i = 0; i < 1000; i++) gfxhost_cancel_waits(g_inst);
    return NULL;
}
static void t_cancel_concurrent(void) {   // §1.2 "thread-safe: yes"
    B2Env e;
    b2_env_init(&e, 0);
    g_inst = b2_create(&e);
    pthread_t th[4];
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, canceller, NULL);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    GfxhostCaps caps = { .size = sizeof caps };
    EXPECT_RES(gfxhost_caps(g_inst, &caps), GFXHOST_OK);       // still a working instance
    EXPECT_RES(gfxhost_destroy(g_inst, 0, 0), GFXHOST_OK);
    b2_rmrf(e.root);
}

// A guest thread blocked in a library wait (C4): the render thread is held inside the port's present_record, so a
// guest nvnSyncWait on a fence placed after that present waits for it (NVN: the nvnSyncWait result, timed out = 2).
#define GFXHOST_SYNC_TIMEOUT_EXPIRED 2u
#define EXPECTF(c, ...) do { if (!(c)) { th__report(__FILE__, __LINE__, __VA_ARGS__); th__soft_failures++; } } while (0)
static pthread_mutex_t g_hmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_hcv = PTHREAD_COND_INITIALIZER;
static int g_hheld, g_hrelease;
static void hold_present(void *ctx, const GfxhostPresentTarget *t) {
    (void)ctx, (void)t;
    pthread_mutex_lock(&g_hmu);
    g_hheld++;
    pthread_cond_broadcast(&g_hcv);
    while (!g_hrelease) pthread_cond_wait(&g_hcv, &g_hmu);
    pthread_mutex_unlock(&g_hmu);
}
static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
typedef struct Waiter {
    NvsScript *s;
    uint64_t timeout, res, ns;
    atomic_int done;
} Waiter;
static uint64_t sync_wait(NvsScript *s, uint64_t timeout, uint64_t *ns) {
    uint64_t x[2] = { nvs_var(s, "$sync"), timeout }, t0 = mono_ns();
    uint64_t r = nvs_call(s, "nvnSyncWait", x, 2, NULL, 0);
    if (ns) *ns = mono_ns() - t0;
    return r;
}
static void *waiter(void *p) {
    Waiter *w = p;
    w->res = sync_wait(w->s, w->timeout, &w->ns);
    atomic_store(&w->done, 1);
    return NULL;
}
static const char g_fenced_present[] =
    "$sync = obj NVNsync\nexpect call nvnSyncInitialize $sync $dev == 1\n"
    "call nvnWindowAcquireTexture $win 0 $idx\ncall nvnQueuePresentTexture $q $win 0\n"
    "call nvnQueueFenceSync $q $sync 0 0\ncall nvnQueueFlush $q\n";

static void t_cancel_wakes_waiter(void) {   // §1.2 r5: a waiter exists only from B3
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.test.flags &= ~GFXHOST_TEST_MANUAL_RENDER;   // (the RENDER thread runs the frames)
    e.host.present_record = hold_present;
    g_hheld = g_hrelease = 0;
    NvsScript *s = nvs_frames_start(&e);
    CHECK_RES(nvs_run(s, g_fenced_present, sizeof g_fenced_present - 1), GFXHOST_OK);
    pthread_mutex_lock(&g_hmu);
    for (int i = 0; i < 1000 && !g_hheld; i++) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 10000000;
        if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
        pthread_cond_timedwait(&g_hcv, &g_hmu, &ts);
    }
    int held = g_hheld;
    pthread_mutex_unlock(&g_hmu);
    CHECKF(held, "present_record never ran within 10 s");
    // the guest thread waits with no timeout; cancel_waits (repeated until it returns: it may not be waiting yet)
    Waiter w = { .s = s, .timeout = UINT64_MAX };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, waiter, &w) == 0);
    for (int i = 0; i < 500 && !atomic_load(&w.done); i++) {
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
        if (i >= 5) gfxhost_cancel_waits(e.inst);
    }
    int done = atomic_load(&w.done);
    if (!done) {   // (don't leave the guest thread blocked: release the render thread, then fail)
        pthread_mutex_lock(&g_hmu);
        g_hrelease = 1;
        pthread_cond_broadcast(&g_hcv);
        pthread_mutex_unlock(&g_hmu);
    }
    pthread_join(th, NULL);
    CHECKF(done, "nvnSyncWait did not return within 5 s of cancel_waits");
    EXPECT_EQ(w.res, GFXHOST_SYNC_TIMEOUT_EXPIRED);   // as if timed out, while the render thread is still held
    EXPECT(w.ns >= 40000000u);                // (it was blocked: cancel_waits came 50 ms after the start at the earliest)
    uint64_t blocked = gfxhost_blocked_ns(e.inst, s->gctx);
    EXPECTF(blocked >= 40000000u && blocked <= w.ns, "blocked_ns %llu, the wait took %llu ns",
            (unsigned long long)blocked, (unsigned long long)w.ns);
    EXPECT_EQ(gfxhost_blocked_ns(e.inst, NULL), 0);   // (no guest context: nothing)
    // later waits block as usual: a 100 ms timeout runs out (nothing cancels it), the render thread still held
    uint64_t ns = 0;
    EXPECT_EQ(sync_wait(s, 100000000u, &ns), GFXHOST_SYNC_TIMEOUT_EXPIRED);
    EXPECTF(ns >= 90000000u, "a 100 ms wait returned after %llu ns", (unsigned long long)ns);
    EXPECT(gfxhost_blocked_ns(e.inst, s->gctx) >= blocked + 90000000u);
    pthread_mutex_lock(&g_hmu);
    g_hrelease = 1;
    pthread_cond_broadcast(&g_hcv);
    pthread_mutex_unlock(&g_hmu);
    uint64_t r = sync_wait(s, UINT64_MAX, NULL);   // the frame runs: the fence is reached
    EXPECTF(r == 0 || r == 1, "nvnSyncWait after the frame ran: %llu (want ALREADY_SIGNALED or CONDITION_SATISFIED)",
            (unsigned long long)r);
    nvs_close(s);
    b2_destroy(&e);
}

// cancel_waits on a LOST instance (the device lost at the guest's submit, C4): still a working void call, the
// last error untouched; a guest wait after loss doesn't block (NVN calls are no-ops, §1.9); destroy succeeds.
static void t_cancel_survives_loss(void) {   // §1.2 "survives loss"
    uint64_t after = nvs_lost_after_n();
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_DEVICE_LOST, .after_n = (uint32_t)after, .count = 1 };
    e.test.faults = &f;
    e.test.fault_count = 1;
    NvsScript *s = nvs_frames_start(&e);
    GfxhostProc wait = gfxhost_proc(e.inst, "nvnSyncWait"), fence = gfxhost_proc(e.inst, "nvnQueueFenceSync");
    CHECK(wait && fence);
    CHECK_RES(nvs_run(s, "$sync = obj NVNsync\nexpect call nvnSyncInitialize $sync $dev == 1\n", sizeof "$sync = obj NVNsync\nexpect call nvnSyncInitialize $sync $dev == 1\n" - 1), GFXHOST_OK);
    CHECK_RES(nvs_run(s, nvs_submit_one, sizeof nvs_submit_one - 1), GFXHOST_OK);
    CHECK_EQ(gfxhost_device_state(e.inst), GFXHOST_DEVICE_LOST);
    EXPECT_RES(gfxhost_set_guest_clock(e.inst, 1, 1, 0), GFXHOST_E_DEVICE_LOST);   // (no "survives loss": an error)
    size_t before = b2_err_len(e.inst);
    CHECK(before > 0);
    gfxhost_cancel_waits(e.inst);
    gfxhost_cancel_waits(e.inst);
    EXPECT_EQ(b2_err_len(e.inst), before);   // §0: a void call neither sets nor clears it
    uint64_t vs = nvs_var(s, "$sync"), t0 = mono_ns();
    nvs_call_proc(s, fence, (uint64_t[]){ nvs_var(s, "$q"), vs, 0, 0 }, 4);
    EXPECT_EQ(nvs_call_proc(s, wait, (uint64_t[]){ vs, UINT64_MAX }, 2), 0);   // a no-op: already signalled
    EXPECT(mono_ns() - t0 < 1000000000u);
    nvs_close(s);
    b2_destroy(&e);
}

// r14: gfxhost_proc, proc_count and proc_name survive loss. A port that resolves entry points
// lazily gets a working no-op after the loss (CONTRACTS §1.9): never NULL for a known name.
static void t_proc_lazy_after_loss(void) {   // §1.9 r14
    uint64_t after = nvs_lost_after_n();
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_DEVICE_LOST, .after_n = (uint32_t)after, .count = 1 };
    e.test.faults = &f;
    e.test.fault_count = 1;
    NvsScript *s = nvs_frames_start(&e);
    uint32_t count = gfxhost_proc_count(e.inst);
    CHECK(count > 0);
    CHECK_RES(nvs_run(s, nvs_submit_one, sizeof nvs_submit_one - 1), GFXHOST_OK);
    CHECK_EQ(gfxhost_device_state(e.inst), GFXHOST_DEVICE_LOST);
    EXPECT_EQ(gfxhost_proc_count(e.inst), count);
    EXPECT_EQ(b2_err_len(e.inst), 0);
    EXPECT(gfxhost_proc_name(e.inst, 0) != NULL);
    EXPECT_EQ(b2_err_len(e.inst), 0);
    // resolved for the first time after the loss
    GfxhostProc init = gfxhost_proc(e.inst, "nvnSyncInitialize"), wait = gfxhost_proc(e.inst, "nvnSyncWait"),
                fin = gfxhost_proc(e.inst, "nvnQueueFinish");
    CHECK(init && wait && fin);
    EXPECT_EQ(b2_err_len(e.inst), 0);
    uint64_t t0 = mono_ns();
    EXPECT_EQ(nvs_call_proc(s, init, (uint64_t[]){ nvs_var(s, "$dev"), nvs_var(s, "$dev") }, 2), 1);   // success flag
    EXPECT_EQ(nvs_call_proc(s, wait, (uint64_t[]){ nvs_var(s, "$dev"), UINT64_MAX }, 2), 0);   // ALREADY_SIGNALED
    nvs_call_proc(s, fin, (uint64_t[]){ nvs_var(s, "$q") }, 1);
    EXPECT(mono_ns() - t0 < 1000000000u);   // nothing blocks
    EXPECT(gfxhost_proc(e.inst, "nvnNoSuchEntryPoint") == NULL);
    EXPECT(b2_err_len(e.inst) > 0);
    nvs_close(s);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_cancel_null, "CONTRACTS §0 void rule"),
    TH_CASE(t_cancel_no_waiters, "CONTRACTS §1.2 cancel_waits; "),
    TH_CASE(t_cancel_concurrent, "CONTRACTS §1.2 thread-safe"),
    TH_CASE(t_cancel_wakes_waiter, "CONTRACTS §1.2 r5 (B3)"),
    TH_CASE(t_cancel_survives_loss, "CONTRACTS §1.2 (B3)"),
    TH_CASE(t_proc_lazy_after_loss, "CONTRACTS §1.9 r14: proc survives loss (B3, Q4)"),
};
TH_MAIN(cases)
