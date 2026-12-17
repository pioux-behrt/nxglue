// tests/capture/msfetch.c: multisample texel fetches (TLDS info 6: the translator's TEXTYPE_2D_MS, GLSL sampler2DMS;
// textures.c vk_view's multisample view and its 4-sample dummy). A synthetic "game" in synth.c's form (an
// identity-mapped guest heap, NVN calls by name on a thread of its own, hand-encoded Maxwell), no game data: a
// 4-sample texture is cleared to red, then two draws fetch sample 0 of its centre texel into a one-sample target each.
// Expected, after the copies out:
//   target 0: red (texture 0 is the multisample texture)
//   target 1: 0 (texture 0 is a one-sample green texture, which a sampler2DMS can't read: the multisample dummy)
//   msfetch [-v]     exit 0: both targets as expected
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

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "msfetch: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "msfetch: no entry point %s\n", name); exit(1); }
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

// TLDS Rd, Rd2, Ra, Rb, tex, .LZ multisample (info 6, f32 results, all four components): x Ra, y Ra + 1, the
// sample Rb (Ryujinx TldsTarget.Texture2DLodZeroMultisample); 0xda.. (mask 0xf6..), Rd2 28-35, tex 36-48, msel 50-52,
// info 53-56
static uint64_t mx_tlds_ms(int d0, int d1, int a, int b, int tex) {
    return 0xda00000000000000ull | 6ull << 53 | 4ull << 50 | (uint64_t)tex << 36 | (uint64_t)d1 << 28 | (uint64_t)b << 20 | MX_PT |
           (uint64_t)a << 8 | (uint64_t)d0;
}

// a 2D RGBA8 texture; samples > 1: a 2D multisample one (NVN target 5)
static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h, int samples) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    if (samples > 1) N(nvnTextureBuilderSetTarget, tb, U(5)), N(nvnTextureBuilderSetSamples, tb, U(samples));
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
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "msfetch: device\n"); exit(1); }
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
    uint64_t va = N(nvnMemoryPoolGetBufferAddress, pool);

    // shaders: emit-vs-fullscreen; the fragment shader fetches sample R6 = 0 of texel (R4, R5) = (8, 8) of texture 8, the
    // handle at c[2][0x20]: the texture bound at fragment binding 0
    uint64_t fs_i[] = {mx_mov32i(4, T / 2), mx_mov32i(5, T / 2), mx_mov32i(6, 0), mx_tlds_ms(0, 2, 4, 6, 8), mx_exit()};
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_vs_fullscreen(P(vs)), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, 5, 0xF);
    uint64_t vctl = galloc(0x800, 16), fctl = galloc(0x800, 16);
    *(uint32_t *)P(vctl + 0x700) = vs_n, *(uint32_t *)P(vctl + 0x6FC) = 0;
    *(uint32_t *)P(fctl + 0x700) = fs_n, *(uint32_t *)P(fctl + 0x6FC) = 0;
    uint64_t sd = galloc(32, 16);
    ((uint64_t *)P(sd))[0] = vs, ((uint64_t *)P(sd))[1] = vctl, ((uint64_t *)P(sd))[2] = fs, ((uint64_t *)P(sd))[3] = fctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(2), sd);

    // texture 300: 4 samples, cleared to red below; texture 301: one sample, written green (a sampler2DMS slot must
    // not read it: the multisample dummy instead)
    uint64_t ms = texture(dev, pool, T, T, 4), one = texture(dev, pool, T, T, 1), texels = galloc(T * T * 4, 16), region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = T, rg[4] = T, rg[5] = 1;
    for (int i = 0; i < T * T; i++) ((uint32_t *)P(texels))[i] = 0xff00ff00u;  // (ABGR: green)
    N(nvnTextureWriteTexels, one, U(0), region, texels);
    uint64_t tpool = obj(), spool = obj(), sb = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    N(nvnTexturePoolRegisterTexture, tpool, U(300), ms, U(0));
    N(nvnTexturePoolRegisterTexture, tpool, U(301), one, U(0));
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(300), sb);
    uint64_t h[2] = {N(nvnDeviceGetTextureHandle, dev, U(300), U(300)), N(nvnDeviceGetTextureHandle, dev, U(301), U(300))};

    uint64_t rt[2], out[2];
    for (int k = 0; k < 2; k++) rt[k] = texture(dev, pool, T, T, 1), out[k] = palloc(T * T * 4, 256);
    uint64_t attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), handles = galloc(8, 8), red = galloc(16, 16),
             grey = galloc(16, 16);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);
    float *cr = P(red), *cg = P(grey);
    cr[0] = 1, cr[1] = cr[2] = 0, cr[3] = 1;
    cg[0] = cg[1] = cg[2] = 0.25f, cg[3] = 1;

    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferSetTexturePool, cb, tpool);
    N(nvnCommandBufferSetSamplerPool, cb, spool);
    *(uint64_t *)P(rtp) = ms;  // the multisample texture: every sample red
    N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
    N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
    N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
    N(nvnCommandBufferClearColor, cb, U(0), red, U(0xF));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    N(nvnCommandBufferBindProgram, cb, prog, U(3));
    N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
    N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
    for (int k = 0; k < 2; k++) {
        N(nvnCommandBufferBindTexture, cb, U(1), U(0), h[k]);  // fragment stage, texture 0
        *(uint64_t *)P(rtp) = rt[k];
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferClearColor, cb, U(0), grey, U(0xF));
        N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
    }
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < 2; k++) N(nvnCommandBufferCopyTextureToBuffer, cb, rt[k], U(0), region, va + out[k], U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    uint32_t px[2];
    int bad = 0;
    for (int k = 0; k < 2; k++) {
        px[k] = ((uint32_t *)P(pmem + out[k]))[(T / 2) * T + T / 2];
        if (verbose) fprintf(stderr, "msfetch: target %d centre %08x\n", k, px[k]);
    }
    if (px[0] != 0xff0000ffu) { fprintf(stderr, "FAIL: target 0 %08x, want red ff0000ff (sample 0 of the multisample texture)\n", px[0]); bad = 1; }
    if (px[1] != 0u) {
        fprintf(stderr, "FAIL: target 1 %08x: want 0, the multisample dummy (a one-sample texture in a sampler2DMS slot)\n", px[1]); bad = 1;
    }
    if (!bad) fprintf(stderr, "ok: msfetch: sample 0 of the multisample texture, then the multisample dummy for a one-sample one\n");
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
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("msfetch: heap"); return 1; }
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
