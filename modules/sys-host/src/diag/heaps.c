// src/diag/heaps.c: the game heaps (engine limits; include/syshost_diag.h, CONTRACTS 4.19). Until 11-22 every port
// kept this as runtime/hle/heaps.c. The game carves its memory into SDK heaps of fixed sizes: nn::mem::StandardAllocator
// (general), nn::lmem unit heaps (fixed-size blocks: object pools) and frame heaps. A heap that runs out returns NULL
// and the game crashes further on (a port's stress test: ~450 actors around the player -> a null weak_ptr). These
// wrappers run the SDK's own body (the host's call_orig), log heap creation (LOG_HEAPS) and every allocation that
// fails (once per caller), and can grow unit heaps (UNIT_HEAP_SCALE): a recomp has memory to spare.
// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L   // (posix_memalign under -std=c11)
#include <pthread.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "diag_internal.h"

// ---- profile values (read once; syshost_diag_init / syshost_diag__test_reload read them again)
static pthread_mutex_t g_vals_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_vals_read;
static int g_scale = 4;
static long long g_cap_mb;
static int g_log;

static bool truthy(const char *v) {   // (the ports' ENV(...) test: set and not empty = on)
    return v && *v;
}
static void vals_read_locked(void) {
    const char *v = syshost__diag_setting("UNIT_HEAP_SCALE");
    g_scale = v ? atoi(v) : 4;
    if (g_scale < 1) g_scale = 1;
    v = syshost__diag_setting("STDALLOC_CAP_MB");
    g_cap_mb = v ? atoll(v) : 0;
    if (g_cap_mb < 0) g_cap_mb = 0;
    g_log = truthy(syshost__diag_setting("LOG_HEAPS"));
    g_vals_read = true;
}
static void vals(int *scale, long long *cap_mb, int *log) {
    pthread_mutex_lock(&g_vals_lock);
    if (!g_vals_read) vals_read_locked();
    if (scale) *scale = g_scale;
    if (cap_mb) *cap_mb = g_cap_mb;
    if (log) *log = g_log;
    pthread_mutex_unlock(&g_vals_lock);
}
void syshost__heaps_reload(void) {
    pthread_mutex_lock(&g_vals_lock);
    g_vals_read = false;
    pthread_mutex_unlock(&g_vals_lock);
}

// ---- one line per failing caller
static pthread_mutex_t g_fail_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_seen[64];
static int g_nseen;
static void fail_once(const char *what, uint64_t lr, uint64_t size) {
    pthread_mutex_lock(&g_fail_lock);
    for (int i = 0; i < g_nseen; i++)
        if (g_seen[i] == lr) { pthread_mutex_unlock(&g_fail_lock); return; }
    if (g_nseen < 64) g_seen[g_nseen++] = lr;
    pthread_mutex_unlock(&g_fail_lock);
    syshost__diag_log("[heaps] %s FAILED (size %#llx) from lr %llx\n", what, (unsigned long long)size, (unsigned long long)lr);
}

// ---- unit heaps: every unit heap gets UNIT_HEAP_SCALE times the units in a buffer of ours (the game's own buffer
// stays unused); freed again in DestroyUnitHeap and at reset. Host memory: the runtimes map the guest 1:1 (A64).
typedef struct { uint64_t head; void *mem; } UnitBuf;
static UnitBuf g_unit[256];
static pthread_mutex_t g_unit_lock = PTHREAD_MUTEX_INITIALIZER;

static void *buf_alloc(uint64_t n) {
#ifdef _WIN32
    return _aligned_malloc((size_t)n, 0x1000);
#else
    void *m = NULL;
    return posix_memalign(&m, 0x1000, (size_t)n) == 0 ? m : NULL;
#endif
}
static void buf_free(void *m) {
#ifdef _WIN32
    _aligned_free(m);
#else
    free(m);
#endif
}

void syshost_heaps_reset(void) {
    pthread_mutex_lock(&g_unit_lock);
    for (int i = 0; i < 256; i++)
        if (g_unit[i].mem) { buf_free(g_unit[i].mem); g_unit[i].mem = NULL; g_unit[i].head = 0; }
    pthread_mutex_unlock(&g_unit_lock);
    pthread_mutex_lock(&g_fail_lock);
    g_nseen = 0;
    pthread_mutex_unlock(&g_fail_lock);
}

void syshost_heaps_values(SyshostHeapsValues *out) {
    if (!out || out->size < sizeof(uint32_t)) return;
    SyshostHeapsValues t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    long long cap;
    vals(&t.unit_heap_scale, &cap, &t.log_heaps);
    t.stdalloc_cap_mb = cap;
    pthread_mutex_lock(&g_unit_lock);
    for (int i = 0; i < 256; i++) t.unit_buffers += g_unit[i].mem != NULL;
    pthread_mutex_unlock(&g_unit_lock);
    size_t n = out->size < sizeof t ? out->size : sizeof t;
    memcpy(out, &t, n);
    out->size = (uint32_t)n;
}

// the SDK's own body (no library lock is held here)
static void orig(const SyshostDiagCall *c, uint32_t entry) {
    if (syshost__diag_h.call_orig) { syshost__diag_h.call_orig(syshost__diag_h.ctx, c, entry); return; }
    static int said;
    if (!said++) syshost__diag_log("[heaps] no SDK body to call (syshost_diag_init without call_orig): allocations fail\n");
    c->x[0] = 0;
}

// StandardAllocator::Initialize(addr, size[, bool]): a null-address request bigger than STDALLOC_CAP_MB is cut to
// it (the room the runtime's alias region has; a game fact re-implemented from nxnative's description, seedds, MIT).
static void std_cap(const SyshostDiagCall *c, uint64_t lr, long long cap_mb, int log) {
    uint64_t *x = c->x;
    uint64_t cap = (uint64_t)cap_mb << 20;
    if (log && cap)
        syshost__diag_log("[heaps] standard allocator init: addr %#llx size %#llx (bool %llu) from lr %llx\n",
                          (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)(x[3] & 0xff),
                          (unsigned long long)lr);
    if (x[1] || !cap || x[2] <= cap) return;
    syshost__diag_log("[heaps] standard allocator: null address, %#llx bytes asked, %#llx given (stdalloc_cap_mb %lld) from lr %llx\n",
                      (unsigned long long)x[2], (unsigned long long)cap, cap_mb, (unsigned long long)lr);
    x[2] = cap;
}

void syshost_heaps_entry(uint32_t entry, const SyshostDiagCall *c) {
    if (!c || !c->x || entry >= SYSHOST_HEAPS_N_ENTRIES) return;
    uint64_t *x = c->x;
    uint64_t lr = x[30];
    int scale, log;
    long long cap_mb;
    vals(&scale, &cap_mb, &log);
    switch (entry) {
    case SYSHOST_HEAPS_CREATE_UNIT: {   // CreateUnitHeap(void *addr, size_t size, size_t unit, int align, int opt, HeapHead *head)
        uint64_t size = x[1], unit = x[2], head = x[5];
        void *mem = NULL;
        if (scale > 1 && unit) {
            uint64_t big = size * (uint64_t)scale;
            if ((mem = buf_alloc(big))) {
                memset(mem, 0, (size_t)big);
                x[0] = (uint64_t)(uintptr_t)mem;
                x[1] = big;
            }
        }
        orig(c, entry);
        if (mem) {
            pthread_mutex_lock(&g_unit_lock);
            int i = 0;
            for (; i < 256; i++)
                if (!g_unit[i].mem) { g_unit[i].head = x[0] ? x[0] : head; g_unit[i].mem = mem; break; }
            pthread_mutex_unlock(&g_unit_lock);
            if (i == 256) syshost__diag_log("[heaps] more than 256 scaled unit heaps: buffer %p not tracked\n", mem);
        }
        if (log)
            syshost__diag_log("[heaps] unit heap %#llx bytes, unit %#llx (%llu units, x%d) from lr %llx -> %llx\n",
                              (unsigned long long)size, (unsigned long long)unit,
                              unit ? (unsigned long long)(size / unit) : 0ull, mem ? scale : 1, (unsigned long long)lr,
                              (unsigned long long)x[0]);
        return;
    }
    case SYSHOST_HEAPS_DESTROY_UNIT: {
        uint64_t head = x[0];
        orig(c, entry);
        void *m = NULL;
        pthread_mutex_lock(&g_unit_lock);
        for (int i = 0; i < 256; i++)
            if (g_unit[i].mem && g_unit[i].head == head) { m = g_unit[i].mem; g_unit[i].mem = NULL; g_unit[i].head = 0; break; }
        pthread_mutex_unlock(&g_unit_lock);
        if (m) buf_free(m);
        return;
    }
    case SYSHOST_HEAPS_ALLOC_UNIT: {
        uint64_t head = x[0];
        orig(c, entry);
        if (!x[0]) fail_once("unit heap allocation", lr, head);
        return;
    }
    case SYSHOST_HEAPS_CREATE_FRAME: {   // CreateFrameHeap(void *addr, size_t size, int opt)
        uint64_t size = x[1];
        orig(c, entry);
        if (log) syshost__diag_log("[heaps] frame heap %#llx bytes from lr %llx\n", (unsigned long long)size, (unsigned long long)lr);
        return;
    }
    case SYSHOST_HEAPS_ALLOC_FRAME: {
        uint64_t size = x[1];
        orig(c, entry);
        if (!x[0]) fail_once("frame heap allocation", lr, size);
        return;
    }
    case SYSHOST_HEAPS_STD_INIT:
    case SYSHOST_HEAPS_STD_INIT_B: {   // StandardAllocator::Initialize(this, void *addr, size_t size[, bool])
        std_cap(c, lr, cap_mb, log);
        uint64_t size = x[2];
        orig(c, entry);
        if (log)
            syshost__diag_log("[heaps] standard allocator %#llx bytes%s from lr %llx\n", (unsigned long long)size,
                              entry == SYSHOST_HEAPS_STD_INIT_B ? " (b)" : "", (unsigned long long)lr);
        return;
    }
    case SYSHOST_HEAPS_STD_ALLOC:
    case SYSHOST_HEAPS_STD_ALLOC_A: {
        uint64_t size = x[1];
        orig(c, entry);
        if (!x[0] && size)
            fail_once(entry == SYSHOST_HEAPS_STD_ALLOC_A ? "standard allocation (aligned)" : "standard allocation", lr, size);
        return;
    }
    default: return;
    }
}
