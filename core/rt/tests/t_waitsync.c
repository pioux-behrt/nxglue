// WaitSynchronization, events, cancel. SPDX-License-Identifier: MIT
#include "tk.h"

static uint32_t hs[3];
static void body_wait(TkThread *t) {
    atomic_store(&t->flag, 1);
    t->result = svc(0x18, 0, (uint64_t)(uintptr_t)hs, 3, t->n);
    t->n = tk_x[1];
    atomic_store(&t->flag, 2);
}
static uint32_t ev_w[3];
static void make_events(void) {
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(svc(0x45, 0, 0, 0, 0), 0);
        ev_w[i] = (uint32_t)tk_x[1]; hs[i] = (uint32_t)tk_x[2];
    }
}

static void t_signal_and_index(void) {
    tk_boot(0);
    make_events();
    TkThread a = {0}, b = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_wait, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_sleep_ms(30);
    CHECK_EQ(atomic_load(&a.flag), 1);
    CHECK_EQ(svc(0x11, ev_w[2], 0, 0, 0), 0);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, 0); CHECK_EQ(a.n, 2);
    // still signaled (events stay until cleared); a lower index wins when both are
    CHECK_EQ(svc(0x11, ev_w[1], 0, 0, 0), 0);
    b.n = 0;
    tk_start(&b, body_wait, 44, -1);
    CHECK(tk_wait_done(&b, 2000));
    CHECK_EQ(b.result, 0); CHECK_EQ(b.n, 1);
    CHECK_EQ(svc(0x12, hs[1], 0, 0, 0), 0);           // ClearEvent
    CHECK_EQ(svc(0x17, hs[2], 0, 0, 0), 0);           // ResetSignal
    CHECK_EQ(svc(0x17, hs[2], 0, 0, 0), NXRT_R_INVALID_STATE);
    tk_stop_all();
}

static void t_timeouts_and_errors(void) {
    tk_boot(0);
    make_events();
    TkThread a = {0}, b = {0}, c = {0};
    a.n = 0;                                          // poll
    tk_start(&a, body_wait, 44, -1);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_TIMEOUT);
    uint64_t t0 = tk_ms();
    b.n = 40000000;
    tk_start(&b, body_wait, 44, -1);
    CHECK(tk_wait_done(&b, 2000));
    CHECK_EQ(b.result, NXRT_R_TIMEOUT);
    CHECK(tk_ms() - t0 >= 38);
    CHECK(tk_create(&c, body_wait, 44, -1) != 0);     // (before the close: its handle must not take the freed slot)
    CHECK_EQ(svc(0x16, hs[1], 0, 0, 0), 0);           // one of the handles is closed
    c.n = (uint64_t)-1;
    CHECK_EQ(svc(0x09, c.handle, 0, 0, 0), 0);
    CHECK(tk_wait_done(&c, 2000));
    CHECK_EQ(c.result, NXRT_R_INVALID_HANDLE);
    CHECK(strstr(W->log, "invalid handle") != NULL);
    tk_stop_all();
}

// a wait on an invalid handle: the guest call chain of the first few (3, counted over the process), then the line only
static _Atomic int chains;
static void count_chain(const void *ctx) { (void)ctx; atomic_fetch_add(&chains, 1); }
static void t_invalid_handle_chain(void) {
    tk_world(0);
    W->cpu.ctx_print_chain = count_chain;
    tk_init();
    make_events();
    TkThread th[5] = {{0}};                             // (created before the close: a thread handle must not take the freed slot)
    for (int i = 0; i < 5; i++) CHECK(tk_create(&th[i], body_wait, 44, -1) != 0);
    CHECK_EQ(svc(0x16, hs[0], 0, 0, 0), 0);            // close one: every wait on the set is now invalid
    for (int i = 0; i < 4; i++) {
        th[i].n = 0;
        CHECK_EQ(svc(0x09, th[i].handle, 0, 0, 0), 0);
        CHECK(tk_wait_done(&th[i], 2000));
        CHECK_EQ(th[i].result, NXRT_R_INVALID_HANDLE);
    }
    int c = atomic_load(&chains);
    CHECKF(c >= 1 && c <= 3, "chains %d", c);          // (earlier cases in this process may have used some of the 3)
    th[4].n = 0;
    CHECK_EQ(svc(0x09, th[4].handle, 0, 0, 0), 0);
    CHECK(tk_wait_done(&th[4], 2000));
    CHECK_EQ(atomic_load(&chains), c);                  // no more chains after the first 3
    tk_stop_all();
}

static void t_cancel(void) {
    tk_boot(0);
    make_events();
    TkThread a = {0}, b = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_wait, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_sleep_ms(30);
    CHECK_EQ(svc(0x19, a.handle, 0, 0, 0), 0);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_CANCELLED);
    // a cancel before the wait is kept for the next one
    CHECK(tk_create(&b, body_wait, 44, -1) != 0);
    b.n = (uint64_t)-1;
    CHECK_EQ(svc(0x19, b.handle, 0, 0, 0), 0);
    CHECK_EQ(svc(0x09, b.handle, 0, 0, 0), 0);
    CHECK(tk_wait_done(&b, 2000));
    CHECK_EQ(b.result, NXRT_R_CANCELLED);
    tk_stop_all();
}

// A host thread signals (a timer thread of an audio or display service): the lock is inside the call.
static NxrtEvent *hev;
static void *host_signaller(void *arg) { (void)arg; usleep(30000); nxrt_event_signal(hev); return NULL; }
static void t_host_event(void) {
    tk_boot(0);
    make_events();
    uint32_t r;
    hev = nxrt_event_create(NULL, &r);
    hs[0] = r;
    TkThread a = {0};
    a.n = 3000000000ull;
    tk_start(&a, body_wait, 44, -1);
    pthread_t th;
    pthread_create(&th, NULL, host_signaller, NULL);
    CHECK(tk_wait_done(&a, 3000));
    CHECK_EQ(a.result, 0); CHECK_EQ(a.n, 0);
    pthread_join(th, NULL);
    nxrt_event_release(hev);
    tk_stop_all();
}

// Review F3 (11-21): a handle closed during the wait, its number then taken by a new object. The waiter keeps the
// object it named (referenced at entry): a signal of that object wakes it with its index; the new object is not
// waited on in its place.
static void t_closed_during_wait(void) {
    tk_boot(0);
    make_events();
    TkThread a = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_wait, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_sleep_ms(30);
    CHECK_EQ(svc(0x16, hs[1], 0, 0, 0), 0);           // the readable handle of event 1 is closed
    CHECK_EQ(svc(0x45, 0, 0, 0, 0), 0);               // a new event: its writable handle takes the freed number
    uint32_t nw = (uint32_t)tk_x[1];
    CHECK_EQ(nw, hs[1]);
    CHECK_EQ(svc(0x11, nw, 0, 0, 0), 0);              // the new object signaled: not what the waiter named
    tk_sleep_ms(30);
    CHECK_EQ(atomic_load(&a.flag), 1);
    CHECK_EQ(svc(0x11, ev_w[1], 0, 0, 0), 0);         // the closed handle's object, through its writable handle
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, 0); CHECK_EQ(a.n, 1);
    tk_stop_all();
}

// Zero-timeout polling (back-off, waitsync.c). A loop of polls with nothing signaled is slowed down and burns little CPU;
// a signaled object is seen by the first poll at once, and any success starts the polling over at full speed.
static uint64_t thread_cpu_ns(void) { struct timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static _Atomic uint64_t zp_wall, zp_cpu, zp_first_ns, zp_quick_ns;
static _Atomic int zp_polls_done;
static void body_spin(TkThread *t) {
    uint64_t w0 = mono_ns(), c0 = thread_cpu_ns();
    for (int i = 0; i < 1000; i++) {
        uint64_t r = svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0);
        if (r != NXRT_R_TIMEOUT) { t->result = r; return; }
    }
    zp_wall = mono_ns() - w0; zp_cpu = thread_cpu_ns() - c0;
    atomic_store(&zp_polls_done, 1);
    // the event is signaled while this thread backs off: the next poll sees it, then the polls are fast again
    while (!atomic_load(&t->flag)) usleep(100);
    uint64_t t1 = mono_ns();
    t->result = svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0);
    zp_first_ns = mono_ns() - t1;
    svc(0x17, hs[0], 0, 0, 0);                         // ResetSignal
    t1 = mono_ns();
    for (int i = 0; i < 30; i++) CHECK_EQ(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0), NXRT_R_TIMEOUT);
    zp_quick_ns = mono_ns() - t1;
}
static void t_zero_timeout_poll_backoff(void) {
    tk_boot(0);
    make_events();
    TkThread a = {0};
    tk_start(&a, body_spin, 44, -1);
    CHECK(tk_wait_flag(&zp_polls_done, 1, 5000));
    CHECK(zp_wall >= 40000000ull);                     // backed off: 1000 free-running polls take microseconds
    CHECK(zp_cpu * 4 < zp_wall);                       // and the thread was mostly asleep, not spinning
    CHECK(zp_wall < 2000000000ull);                    // the back-off is capped (about 200 us a poll)
    CHECK_EQ(svc(0x11, ev_w[0], 0, 0, 0), 0);          // SignalEvent
    atomic_store(&a.flag, 1);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, 0);                             // the signaled object was returned by the first poll
    CHECK(zp_first_ns < 5000000ull);
    CHECK(zp_quick_ns < 5000000ull);                   // 30 polls after a success: no sleeping
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_zero_timeout_poll_backoff, "CONTRACTS 5 WaitSynchronization zero-timeout poll"),
    TH_CASE(t_closed_during_wait, "CONTRACTS 5 WaitSynchronization; review F3"),
    TH_CASE(t_signal_and_index, "CONTRACTS 5 WaitSynchronization"),
    TH_CASE(t_timeouts_and_errors, "CONTRACTS 5 WaitSynchronization"),
    TH_CASE(t_invalid_handle_chain, "CONTRACTS 5 WaitSynchronization"),
    TH_CASE(t_cancel, "CONTRACTS 5 cancel"),
    TH_CASE(t_host_event, "CONTRACTS 5 events"),
};
TH_MAIN(cases)
