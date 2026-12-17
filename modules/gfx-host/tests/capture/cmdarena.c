// tests/capture/cmdarena.c: lifetimes of the host command arenas (GFXHOST_CMD_ARENA=1, cmdbuf.c). An arena is one per
// chunk of command memory the game adds; a list recorded while the game adds memory goes on in the next arena (a jump
// record), and that arena must live as long as the list does, though no list begins in it (alloc-strategy-20261125
// section 3: a world list over 3+ chunks, a SIGSEGV in prescan at submit on Turnip, a black world on x86). Built with
// AddressSanitizer (make test-cmdarena): a read of a freed arena is reported and fails the run. Cases:
//   A  a list over three chunks (memory added while recording), the buffer given a fourth: submitted, then CALLed
//      from a list recorded in that fourth chunk (a list kept and called on later frames)
//   B  a list over two chunks ended by the game recording over its start (chunk reuse) while a second list begun in
//      its continuation is still alive: the second list still runs
//   C  a list over two chunks whose command buffer is finalized before the list is submitted
//   D  a list over two chunks, its first chunk given again and a new list begun at the same handle (the old one
//      reset): the new list runs, the old chain is let go once (no double free)
// The memory is added by the "game" itself between records (the same path as its out-of-memory callback). With the
// render thread off (NXGLUE_DEBUG_FEATURE=render_thread=0) an arena let go is freed at once; with it on, once the queue is past it
// (settle(): a finish and one more AddCommandMemory, which sweeps). Exit 0 when every list ran and ASan saw nothing.
//   cmdarena [-v]
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"

// (under ASan the usual 0x2000000000 lies in its shadow memory on x86_64 and aarch64, and the fixed map fails with
// EEXIST: take an address in the sanitizer's high application range, past its x86_64 allocator space at 0x500000000000
// (4 TiB) instead; needs a 47/48-bit address space)
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CMDARENA_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(CMDARENA_ASAN)
#define HEAP_BASE_ADDR 0x600000000000ull
#else
#define HEAP_BASE_ADDR 0x2000000000ull
#endif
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
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "cmdarena: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "cmdarena: no entry point %s\n", name); exit(1); }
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

static uint64_t q, dev, pool, scratch;
static uint64_t sync_new(void) { uint64_t s = obj(); N(nvnSyncInitialize, s, dev); return s; }
static void add(uint64_t cb, uint64_t off) { N(nvnCommandBufferAddCommandMemory, cb, pool, off, U(0x1000)); }
static uint64_t chunk(void) { return palloc(0x1000, 0x1000); }
static void barriers(uint64_t cb, int n) { for (int i = 0; i < n; i++) N(nvnCommandBufferBarrier, cb, U(0x1F)); }
// (a fence the list ends with: signalled = the list ran to its end, through every jump)
static void fence(uint64_t cb, uint64_t s) { N(nvnCommandBufferFenceSync, cb, s, s, U(0)); }
static void submit1(uint64_t h) {
    uint64_t a = galloc(8, 8);
    *(uint64_t *)P(a) = h;
    N(nvnQueueSubmitCommands, q, U(1), a);
}
static void call1(uint64_t cb, uint64_t h) {
    uint64_t a = galloc(8, 8);
    *(uint64_t *)P(a) = h;
    N(nvnCommandBufferCallCommands, cb, U(1), a);
}
// the queue past everything so far, then one more AddCommandMemory: arenas let go until now are freed
static void settle(void) {
    N(nvnQueueFinish, q);
    add(scratch, chunk());
}
static int bad;
static void ran(const char *what, uint64_t s) {
    N(nvnQueueFinish, q);
    uint64_t r = N(nvnSyncWait, s, U(0));
    if (verbose) fprintf(stderr, "cmdarena: %s: sync wait %llu\n", what, (unsigned long long)r);
    if (r > 1) { fprintf(stderr, "FAIL: %s: the list's last fence not signalled (wait %llu)\n", what, (unsigned long long)r); bad = 1; }
    else fprintf(stderr, "ok: %s\n", what);
}
static uint64_t cbuf(void) { uint64_t cb = obj(); N(nvnCommandBufferInitialize, cb, dev); return cb; }

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "cmdarena: device\n"); exit(1); }
    uint64_t qb = obj();
    q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj();
    pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    scratch = cbuf();
    add(scratch, chunk());

    // A: one list over three chunks, then a fourth chunk; submitted, then called from a list in the fourth chunk
    uint64_t cb = cbuf(), sA = sync_new(), sA2 = sync_new();
    add(cb, chunk());
    N(nvnCommandBufferBeginRecording, cb);
    barriers(cb, 8);
    add(cb, chunk());   // (recording: the list goes on in the second arena)
    barriers(cb, 8);
    add(cb, chunk());   // (the second arena is let go here: no list begins in it)
    barriers(cb, 8), fence(cb, sA);
    uint64_t LA = N(nvnCommandBufferEndRecording, cb);
    add(cb, chunk());   // (and the third)
    settle();
    submit1(LA);
    ran("A: a list over three chunks, submitted after the buffer's next memory", sA);
    N(nvnCommandBufferBeginRecording, cb);
    call1(cb, LA), fence(cb, sA2);
    uint64_t MA = N(nvnCommandBufferEndRecording, cb);
    add(cb, chunk());
    settle();
    submit1(MA);
    ran("A: the same list called from a later list", sA2);

    // B: a list over two chunks ended by recording over its start; a list begun in its continuation still runs
    uint64_t cbB = cbuf(), b1 = chunk(), sB = sync_new(), sB2 = sync_new();
    add(cbB, b1);
    N(nvnCommandBufferBeginRecording, cbB);
    barriers(cbB, 8);
    add(cbB, chunk());
    barriers(cbB, 8);
    N(nvnCommandBufferEndRecording, cbB);
    N(nvnCommandBufferBeginRecording, cbB);   // LB2: begun in the continuation
    barriers(cbB, 4), fence(cbB, sB);
    uint64_t LB2 = N(nvnCommandBufferEndRecording, cbB);
    add(cbB, b1);   // (the first chunk again: the next records count over LB1's start, LB1 ends)
    N(nvnCommandBufferBeginRecording, cbB);
    barriers(cbB, 4), fence(cbB, sB2);
    uint64_t LB3 = N(nvnCommandBufferEndRecording, cbB);
    add(cbB, chunk());
    settle();
    submit1(LB2);
    ran("B: a list begun in a continuation, after the list that went on there ended", sB);
    submit1(LB3);
    ran("B: the list recorded over the reused chunk", sB2);

    // C: a list over two chunks, its command buffer finalized before the submit
    uint64_t cbC = cbuf(), sC = sync_new();
    add(cbC, chunk());
    N(nvnCommandBufferBeginRecording, cbC);
    barriers(cbC, 8);
    add(cbC, chunk());
    barriers(cbC, 8), fence(cbC, sC);
    uint64_t LC = N(nvnCommandBufferEndRecording, cbC);
    N(nvnCommandBufferFinalize, cbC);
    settle();
    submit1(LC);
    ran("C: a list over two chunks, its command buffer finalized first", sC);

    // D: a list over two chunks; its first chunk given again and a new list begun at the same handle
    uint64_t cbD = cbuf(), d1 = chunk(), sD = sync_new();
    add(cbD, d1);
    N(nvnCommandBufferBeginRecording, cbD);
    barriers(cbD, 8);
    add(cbD, chunk());
    barriers(cbD, 8);
    uint64_t LD = N(nvnCommandBufferEndRecording, cbD);
    add(cbD, d1);
    N(nvnCommandBufferBeginRecording, cbD);
    barriers(cbD, 4), fence(cbD, sD);
    uint64_t LD2 = N(nvnCommandBufferEndRecording, cbD);
    if (LD2 != LD) { fprintf(stderr, "FAIL: D: the new list did not begin at the old handle\n"); bad = 1; }
    add(cbD, chunk());
    settle();
    settle();
    submit1(LD2);
    ran("D: a new list at a reset list's handle", sD);

    if (!bad) fprintf(stderr, "ok: cmdarena: every list over several chunks ran\n");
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
    if (p != P(HEAP_BASE_ADDR)) { perror("cmdarena: heap"); return 1; }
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
