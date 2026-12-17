// tests/capture/bookkeep.c: the texture bookkeeping microbench and the allocation trap (R0, GFXHOST_ALLOC_TRAP;
// research/optimization-rereview-20261125.md 2b.2, 2b.6). pooltex.c's synthetic "game" (an identity-mapped guest heap,
// NVN calls by name, no game data):
//   - 4 texture pools of 8192 slots; BG long-lived textures registered across them (the slots a destroy used to scan)
//   - each frame: K textures made at the same pool offsets as the frame before (a render-target chain), each
//     registered into a slot (the previous frame's texture there ends: kept for its slot until then), cleared as a
//     render target (its image and a view), one command buffer submitted and finished, then every one finalized
//   - per texture: the time of initialize + register + finalize (ns; the median of the measured frames' means). The
//     ends run inside those calls (render thread off): pool slots emptied, views dropped, the backend freed.
//   - the allocation trap: malloc / calloc / realloc / free interposed here (test only), counted from frame WARM on,
//     by caller: this executable (the library is linked in statically) or a shared object (the Vulkan driver, libc).
//     operator new comes through libstdc++, so it counts as shared (a known gap).
// usage: bookkeep [-v] [frames] [K]   (default 200 measured frames after WARM 30, K 64)
// GFXHOST_ALLOC_TRAP=report (default): print the counts and the top callers, exit 0 when the bench ran;
//   fail[:N]: exit 1 when this executable allocates more than N times per measured frame (default 0)
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (256ull << 20)
#define T 64        // the frame textures' size
#define NPOOL 4
#define NSLOT 8192
#define BG 1024
#define WARM 30
#define KMAX 256
#define FMAX 2000

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

// ---- the allocation trap
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void __libc_free(void *);
static volatile int trap_on;
#define CALLERS 8192
static struct { void *ra; unsigned long n[4]; } callers[CALLERS];   // n: malloc, calloc, realloc, free
static volatile int callers_lock;
static unsigned long callers_lost;
static void note(void *ra, int kind) {
    while (__atomic_test_and_set(&callers_lock, __ATOMIC_ACQUIRE)) {}
    unsigned h = (unsigned)(((uintptr_t)ra * 0x9E3779B97F4A7C15ull) >> 51) & (CALLERS - 1);
    for (int p = 0; p < 64; p++, h = (h + 1) & (CALLERS - 1))
        if (callers[h].ra == ra || !callers[h].ra) { callers[h].ra = ra, callers[h].n[kind]++; goto done; }
    callers_lost++;
done:
    __atomic_clear(&callers_lock, __ATOMIC_RELEASE);
}
void *malloc(size_t n) { if (trap_on) note(__builtin_return_address(0), 0); return __libc_malloc(n); }
void *calloc(size_t a, size_t b) { if (trap_on) note(__builtin_return_address(0), 1); return __libc_calloc(a, b); }
void *realloc(void *p, size_t n) { if (trap_on) note(__builtin_return_address(0), 2); return __libc_realloc(p, n); }
void free(void *p) { if (trap_on && p) note(__builtin_return_address(0), 3); __libc_free(p); }

// ---- the guest side (as pooltex.c)
static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, result = 1, frames = 200, K = 64;
static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "bookkeep: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))
static GfxhostProc procs[64];
static const char *proc_names[64];
static GfxhostProc proc(const char *name) {   // (cached: no lookup cost in the timed calls)
    for (int i = 0; i < 64; i++) {
        if (proc_names[i] == name) return procs[i];
        if (!proc_names[i]) {
            procs[i] = gfxhost_proc(inst, name), proc_names[i] = name;
            if (!procs[i]) { fprintf(stderr, "bookkeep: no entry point %s\n", name); exit(1); }
            return procs[i];
        }
    }
    fprintf(stderr, "bookkeep: too many entry points\n");
    exit(1);
}
static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = proc(name);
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
static uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec; }
static int cmp_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }

static uint64_t per_frame[FMAX];   // mean ns per texture cycle (initialize + register + finalize), per measured frame

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "bookkeep: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 64ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    uint64_t tpool[NPOOL];
    for (int p = 0; p < NPOOL; p++) tpool[p] = obj(), N(nvnTexturePoolInitialize, tpool[p], pool, palloc(NSLOT * 32, 32), U(NSLOT));
    uint64_t tb = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetSize2D, tb, U(16), U(16));
    uint64_t bg_size = N(nvnTextureBuilderGetStorageSize, tb);
    for (int i = 0; i < BG; i++) {   // (long-lived, registered: what a scan of every slot walks past)
        uint64_t t = obj();
        N(nvnTextureBuilderSetStorage, tb, pool, palloc(bg_size, 0x200));
        N(nvnTextureInitialize, t, tb);
        N(nvnTexturePoolRegisterTexture, tpool[i % NPOOL], U(NSLOT / 2 + i / NPOOL), t, U(0));
    }
    N(nvnTextureBuilderSetSize2D, tb, U(T), U(T));
    uint64_t sz = N(nvnTextureBuilderGetStorageSize, tb), store[KMAX], tex[KMAX];
    for (int k = 0; k < K; k++) store[k] = palloc(sz, 0x1000), tex[k] = obj();
    uint64_t rtp = galloc(8, 8), clear = galloc(16, 16), handles = galloc(8, 8), cb = obj();
    float *cc = P(clear);
    cc[0] = cc[1] = cc[2] = 0.25f, cc[3] = 1;
    uint64_t cmem = palloc(0x100000, 0x1000);
    N(nvnCommandBufferInitialize, cb, dev);
    int total = WARM + frames;
    for (int f = 0; f < total; f++) {
        if (f == WARM) __atomic_store_n(&trap_on, 1, __ATOMIC_RELEASE);
        uint64_t t_nvn = 0, t0 = now_ns();
        for (int k = 0; k < K; k++) {
            N(nvnTextureBuilderSetStorage, tb, pool, store[k]);
            N(nvnTextureInitialize, tex[k], tb);
            N(nvnTexturePoolRegisterTexture, tpool[k % NPOOL], U(k / NPOOL), tex[k], U(0));
        }
        t_nvn += now_ns() - t0;
        N(nvnCommandBufferAddCommandMemory, cb, pool, cmem, U(0x100000));
        N(nvnCommandBufferBeginRecording, cb);
        for (int k = 0; k < K; k++) {
            *(uint64_t *)P(rtp) = tex[k];
            N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
            N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
            N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
            N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        }
        *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
        N(nvnQueueSubmitCommands, q, U(1), handles);
        N(nvnQueueFinish, q);
        t0 = now_ns();
        for (int k = 0; k < K; k++) N(nvnTextureFinalize, tex[k]);
        t_nvn += now_ns() - t0;
        if (f >= WARM) per_frame[f - WARM] = t_nvn / (uint64_t)K;
    }
    __atomic_store_n(&trap_on, 0, __ATOMIC_RELEASE);
    qsort(per_frame, (size_t)frames, sizeof *per_frame, cmp_u64);
    fprintf(stderr, "bookkeep: %d frames x %d textures (%d pools x %d slots, %d long-lived): cycle (init + register + finalize) "
                    "median %llu ns, p10 %llu ns, p90 %llu ns per texture\n", frames, K, NPOOL, NSLOT, BG,
            (unsigned long long)per_frame[frames / 2], (unsigned long long)per_frame[frames / 10], (unsigned long long)per_frame[frames * 9 / 10]);
    result = 0;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

typedef struct { void *ra; unsigned long n; } Top;
static int cmp_top(const void *a, const void *b) { unsigned long x = ((const Top *)a)->n, y = ((const Top *)b)->n; return x > y ? -1 : x < y; }
static int report(void) {   // (after the run: allocations here are not counted; once)
    static int done = -1;
    if (done >= 0) return done;
    done = 1;
    Dl_info me;
    if (!dladdr((void *)report, &me)) { fprintf(stderr, "alloc-trap: dladdr failed\n"); return 1; }
    unsigned long exe[4] = {0}, shr[4] = {0};
    static Top top[CALLERS];
    int ntop = 0;
    for (int i = 0; i < CALLERS; i++) {
        if (!callers[i].ra) continue;
        Dl_info d;
        bool in_exe = dladdr(callers[i].ra, &d) && d.dli_fbase == me.dli_fbase;
        for (int k = 0; k < 4; k++) (in_exe ? exe : shr)[k] += callers[i].n[k];
        unsigned long a = callers[i].n[0] + callers[i].n[1] + callers[i].n[2];
        if (in_exe && a) top[ntop].ra = callers[i].ra, top[ntop++].n = a;
    }
    double f = frames;
    fprintf(stderr, "alloc-trap: per measured frame (%d frames): this executable %.2f malloc %.2f calloc %.2f realloc %.2f free; "
                    "shared objects %.2f malloc %.2f calloc %.2f realloc %.2f free%s\n", frames, exe[0] / f, exe[1] / f, exe[2] / f,
            exe[3] / f, shr[0] / f, shr[1] / f, shr[2] / f, shr[3] / f, callers_lost ? " (some callers not tracked)" : "");
    qsort(top, (size_t)ntop, sizeof *top, cmp_top);
    for (int i = 0; i < ntop && i < 12; i++) {
        Dl_info d;
        const char *s = dladdr(top[i].ra, &d) && d.dli_sname ? d.dli_sname : "?";
        fprintf(stderr, "alloc-trap:   %8.2f / frame  %s+%#lx\n", top[i].n / f, s,
                (unsigned long)((uintptr_t)top[i].ra - (uintptr_t)(d.dli_saddr ? d.dli_saddr : top[i].ra)));
    }
    const char *mode = getenv("GFXHOST_ALLOC_TRAP");
    double per = (exe[0] + exe[1] + exe[2]) / f;
    if (mode && !strncmp(mode, "fail", 4)) {
        double lim = mode[4] == ':' ? atof(mode + 5) : 0;
        if (per > lim) { fprintf(stderr, "FAIL: alloc-trap: %.2f allocations per frame from the library, allowed %.2f\n", per, lim); return done = 1; }
        fprintf(stderr, "ok: alloc-trap: %.2f allocations per frame from the library (allowed %.2f)\n", per, lim);
    } else fprintf(stderr, "ok: alloc-trap (report only): %.2f allocations per frame from the library\n", per);
    return done = 0;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) {
    (void)hc;
    if (!result) result = report();
    fflush(stderr);
    _Exit(result);
}
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    int a = 1;
    if (a < argc && !strcmp(argv[a], "-v")) verbose = 1, a++;
    if (a < argc) frames = atoi(argv[a++]);
    if (a < argc) K = atoi(argv[a++]);
    if (frames < 10 || frames > FMAX || K < 1 || K > KMAX) { fprintf(stderr, "usage: bookkeep [-v] [frames 10..%d] [K 1..%d]\n", FMAX, KMAX); return 2; }
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("bookkeep: heap"); return 1; }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size, .terminate = terminate};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = HEAP_BASE_ADDR,
                            .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = p};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    pthread_t t;
    pthread_create(&t, NULL, game, NULL);
    null_port_run();
    pthread_join(t, NULL);
    if (!result) result = report();
    return result;
}
