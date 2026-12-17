// tests/capture/vmnmx.c: VMNMX (translate.c emit_vmnmx) against a C reference of its semantics, on the GPU. A
// synthetic "game" in redatom.c's form (an identity-mapped guest heap, NVN calls by name on a thread of its own,
// hand-encoded Maxwell), no game data. One 1x1x1 compute program runs NCASE cases. Each case loads A, B and C with
// MOV32I, runs one VMNMX and stores D with STG into a bound storage buffer.
// The encodings are an SDK 20 game's two (VMNMX.S32.S32.MX.MAX: max of three, signed), then pseudo-random ones over
// every field: selects (U8 B0-B3, U16 H0-H1, U32, signed forms), register or immediate B, D sign, SAT, MX, and the
// eight second ops. Operands are drawn from edge values and random words.
// Reference (vmnmx_ref): the selects make integers (byte / half / word, zero- or sign-extended; an immediate is
// sign-extended when B's sign bit is set); min or max of the two compared as integers; SAT clamps to INT32_MAX
// (signed D) or 0 (unsigned D); then the second op with C (ACC add; MIN / MAX signed if D is signed; MRG_16H /
// MRG_16L / MRG_8B0 / MRG_8B2 put the low 16 / 8 bits into C's half / byte; 7: none).
//   vmnmx [-v]   exit 0: every case equals the reference
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "mx.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (64ull << 20)
#define NCASE 320

extern volatile int null_port_quit;
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "vmnmx: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "vmnmx: no entry point %s\n", name); exit(1); }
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

static uint64_t pmem, poff;
static uint64_t palloc(uint64_t n, uint64_t align) {
    poff = (poff + align - 1) & ~(align - 1);
    poff += n;
    return poff - n;
}
static uint64_t obj(void) { return galloc(0x200, 64); }

static uint64_t bitsof(uint64_t w, int lo, int n) { return (w >> lo) & ((1ull << n) - 1); }
static int64_t vsel(uint32_t r, int sel) {
    int k = sel & 7;
    bool s = sel & 8;
    if (k <= 3) return s ? (int64_t)(int8_t)(r >> (8 * k)) : (int64_t)((r >> (8 * k)) & 0xff);
    if (k <= 5) return s ? (int64_t)(int16_t)(r >> (16 * (k - 4))) : (int64_t)((r >> (16 * (k - 4))) & 0xffff);
    return s ? (int64_t)(int32_t)r : (int64_t)r;
}
static uint32_t vmnmx_ref(uint64_t w, uint32_t ra, uint32_t rb, uint32_t rc) {
    int asel = (int)(bitsof(w, 36, 3) | bitsof(w, 48, 1) << 3), bsel = (int)(bitsof(w, 28, 3) | bitsof(w, 49, 1) << 3);
    bool bvid = bitsof(w, 50, 1), dsgn = bitsof(w, 54, 1), sat = bitsof(w, 55, 1), mx = bitsof(w, 56, 1);
    int vop = (int)bitsof(w, 51, 3);
    int64_t A = vsel(ra, asel), B;
    if (bvid) B = vsel(rb, bsel);
    else B = bitsof(w, 49, 1) ? (int64_t)(int16_t)bitsof(w, 20, 16) : (int64_t)bitsof(w, 20, 16);
    int64_t r = mx ? (A > B ? A : B) : (A < B ? A : B);
    if (sat && dsgn && r > 0x7fffffffll) r = 0x7fffffffll;
    if (sat && !dsgn && r < 0) r = 0;
    uint32_t v = (uint32_t)r;
    switch (vop) {
    case 0: return (rc & 0xffffu) | (v << 16);
    case 1: return (rc & 0xffff0000u) | (v & 0xffffu);
    case 2: return (rc & 0xffffff00u) | (v & 0xffu);
    case 3: return (rc & 0xff00ffffu) | ((v & 0xffu) << 16);
    case 4: return v + rc;
    case 5: return dsgn ? (uint32_t)((int32_t)v < (int32_t)rc ? (int32_t)v : (int32_t)rc) : (v < rc ? v : rc);
    case 6: return dsgn ? (uint32_t)((int32_t)v > (int32_t)rc ? (int32_t)v : (int32_t)rc) : (v > rc ? v : rc);
    default: return v;
    }
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)rng; }
static uint32_t operand(void) {
    static const uint32_t edge[] = {0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffffu,
                                    0x80000000u, 0xffffffffu, 0xfffffffeu, 0x80808080u, 0x7f7f7f7fu, 0x00ff00ffu, 0xff00ff00u};
    uint32_t k = rnd() % 3;
    return k ? edge[rnd() % (sizeof edge / sizeof edge[0])] : rnd();
}
// registers: A R1, B R2, C R3, D R4 (the encoding's own register fields are replaced)
static uint64_t with_regs(uint64_t w) {
    w &= ~0xffull & ~(0xffull << 8) & ~(0xffull << 39);
    w |= 4 | 1ull << 8 | 3ull << 39;
    if (bitsof(w, 50, 1)) w = (w & ~(0xffull << 20)) | 2ull << 20;
    return w;
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "vmnmx: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    pmem = galloc(pool_size, 0x1000);
    uint64_t pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);

    static uint64_t enc[NCASE];
    static uint32_t in[NCASE][3], want[NCASE];
    enc[0] = 0x3b7707e061172a0full, enc[1] = 0x3b770fe061071e10ull;  // (the game's: VMNMX.S32.S32.MX.MAX)
    for (int k = 2; k < NCASE; k++) {
        uint64_t w = 0x3a00000000000000ull | MX_PT;
        w |= (uint64_t)(rnd() & 0x1ff) << 48;  // A / B signs, register B, second op, D sign, SAT, MX
        w |= (uint64_t)(rnd() % 7) << 36;       // A select (7: as 6)
        if (bitsof(w, 50, 1)) w |= (uint64_t)(rnd() % 7) << 28;
        else w |= (uint64_t)(rnd() & 0xffff) << 20;
        enc[k] = w;
    }
    static uint64_t ins[NCASE * 5 + 4];
    int n = 0;
    uint64_t out = pmem + palloc(NCASE * 4, 256);
    memset(P(out), 0xcd, NCASE * 4);
    ins[n++] = mx_mov32i(8, (uint32_t)out), ins[n++] = mx_mov32i(9, (uint32_t)(out >> 32));
    for (int k = 0; k < NCASE; k++) {
        for (int j = 0; j < 3; j++) in[k][j] = operand();
        enc[k] = with_regs(enc[k]);
        want[k] = vmnmx_ref(enc[k], in[k][0], in[k][1], in[k][2]);
        ins[n++] = mx_mov32i(1, in[k][0]), ins[n++] = mx_mov32i(2, in[k][1]), ins[n++] = mx_mov32i(3, in[k][2]);
        ins[n++] = enc[k];
        ins[n++] = mx_stg32(4, 8, 4 * k);
    }
    ins[n++] = mx_exit();
    uint64_t cs = pmem + palloc(0x10000, 0x100), cctl = galloc(0x800, 16);
    uint32_t cs_n = mx_compute_blob(P(cs), ins, n);
    *(uint32_t *)P(cctl + 0x700) = cs_n, *(uint32_t *)P(cctl + 0x6FC) = 0;
    uint32_t *local = P(cctl + 0x748);
    local[0] = local[1] = local[2] = 1;
    uint64_t csd = galloc(16, 16);
    ((uint64_t *)P(csd))[0] = cs, ((uint64_t *)P(csd))[1] = cctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(1), csd);

    uint64_t cb = obj(), handles = galloc(8, 8);
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferBindProgram, cb, prog, U(0x20));
    N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), out, U(NCASE * 4));
    N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    const uint32_t *got = P(out);
    int bad = 0;
    for (int k = 0; k < NCASE; k++)
        if (got[k] != want[k] || verbose > 1) {
            if (got[k] != want[k]) bad++;
            if (bad <= 20 || verbose > 1)
                fprintf(stderr, "%s: case %d %016llx a %08x b %08x c %08x: %08x, want %08x\n", got[k] == want[k] ? "vmnmx" : "FAIL", k,
                        (unsigned long long)enc[k], in[k][0], in[k][1], in[k][2], got[k], want[k]);
        }
    if (!bad) fprintf(stderr, "ok: vmnmx: %d cases equal the reference\n", NCASE);
    else fprintf(stderr, "FAIL: vmnmx: %d of %d cases differ\n", bad, NCASE);
    result = bad != 0;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-v")) verbose++;
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("vmnmx: heap"); return 1; }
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
