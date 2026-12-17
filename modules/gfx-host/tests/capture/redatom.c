// tests/capture/redatom.c: RED / ATOM, global memory atomics from a fragment shader (translate.c emit_gatomic). A
// synthetic "game" in bindless.c's form (an identity-mapped guest heap, NVN calls by name on a thread of its own,
// hand-encoded Maxwell), no game data. One full-target draw, T x T fragments, each doing on five heap words:
//   word 0 (0)     RED.E.ADD 1           -> T * T, every fragment counted once
//   word 1 (3)     RED.E.MAX.U32 7       -> 7
//   word 2 (5)     RED.E.MIN.S32 -3      -> 0xfffffffd (-3: compared as int)
//   word 3 (5)     RED.E.MIN.U32 -3      -> 5 (0xfffffffd unsigned is the larger: the signed / unsigned control)
//   word 4 (100)   ATOM.E.ADD 1          -> 100 + T * T
// (initial values in brackets). The ACNH / SMM2 programs' pattern is a warp-aggregated count (VOTE, POPC, a leader's
// RED.ADD); this is the plain form of the same atomics.
//   redatom [-v]            exit 0: the five words as above
//   redatom --copies [-v]   with NXGLUE_DEBUG_TEST=no_host_import=1 (gmem copies): the translation fails by name
//                           ("red: graphics stage with gmem copies"; tests/capture/redatom.sh checks the log), the
//                           words stay as they were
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
#define T 16  // the target's size

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, copies, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "redatom: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "redatom: no entry point %s\n", name); exit(1); }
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

// RED.E.op.size [Ra + imm20], Rb (0xebf8.., Ryujinx InstRed): Rb 0-7, Ra 8-15, size 20-22 (0 U32, 1 S32), op 23-25
// (0 ADD, 1 MIN, 2 MAX), imm20 28-47, .E 48
static uint64_t mx_red(int op, int sz, int a, int b, uint32_t imm) {
    return 0xebf8000000000000ull | 1ull << 48 | (uint64_t)imm << 28 | (uint64_t)op << 23 | (uint64_t)sz << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)b;
}
// ATOM.E.op.size Rd, [Ra + imm20], Rb (0xed.., Ryujinx InstAtom): Rd 0-7, Ra 8-15, Rb 20-27, imm20 28-47, .E 48,
// size 49-51, op 52-55
static uint64_t mx_atom(int op, int sz, int d, int a, int b, uint32_t imm) {
    return 0xed00000000000000ull | (uint64_t)op << 52 | (uint64_t)sz << 49 | 1ull << 48 | (uint64_t)imm << 28 | (uint64_t)b << 20 | MX_PT |
           (uint64_t)a << 8 | (uint64_t)d;
}

static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "redatom: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);

    // the five words, in the heap (not a pool): the shader reaches them by address
    static const uint32_t init[5] = {0, 3, 5, 5, 100};
    uint64_t words = galloc(64, 64);
    memcpy(P(words), init, sizeof init);

    // shaders: emit-vs-fullscreen; the fragment shader does the five atomics (R8:R9 = the words' address)
    uint64_t fs_i[] = {mx_mov32i(8, (uint32_t)words), mx_mov32i(9, (uint32_t)(words >> 32)), mx_mov32i(10, 1),
                       mx_red(0, 0, 8, 10, 0), mx_mov32i(11, 7), mx_red(2, 0, 8, 11, 4), mx_mov32i(12, 0xfffffffdu),
                       mx_red(1, 1, 8, 12, 8), mx_red(1, 0, 8, 12, 12), mx_atom(0, 0, 13, 8, 10, 16), mx_exit()};
    int fs_n_i = (int)(sizeof fs_i / sizeof fs_i[0]);
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_vs_fullscreen(P(vs)), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, fs_n_i, 0xF);
    uint64_t vctl = galloc(0x800, 16), fctl = galloc(0x800, 16);
    *(uint32_t *)P(vctl + 0x700) = vs_n, *(uint32_t *)P(vctl + 0x6FC) = 0;
    *(uint32_t *)P(fctl + 0x700) = fs_n, *(uint32_t *)P(fctl + 0x6FC) = 0;
    uint64_t sd = galloc(32, 16);
    ((uint64_t *)P(sd))[0] = vs, ((uint64_t *)P(sd))[1] = vctl, ((uint64_t *)P(sd))[2] = fs, ((uint64_t *)P(sd))[3] = fctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(2), sd);

    uint64_t rt = texture(dev, pool, T, T);
    uint64_t attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), handles = galloc(8, 8), clear = galloc(16, 16);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);
    float *cc = P(clear);
    cc[0] = cc[1] = cc[2] = 0.25f, cc[3] = 1;

    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferBindProgram, cb, prog, U(3));
    N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
    N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
    *(uint64_t *)P(rtp) = rt;
    N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
    N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
    N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
    N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
    N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    const uint32_t *got = P(words);
    const uint32_t want[5] = {T * T, 7, 0xfffffffdu, 5, 100 + T * T};
    const uint32_t *exp = copies ? init : want;
    static const char *const what[5] = {"RED.ADD count", "RED.MAX.U32", "RED.MIN.S32", "RED.MIN.U32 (unsigned control)", "ATOM.ADD"};
    int bad = 0;
    for (int k = 0; k < 5; k++) {
        if (verbose) fprintf(stderr, "redatom: word %d %08x (want %08x: %s)\n", k, got[k], exp[k], what[k]);
        if (got[k] != exp[k]) { fprintf(stderr, "FAIL: word %d (%s) %08x, want %08x\n", k, what[k], got[k], exp[k]); bad = 1; }
    }
    if (!bad) fprintf(stderr, copies ? "ok: redatom: with gmem copies the words are untouched\n"
                                     : "ok: redatom: count, max, signed and unsigned min, atom add\n");
    result = bad;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
// (the verdict as the exit status on any C library: the default terminate keeps exit()'s status on glibc only)
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "--copies")) copies = 1;
    }
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("redatom: heap"); return 1; }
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
