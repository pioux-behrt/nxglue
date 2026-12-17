// tests/capture/bindless.c: bindless textures at draw record (exec.c shader_texture_handle). A synthetic "game" in
// synth.c's form (an identity-mapped guest heap, NVN calls by name on a thread of its own, hand-encoded Maxwell),
// no game data. Its fragment shader takes its texture handle from uniform buffer 0 (MOV R6, c[3][0x10]; TEX.B R0,
// R4, R6: the translator's ShaderTexture.bindless) and samples the texture's centre. One command buffer draws three
// times, each into a target of its own; between the draws nvnCommandBufferUpdateUniformBuffer rewrites the handle
// word. Expected, after the copies out:
//   target 0: red     (the handle the CPU wrote before recording: texture 300)
//   target 1: green   (the inline update before draw 2: texture 301; a handle read at record time would give red)
//   target 2: no texture at the handle (an inline update to pool id 450, never registered): the dummy texture, the
//             draw made all the same; tests/capture/bindless.sh checks the log line ("[vk] bindless texture: no
//             texture at the handle")
//   bindless [-v]     exit 0: the three targets as expected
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
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "bindless: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "bindless: no entry point %s\n", name); exit(1); }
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

// MOV Rd, c[s][off] (0x4c98.., mask 0xfff8): d 0-7, offset / 4 at 20-33, slot 34-38, lane mask 39-42
static uint64_t mx_movc(int d, int s, uint32_t off) {
    return 0x4c98000000000000ull | 0xFull << 39 | (uint64_t)s << 34 | (uint64_t)(off / 4) << 20 | MX_PT | (uint64_t)d;
}
// TEX.B Rd, Ra, Rb, 2D, .LZ, rgba (0xdeb8.., mask 0xfff8): handle Rb, coordinates Ra, Ra + 1; dim 28-30 (2: 2D),
// mask 31-34, lod mode 37-39 (1: LZ)
static uint64_t mx_texb_2d_lz(int d, int a, int b) {
    return 0xdeb8000000000000ull | 1ull << 37 | 0xFull << 31 | 2ull << 28 | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}

static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h, uint32_t flags) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(flags));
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
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "bindless: device\n"); exit(1); }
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

    // shaders: emit-vs-fullscreen; the fragment shader samples (0.5, 0.5) of the texture whose handle is c[3][0x10]
    uint64_t fs_i[] = {mx_mov32i(4, 0x3f000000u), mx_mov32i(5, 0x3f000000u), mx_movc(6, 3, 0x10), mx_texb_2d_lz(0, 4, 6), mx_exit()};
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

    // two textures, solid red and solid green, ids 300 and 301 in the pools (one sampler, id 300)
    uint64_t tex[2], texels = galloc(T * T * 4, 16), region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = T, rg[4] = T, rg[5] = 1;
    for (int k = 0; k < 2; k++) {
        tex[k] = texture(dev, pool, T, T, 0);
        for (int i = 0; i < T * T; i++) ((uint32_t *)P(texels))[i] = k ? 0xff00ff00u : 0xff0000ffu;  // (ABGR: green, red)
        N(nvnTextureWriteTexels, tex[k], U(0), region, texels);
    }
    uint64_t tpool = obj(), spool = obj(), sb = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    N(nvnTexturePoolRegisterTexture, tpool, U(300), tex[0], U(0));
    N(nvnTexturePoolRegisterTexture, tpool, U(301), tex[1], U(0));
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(300), sb);
    uint32_t h[3] = {(uint32_t)N(nvnDeviceGetTextureHandle, dev, U(300), U(300)), (uint32_t)N(nvnDeviceGetTextureHandle, dev, U(301), U(300)),
                     (uint32_t)N(nvnDeviceGetTextureHandle, dev, U(450), U(300))};

    // uniform buffer 0 (fragment): the handle word at 0x10, the CPU's before recording; the updates' data
    uint64_t ubo_off = palloc(256, 256), ubo = va + ubo_off;
    *(uint32_t *)P(pmem + ubo_off + 0x10) = h[0];
    uint64_t upd = galloc(16, 16);
    ((uint32_t *)P(upd))[0] = h[1], ((uint32_t *)P(upd))[1] = h[2];

    uint64_t rt[3], out[3];
    for (int k = 0; k < 3; k++) rt[k] = texture(dev, pool, T, T, 0), out[k] = palloc(T * T * 4, 256);
    uint64_t attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), handles = galloc(8, 8), clear = galloc(16, 16);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);
    float *cc = P(clear);
    cc[0] = cc[1] = cc[2] = 0.25f, cc[3] = 1;

    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferSetTexturePool, cb, tpool);
    N(nvnCommandBufferSetSamplerPool, cb, spool);
    N(nvnCommandBufferBindProgram, cb, prog, U(3));
    N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
    N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
    N(nvnCommandBufferBindUniformBuffer, cb, U(1), U(0), ubo, U(256));  // fragment stage, uniform buffer 0 = c[3]
    for (int k = 0; k < 3; k++) {
        if (k) N(nvnCommandBufferUpdateUniformBuffer, cb, ubo, U(256), U(0x10), U(4), upd + 4 * (k - 1));
        *(uint64_t *)P(rtp) = rt[k];
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
    }
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < 3; k++) N(nvnCommandBufferCopyTextureToBuffer, cb, rt[k], U(0), region, va + out[k], U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    static const char *const want_name[3] = {"red (the CPU's handle)", "green (the inline update)", "the dummy texture"};
    uint32_t px[3];
    int bad = 0;
    for (int k = 0; k < 3; k++) {
        px[k] = ((uint32_t *)P(pmem + out[k]))[(T / 2) * T + T / 2];
        if (verbose) fprintf(stderr, "bindless: target %d centre %08x (want %s)\n", k, px[k], want_name[k]);
    }
    if (px[0] != 0xff0000ffu) { fprintf(stderr, "FAIL: target 0 %08x, want red ff0000ff\n", px[0]); bad = 1; }
    if (px[1] != 0xff00ff00u) { fprintf(stderr, "FAIL: target 1 %08x, want green ff00ff00 (the inline update before draw 2)\n", px[1]); bad = 1; }
    if (px[2] == 0xff0000ffu || px[2] == 0xff00ff00u || px[2] == 0xff404040u) {
        fprintf(stderr, "FAIL: target 2 %08x: want the dummy texture (not red, green or the clear)\n", px[2]); bad = 1;
    }
    if (!bad) fprintf(stderr, "ok: bindless: red, then green after the inline update, then the dummy texture\n");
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
    if (p != P(HEAP_BASE_ADDR)) { perror("bindless: heap"); return 1; }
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
