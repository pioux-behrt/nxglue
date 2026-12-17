// Shared helpers of the core/rt tests: boot a test world, run C functions as guest threads, call SVCs.
// SPDX-License-Identifier: MIT
#pragma once
#include "th.h"   // (first: it sets _GNU_SOURCE)
#include <stdatomic.h>
#include <unistd.h>
#include "nxglue_rt.h"
#include "nxglue_rt_testing.h"

#define W (&nxrt_tw)
#define PSEUDO 0xFFFF8000u
#define WAITERS 0x40000000u

__attribute__((unused)) static void tk_boot(uint32_t flags) {
    CHECK(nxrt_test_world(flags));
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
}
// (knobs or profile changes between the two halves)
__attribute__((unused)) static void tk_world(uint32_t flags) { CHECK(nxrt_test_world(flags)); }
__attribute__((unused)) static void tk_init(void) { CHECK_EQ(nxrt_init(&W->config), NXRT_OK); }

static __thread uint64_t tk_x[8];
__attribute__((unused)) static uint64_t svc(uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) { return nxrt_test_svc(tk_x, imm, a0, a1, a2, a3, 0, 0); }
__attribute__((unused)) static uint64_t svc6(uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    return nxrt_test_svc(tk_x, imm, a0, a1, a2, a3, a4, a5);
}
__attribute__((unused)) static uint64_t tk_ms(void) { return nxrt_test_real_ns() / 1000000; }
__attribute__((unused)) static void tk_sleep_ms(unsigned ms) { usleep(ms * 1000); }
#define G(off) ((uint64_t)(uintptr_t)W->base + (off))          // a guest address in the window
#define SCRATCH 0x7000000u                                     // window offset of free memory for test words
__attribute__((unused)) static uint32_t *tk_word(unsigned i) { return (uint32_t *)(uintptr_t)G(SCRATCH + 64 * i); }
__attribute__((unused)) static uint64_t tk_addr(unsigned i) { return G(SCRATCH + 64 * i); }

// A guest thread running fn(arg). done is set when fn returned (the kernel marks the thread finished just after).
typedef struct TkThread {
    void (*fn)(struct TkThread *self);
    void *arg;
    uint64_t n;                // a number for fn
    uint32_t handle;           // the guest handle (also the thread's mutex tag)
    _Atomic int done, flag;
    uint64_t result, tls;
} TkThread;
__attribute__((unused)) static void tk_entry(NxrtTestCtx *c) {
    TkThread *t = (TkThread *)(uintptr_t)c->x[0];
    t->tls = c->tls;
    t->fn(t);
    atomic_store(&t->done, 1);
}
__attribute__((unused)) static uint32_t tk_create(TkThread *t, void (*fn)(TkThread *), int prio, int core) {
    void (*e)(NxrtTestCtx *) = tk_entry;
    uint64_t entry;
    memcpy(&entry, &e, sizeof entry);
    t->fn = fn;
    atomic_store(&t->done, 0);
    uint64_t r = svc6(0x08, 0, entry, (uint64_t)(uintptr_t)t, G(0x6000000 + 0x10000), (uint64_t)prio, (uint64_t)(int64_t)core);
    if (r) return 0;
    t->handle = (uint32_t)tk_x[1];
    return t->handle;
}
__attribute__((unused)) static void tk_start(TkThread *t, void (*fn)(TkThread *), int prio, int core) {
    CHECK(tk_create(t, fn, prio, core) != 0);
    CHECK_EQ(svc(0x09, t->handle, 0, 0, 0), 0);
}
__attribute__((unused)) static bool tk_wait_done(TkThread *t, unsigned ms) {
    for (uint64_t end = tk_ms() + ms; !atomic_load(&t->done);) {
        if (tk_ms() > end) return false;
        usleep(200);
    }
    return true;
}
__attribute__((unused)) static bool tk_wait_flag(_Atomic int *f, int want, unsigned ms) {
    for (uint64_t end = tk_ms() + ms; atomic_load(f) != want;) {
        if (tk_ms() > end) return false;
        usleep(200);
    }
    return true;
}
__attribute__((unused)) static NxrtStats tk_stats(void) {
    NxrtStats s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    nxrt_stats(&s);
    return s;
}
// every guest thread ended and joined (the test's own teardown; also what a reboot does)
__attribute__((unused)) static void tk_stop_all(void) { CHECK(nxrt_stop_threads(NULL)); }
__attribute__((unused)) static bool tk_wait_live(uint64_t want, unsigned ms) {
    for (uint64_t end = tk_ms() + ms; tk_stats().threads_live != want;) {
        if (tk_ms() > end) return false;
        usleep(500);
    }
    return true;
}
