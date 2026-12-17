// tests/capture/stencil.c: stencil sampling of depth / stencil textures (NVN DepthStencilMode STENCIL: the runtime's
// stencil_slots, the ShaderKey stencil mask, the translator's usampler slots, textures.c's stencil-aspect views and
// stencil sampler). A synthetic "game" in msfetch.c's form (an identity-mapped guest heap, NVN calls by name on a thread
// of its own, hand-encoded Maxwell), no game data. Two D24S8 textures are cleared: A to depth 0.5 / stencil 0x5A, B
// (its builder in stencil mode) to depth 0.25 / stencil 0x33. Fragment programs read texel (8, 8) of the texture bound
// at fragment binding 0 into an R32UI target (the register's bits), one submission per case:
//   1 TLDS (texel fetch), A, no view            -> the depth, 0.5 as float bits
//   2 TLDS, A through a view in stencil mode    -> 0x5A
//   3 TEXS (filtered sample), A, the same view  -> 0x5A (a nearest sampler: the game's is linear)
//   4 TLDS, B (stencil mode from its builder)   -> 0x33
//   5 TLDS, A, no view, again                   -> the depth (the program's plain variant again)
// Run with NXGLUE_DEBUG_FEATURE=stencil_sample=0 (the switch off) it expects the depth in every case. No heap stores, so it runs
// on drivers without host import too (boards).
//   stencil [-v] [--off]     exit 0: all cases as expected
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
#define T 16  // the targets' and the textures' size

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, result = 1;
static float fv0;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "stencil: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "stencil: no entry point %s\n", name); exit(1); }
    uint64_t x[31] = {0};
    static __thread uint8_t v[8 * 16];
    memset(v, 0, sizeof v);
    memcpy(v, &fv0, 4);  // (v0: the float argument of the calls that take one, ClearDepthStencil's depth)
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

// TLDS Rd, RZ, Ra, Rb, tex, .LZ 2D (info 2, f32 results, R only): x Ra, y Rb; 0xda.. (mask 0xf6..), Rd2 28-35, tex 36-48,
// msel 50-52 (0 with Rd2 RZ: R), info 53-56
static uint64_t mx_tlds_2d(int d0, int a, int b, int tex) {
    return 0xda00000000000000ull | 2ull << 53 | 0ull << 50 | (uint64_t)tex << 36 | MX_RZ << 28 | (uint64_t)b << 20 | MX_PT |
           (uint64_t)a << 8 | (uint64_t)d0;
}

// a 2D texture of an NVN format; ds_mode: the builder's depth / stencil mode (0 depth, 1 stencil)
static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h, uint32_t fmt, uint32_t ds_mode) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(fmt));
    if (ds_mode) N(nvnTextureBuilderSetDepthStencilMode, tb, U(ds_mode));
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static uint64_t program(uint64_t dev, uint64_t pmem, const uint64_t *fs_i, int n) {
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_vs_fullscreen(P(vs)), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, n, 0xF);
    uint64_t vctl = galloc(0x800, 16), fctl = galloc(0x800, 16);
    *(uint32_t *)P(vctl + 0x700) = vs_n, *(uint32_t *)P(vctl + 0x6FC) = 0;
    *(uint32_t *)P(fctl + 0x700) = fs_n, *(uint32_t *)P(fctl + 0x6FC) = 0;
    uint64_t sd = galloc(32, 16);
    ((uint64_t *)P(sd))[0] = vs, ((uint64_t *)P(sd))[1] = vctl, ((uint64_t *)P(sd))[2] = fs, ((uint64_t *)P(sd))[3] = fctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(2), sd);
    return prog;
}

static uint64_t dev, q, pool, pmem, va, tpool, spool, attrs, streams, rtp, region, handles, rt, out;

// one submission: clear the R32UI target, draw prog with handle h at fragment texture binding 0, copy the target out;
// the centre word
static uint32_t run(uint64_t prog, uint64_t h) {
    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x10000, 0x1000), U(0x10000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferSetTexturePool, cb, tpool);
    N(nvnCommandBufferSetSamplerPool, cb, spool);
    *(uint64_t *)P(rtp) = rt;
    N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
    N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
    N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
    uint64_t zero = galloc(16, 16);
    memset(P(zero), 0, 16);
    N(nvnCommandBufferClearColor, cb, U(0), zero, U(0xF));
    N(nvnCommandBufferBindProgram, cb, prog, U(3));
    N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
    N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
    N(nvnCommandBufferBindTexture, cb, U(1), U(0), h);  // fragment stage, texture 0
    N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    N(nvnCommandBufferCopyTextureToBuffer, cb, rt, U(0), region, va + out, U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);
    return ((uint32_t *)P(pmem + out))[(T / 2) * T + T / 2];
}

// clear a depth / stencil texture alone (no colour target)
static void clear_ds(uint64_t t, float depth, uint32_t stencil) {
    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x10000, 0x1000), U(0x10000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferSetRenderTargets, cb, U(0), U(0), U(0), t, U(0));
    N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
    N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
    fv0 = depth;
    N(nvnCommandBufferClearDepthStencil, cb, U(1), U(stencil), U(0xFF));
    fv0 = 0;
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);
}

static int off;

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "stencil: device\n"); exit(1); }
    uint64_t qb = obj();
    q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    pmem = galloc(pool_size, 0x1000);
    uint64_t pb = obj();
    pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    va = N(nvnMemoryPoolGetBufferAddress, pool);

    // fetch: texel (R4, R5) = (8, 8); sample: (R4, R5) = (0.5, 0.5) through the bound sampler (linear)
    uint64_t fetch_i[] = {mx_mov32i(4, T / 2), mx_mov32i(5, T / 2), mx_tlds_2d(0, 4, 5, 8), mx_exit()};
    uint64_t sample_i[] = {mx_mov32i(4, 0x3f000000u), mx_mov32i(5, 0x3f000000u), mx_texs_2d(0, MX_RZ, 4, 5, 8), mx_exit()};
    uint64_t pfetch = program(dev, pmem, fetch_i, 4), psample = program(dev, pmem, sample_i, 4);

    uint64_t a = texture(dev, pool, T, T, 0x35, 0), b = texture(dev, pool, T, T, 0x35, 1);
    rt = texture(dev, pool, T, T, 0x0B, 0);  // R32UI: the shader's register bits
    out = palloc(T * T * 4, 256);
    region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = T, rg[4] = T, rg[5] = 1;
    tpool = obj(), spool = obj();
    uint64_t sb = obj(), view = galloc(16, 16);
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    N(nvnTextureViewSetDefaults, view);
    N(nvnTextureViewSetDepthStencilMode, view, U(1));
    N(nvnTexturePoolRegisterTexture, tpool, U(300), a, U(0));
    N(nvnTexturePoolRegisterTexture, tpool, U(301), a, view);
    N(nvnTexturePoolRegisterTexture, tpool, U(302), b, U(0));
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);
    N(nvnSamplerBuilderSetMinMagFilter, sb, U(1), U(1));  // linear: the stencil slot's sampler has to be nearest
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(300), sb);
    uint64_t h[3];
    for (int k = 0; k < 3; k++) h[k] = N(nvnDeviceGetTextureHandle, dev, U(300 + k), U(300));
    attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), handles = galloc(8, 8);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);

    clear_ds(a, 0.5f, 0x5A);
    clear_ds(b, 0.25f, 0x33);
    struct { const char *what; uint64_t prog; int h; uint32_t want; float depth; } cs[] = {
        {"fetch, no view", pfetch, 0, 0, 0.5f},
        {"fetch, stencil view", pfetch, 1, 0x5A, 0.5f},
        {"sample, stencil view", psample, 1, 0x5A, 0.5f},
        {"fetch, stencil-mode texture", pfetch, 2, 0x33, 0.25f},
        {"fetch, no view (again)", pfetch, 0, 0, 0.5f},
    };
    int bad = 0;
    for (int k = 0; k < 5; k++) {
        uint32_t got = run(cs[k].prog, h[cs[k].h]);
        float gf;
        memcpy(&gf, &got, 4);
        bool depth_want = off || !cs[k].want;
        bool ok = depth_want ? gf > cs[k].depth - 1e-3f && gf < cs[k].depth + 1e-3f : got == cs[k].want;
        if (verbose || !ok)
            fprintf(stderr, "%s: case %d (%s): %#x (%g), want %s %#x\n", ok ? "stencil" : "FAIL", k + 1, cs[k].what, got, gf,
                    depth_want ? "the depth" : "stencil", depth_want ? 0 : cs[k].want);
        bad |= !ok;
    }
    if (!bad) fprintf(stderr, off ? "ok: stencil: switch off, every case read the depth\n" : "ok: stencil: depth, stencil views, sampled stencil, stencil-mode texture, depth again\n");
    result = bad;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
// exit() runs the core's quick-exit handler (vulkan/device.c), which ends the process through host->terminate: the
// default there is _Exit(0), so main's return value was lost. This keeps the verdict as the exit status.
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) verbose |= !strcmp(argv[i], "-v"), off |= !strcmp(argv[i], "--off");
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("stencil: heap"); return 1; }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size,
                     .terminate = terminate};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = HEAP_BASE_ADDR,
                            .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = p};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    pthread_t t;
    pthread_create(&t, NULL, game, NULL);
    null_port_run();
    pthread_join(t, NULL);
    return result;
}
