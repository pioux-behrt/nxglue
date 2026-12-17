// tests/capture/syncchain.c: the fences a submitted list signals are found through its sync chain (cmdbuf.c rec: the
// list's CMD_FENCE_SYNC / CMD_CALL records chained at record time, rqueue.c prescan; cache-audit-20261125 fix 2), not by
// walking every record. The synthetic "game" of bindless.c (no draws) records lists with fences, calls, copied lists
// (CopyCommands: a copied list's first record and sync records come along), a list that runs out of its command memory
// with no callback (an overflow chunk; with GFXHOST_CMD_ARENA=1 host arena blocks), a list with neither, a list recorded
// twice at the same handle, and fences across a submit of several lists. syncchain.sh runs it with
// GFXHOST_PRESCAN_CHECK=1 (rqueue.c: every submit also walked, FATAL when the two differ). Pass: every sync that a
// submitted list's fence (directly, through a call or a copy) names is signalled after nvnQueueFinish.
// (FenceSync records keep the call's arguments; rqueue.c / exec.c take the sync from the record's x[1], the third
// argument: the fixture passes the sync there too.)
//   syncchain [-v]   exit 0 as above
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (64ull << 20)

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "syncchain: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "syncchain: no entry point %s\n", name); exit(1); }
    uint64_t x[31] = {0};
    static __thread uint8_t v[8 * 16];
    memset(v, 0, sizeof v);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .inst = inst};
    f(&a);
    return x[0];
}
#define N(name, ...) nvn(#name, NARGS(__VA_ARGS__), __VA_ARGS__)
#define NARGS(...) NARGS_(__VA_ARGS__, 8, 7, 6, 5, 4, 3, 2, 1)
#define NARGS_(a, b, c, d, e, f, g, h, n, ...) n
#define U(v) ((uint64_t)(v))

static uint64_t poff;
static uint64_t palloc(uint64_t n, uint64_t align) {
    poff = (poff + align - 1) & ~(align - 1);
    poff += n;
    return poff - n;
}
static uint64_t obj(void) { return galloc(0x200, 64); }

static uint64_t q, dev;
static uint64_t sync_new(void) { uint64_t s = obj(); N(nvnSyncInitialize, s, dev); return s; }
#define FENCE(cb, s) N(nvnCommandBufferFenceSync, cb, s, s, U(0))
static uint64_t calls(uint64_t cb, int copy, int n, ...) {
    uint64_t h = galloc(8 * (uint64_t)n, 8);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) ((uint64_t *)P(h))[i] = va_arg(ap, uint64_t);
    va_end(ap);
    if (copy) N(nvnCommandBufferCopyCommands, cb, U(n), h);
    else N(nvnCommandBufferCallCommands, cb, U(n), h);
    return h;
}
static void submit(int n, ...) {
    uint64_t h = galloc(8 * (uint64_t)n, 8);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) ((uint64_t *)P(h))[i] = va_arg(ap, uint64_t);
    va_end(ap);
    N(nvnQueueSubmitCommands, q, U(n), h);
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "syncchain: device\n"); exit(1); }
    uint64_t qb = obj();
    q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);

    enum { NS = 12 };
    uint64_t s[NS];
    for (int i = 0; i < NS; i++) s[i] = sync_new();
    uint64_t cb = obj(), small = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    N(nvnCommandBufferInitialize, small, dev);
    N(nvnCommandBufferAddCommandMemory, small, pool, palloc(0x1000, 0x1000), U(0x800));   // (no callback: overflows)

    N(nvnCommandBufferBeginRecording, cb);   // L1: two fences
    FENCE(cb, s[0]), N(nvnCommandBufferBarrier, cb, U(0x1F)), FENCE(cb, s[1]);
    uint64_t L1 = N(nvnCommandBufferEndRecording, cb);
    N(nvnCommandBufferBeginRecording, cb);   // L2: calls L1, a fence
    calls(cb, 0, 1, L1), FENCE(cb, s[2]);
    uint64_t L2 = N(nvnCommandBufferEndRecording, cb);
    N(nvnCommandBufferBeginRecording, cb);   // L3: a copy of L1 (its fences come along), a fence, calls L2 and L1
    calls(cb, 1, 1, L1), FENCE(cb, s[3]), calls(cb, 0, 2, L2, L1);
    uint64_t L3 = N(nvnCommandBufferEndRecording, cb);
    N(nvnCommandBufferBeginRecording, cb);   // L4: neither
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    uint64_t L4 = N(nvnCommandBufferEndRecording, cb);
    N(nvnCommandBufferBeginRecording, small);   // L5: past its memory (a jump), a copy of L3 after it
    FENCE(small, s[4]);
    for (int i = 0; i < 200; i++) N(nvnCommandBufferBarrier, small, U(0x1F));
    FENCE(small, s[5]), calls(small, 1, 1, L3), FENCE(small, s[6]);
    uint64_t L5 = N(nvnCommandBufferEndRecording, small);
    N(nvnCommandBufferBeginRecording, cb);   // L6: calls L5 and L4
    calls(cb, 0, 2, L5, L4), FENCE(cb, s[7]);
    uint64_t L6 = N(nvnCommandBufferEndRecording, cb);
    submit(1, L1), submit(1, L2), submit(1, L3), submit(1, L4), submit(1, L5), submit(1, L6);
    submit(3, L6, L4, L2);
    N(nvnQueueFinish, q);
    int bad = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t r = N(nvnSyncWait, s[i], U(0));
        if (verbose) fprintf(stderr, "syncchain: sync %d wait %llu\n", i, (unsigned long long)r);
        if (r > 1) { fprintf(stderr, "FAIL: sync %d not signalled after the finish (wait %llu)\n", i, (unsigned long long)r); bad = 1; }
    }
    // the same command memory recorded again (the next free place, where an older list with fences ended): its chain
    // has only its own fence (GFXHOST_PRESCAN_CHECK compares it with the walk). A never-fenced sync has no sequence
    // number, which nvnSyncWait reads as signalled (main and this branch alike): s[8] is not checked.
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferBarrier, cb, U(0x1F)), FENCE(cb, s[9]);
    uint64_t L7 = N(nvnCommandBufferEndRecording, cb);
    submit(2, L7, L1);
    N(nvnQueueFinish, q);
    if (N(nvnSyncWait, s[9], U(0)) > 1) { fprintf(stderr, "FAIL: sync 9 not signalled\n"); bad = 1; }
    if (!bad) fprintf(stderr, "ok: syncchain: every fenced sync signalled, through calls, copies and an overflowed list\n");
    result = bad;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }   // (as bindless.c: keeps the verdict)
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("syncchain: heap"); return 1; }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size, .terminate = terminate};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = HEAP_BASE_ADDR,
                            .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = p};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    pthread_t t;
    pthread_create(&t, NULL, game, NULL);
    null_port_run();
    pthread_join(t, NULL);
    return result;
}
