// tests/capture/texrefs.c: a finalized texture's texture pool slots (objects.c pool_entries_forget) are found through
// the slots the texture keeps (slot_ref: cache-audit-20261125 fix 1), not by scanning every slot of every pool. The
// synthetic "game" of bindless.c (an identity-mapped guest heap, NVN calls by name, no game data, no draws) registers
// textures into several pools and slots, overwrites and re-registers slots, overflows the per-texture list, uses a
// pool past the 64 the registry holds, and ends a kept texture by making another over its memory. Each texture has
// its own size; texrefs.sh checks objects.c's "finalized while in N texture pool slot(s)" line of each against the
// count here, and runs with NXGLUE_DEBUG_TEST=texref_check=1 (objects.c: FATAL when a slot still names an ended texture).
//   A 16x16  tp0:10, tp0:11, tp1:20, tp2:30, then tp2:30 <- B                    -> 3
//   B 24x24  tp0:12 (then tp0:12 <- C), tp2:30                                   -> 1
//   C 32x32  tp0:12                                                              -> 1
//   D 40x40  tp0:100-102, tp1:100-102 (6: more than the texture's list holds)    -> 6
//   E 48x48  pool 65 (not in the registry: never emptied, as before), tp0:200    -> 1
//   F 56x56  tp0:300 twice, tp1:300 then tp1:300 <- nothing                      -> 1
//   G 64x64  tp0:400, tp2:400; finalized (kept for its slots, NXGLUE_DEBUG_FEATURE=tex_slot_keep default), H made over its memory
//                                                                               -> 2
//   texrefs [-v]   exit 0 when every call went through (the counts are texrefs.sh's)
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
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "texrefs: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "texrefs: no entry point %s\n", name); exit(1); }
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

static uint64_t dev, pool;
static uint64_t texture_at(int w, uint64_t *off) {   // (*off: its storage offset; ~0: a new one)
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(w));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    if (*off == ~0ull) *off = palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000);
    N(nvnTextureBuilderSetStorage, tb, pool, *off);
    N(nvnTextureInitialize, t, tb);
    return t;
}
static uint64_t texture(int w) { uint64_t off = ~0ull; return texture_at(w, &off); }
static uint64_t tpool(int n) {
    uint64_t p = obj();
    N(nvnTexturePoolInitialize, p, pool, palloc((uint64_t)n * 32, 32), U(n));
    return p;
}
#define REG(p, id, t) N(nvnTexturePoolRegisterTexture, p, U(id), t, U(0))

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "texrefs: device\n"); exit(1); }
    const uint64_t pool_size = 8ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj();
    pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);

    uint64_t tp[65];
    for (int i = 0; i < 65; i++) tp[i] = tpool(i < 3 ? 512 : 4);   // (tp[64]: past the registry's 64)
    uint64_t A = texture(16), B = texture(24), C = texture(32), D = texture(40), E = texture(48), F = texture(56);
    uint64_t goff = ~0ull, G = texture_at(64, &goff);
    REG(tp[0], 10, A), REG(tp[0], 11, A), REG(tp[1], 20, A), REG(tp[2], 30, A);
    REG(tp[0], 12, B), REG(tp[2], 30, B), REG(tp[0], 12, C);
    for (int i = 0; i < 3; i++) REG(tp[0], 100 + i, D), REG(tp[1], 100 + i, D);
    REG(tp[64], 1, E), REG(tp[0], 200, E);
    REG(tp[0], 300, F), REG(tp[0], 300, F), REG(tp[1], 300, F), REG(tp[1], 300, U(0));
    REG(tp[0], 400, G), REG(tp[2], 400, G);
    N(nvnTextureFinalize, A), N(nvnTextureFinalize, B), N(nvnTextureFinalize, C), N(nvnTextureFinalize, D);
    N(nvnTextureFinalize, E), N(nvnTextureFinalize, F), N(nvnTextureFinalize, G);
    uint64_t H = texture_at(64, &goff);   // (over G's memory: a kept G ends here)
    (void)H;
    if (verbose) fprintf(stderr, "texrefs: done\n");
    fprintf(stderr, "ok: texrefs: every call went through\n");
    result = 0;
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
    if (p != P(HEAP_BASE_ADDR)) { perror("texrefs: heap"); return 1; }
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
