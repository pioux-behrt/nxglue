// Handle table and object lifetime. SPDX-License-Identifier: MIT
#include "tk.h"

static void create_event(uint32_t *w, uint32_t *r) {
    CHECK_EQ(svc(0x45, 0, 0, 0, 0), 0);
    *w = (uint32_t)tk_x[1]; *r = (uint32_t)tk_x[2];
}

// The first free slot from 1, numbered 0x100 + slot: the numbering every port had (traces compare).
static void t_slot_numbering(void) {
    tk_boot(0);
    uint32_t w, r, w2, r2;
    create_event(&w, &r);
    CHECK_EQ(w, 0x101); CHECK_EQ(r, 0x102);
    CHECK_EQ(svc(0x16, w, 0, 0, 0), 0);
    create_event(&w2, &r2);
    CHECK_EQ(w2, 0x101); CHECK_EQ(r2, 0x103);
    CHECK_EQ(tk_stats().handles_live, 3);
    CHECK_EQ(svc(0x16, r, 0, 0, 0), 0);      // last handle of the first event: the object is freed (ASan: no leak, no reuse)
    CHECK_EQ(svc(0x11, r, 0, 0, 0), NXRT_R_INVALID_HANDLE);
    CHECK_EQ(svc(0x16, 0x100, 0, 0, 0), 0);  // not a handle: CloseHandle still answers OK, as before
    CHECK_EQ(svc(0x16, 0x5000, 0, 0, 0), 0);
    CHECK_EQ(tk_stats().handles_live, 2);
}

static void t_types(void) {
    tk_boot(0);
    CHECK_EQ(svc(0x15, 0, G(SCRATCH), 0x2000, 3), 0);   // CreateTransferMemory
    uint32_t tm = (uint32_t)tk_x[1];
    uint64_t a = 0, n = 0;
    CHECK(nxrt_tmem_resolve(tm, &a, &n));
    CHECK_EQ(a, G(SCRATCH)); CHECK_EQ(n, 0x2000);
    CHECK(!nxrt_tmem_resolve(tm + 1, &a, &n));
    CHECK_EQ(svc(0x11, tm, 0, 0, 0), NXRT_R_INVALID_HANDLE);   // SignalEvent on a transfer memory
    CHECK_EQ(svc(0x09, tm, 0, 0, 0), NXRT_R_INVALID_HANDLE);   // StartThread on it
    CHECK_EQ(svc(0x0C, 0, tm, 0, 0), NXRT_R_INVALID_HANDLE);   // GetThreadPriority on it (was a wild cast)
    CHECK_EQ(svc(0x11, 0x100, 0, 0, 0), NXRT_R_INVALID_HANDLE);
    CHECK_EQ(svc(0x11, 0xFFFF8000u, 0, 0, 0), NXRT_R_INVALID_HANDLE);   // the pseudo handle outside a guest thread
    CHECK_EQ(nxrt_handle_close(tm), 0);
    CHECK_EQ(nxrt_handle_close(tm), NXRT_R_INVALID_HANDLE);
}

static void t_exhaustion(void) {
    tk_boot(0);
    for (int i = 1; i < 4096; i++) CHECK_EQ(svc(0x15, 0, 0, 0, 0), 0);
    CHECK_EQ(tk_x[1], 0x100 + 4095);
    CHECK_EQ(svc(0x15, 0, 0, 0, 0), NXRT_R_OUT_OF_RESOURCE);
    CHECK_EQ(svc(0x45, 0, 0, 0, 0), NXRT_R_OUT_OF_RESOURCE);
    CHECK_EQ(svc(0x16, 0x150, 0, 0, 0), 0);
    CHECK_EQ(svc(0x45, 0, 0, 0, 0), NXRT_R_OUT_OF_RESOURCE);   // one slot is not a pair: nothing is left half-made
    CHECK_EQ(svc(0x15, 0, 0, 0, 0), 0);
    CHECK_EQ(tk_x[1], 0x150);
    nxrt_reset();
    CHECK_EQ(tk_stats().handles_live, 0);
}

// Host-held objects: valid until the release call whatever the guest closes; dead after a reboot.
static void t_host_objects(void) {
    tk_boot(0);
    uint32_t w, r;
    NxrtEvent *e = nxrt_event_create(&w, &r);
    CHECK(e && w == 0x101 && r == 0x102);
    CHECK_EQ(svc(0x16, w, 0, 0, 0), 0);
    CHECK_EQ(svc(0x16, r, 0, 0, 0), 0);
    nxrt_event_signal(e);
    CHECK(nxrt_event_is_signaled(e));
    nxrt_event_clear(e);
    CHECK(!nxrt_event_is_signaled(e));
    uint32_t sh;
    NxrtShmem *s = nxrt_shmem_create(0x1000, NULL, NULL, &sh);
    CHECK_EQ(svc(0x13, sh, G(SCRATCH), 0x1000, 3), 0);
    CHECK_EQ(nxrt_shmem_addr(s), G(SCRATCH));
    NxrtEvent *noh = nxrt_event_create(NULL, NULL);
    CHECK_EQ(tk_stats().handles_live, 1);
    nxrt_reset();   // "reboot"
    nxrt_event_signal(e);   // a host timer thread that has not heard yet
    CHECK(!nxrt_event_is_signaled(e));
    CHECK_EQ(tk_stats().dead_signals, 1);
    CHECK_EQ(nxrt_shmem_addr(s), 0);
    nxrt_event_release(e);
    nxrt_event_release(noh);
    nxrt_shmem_release(s);
    // a new boot's objects work
    NxrtEvent *e2 = nxrt_event_create(&w, NULL);
    CHECK_EQ(w, 0x101);
    nxrt_event_signal(e2);
    CHECK(nxrt_event_is_signaled(e2));
    CHECK_EQ(svc(0x17, w, 0, 0, 0), 0);                       // ResetSignal
    CHECK_EQ(svc(0x17, w, 0, 0, 0), NXRT_R_INVALID_STATE);    // ... on an event that is not signaled
    nxrt_event_release(e2);
}

// Handle reads race handle closes on other threads: every read is under the kernel lock.
static _Atomic int churn_stop;
static void *churn(void *arg) {
    (void)arg;
    uint64_t x[8];
    for (int i = 0; i < 20000; i++) {
        nxrt_test_svc(x, 0x45, 0, 0, 0, 0, 0, 0);
        uint32_t w = (uint32_t)x[1], r = (uint32_t)x[2];
        nxrt_test_svc(x, 0x11, w, 0, 0, 0, 0, 0);
        nxrt_test_svc(x, 0x16, w, 0, 0, 0, 0, 0);
        nxrt_test_svc(x, 0x16, r, 0, 0, 0, 0, 0);
    }
    return NULL;
}
static void *poke(void *arg) {
    (void)arg;
    uint64_t x[8];
    while (!atomic_load(&churn_stop))
        for (uint32_t h = 0x101; h < 0x110; h++) { nxrt_test_svc(x, 0x11, h, 0, 0, 0, 0, 0); nxrt_test_svc(x, 0x12, h, 0, 0, 0, 0, 0); }
    return NULL;
}
static void t_concurrent_close(void) {
    tk_boot(0);
    pthread_t c[3], p[2];
    for (int i = 0; i < 2; i++) pthread_create(&p[i], NULL, poke, NULL);
    for (int i = 0; i < 3; i++) pthread_create(&c[i], NULL, churn, NULL);
    for (int i = 0; i < 3; i++) pthread_join(c[i], NULL);
    atomic_store(&churn_stop, 1);
    for (int i = 0; i < 2; i++) pthread_join(p[i], NULL);
    CHECK_EQ(tk_stats().handles_live, 0);
}

static const th_case cases[] = {
    TH_CASE(t_slot_numbering, "CONTRACTS 5 handles"),
    TH_CASE(t_types, "CONTRACTS 5 handles"),
    TH_CASE(t_exhaustion, "CONTRACTS 5 handles"),
    TH_CASE(t_host_objects, "CONTRACTS 8 (H6, H12)"),
    TH_CASE(t_concurrent_close, "H6"),
};
TH_MAIN(cases)
