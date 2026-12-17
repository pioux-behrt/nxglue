// tests/capture/pooltex.c: Tier C bindless handles through the pool set (GFXHOST_POOL_TEXTURES=1: translate.c
// pool_slot, vulkan/pool.c). bindless.c's synthetic "game" (an identity-mapped guest heap, NVN calls by name,
// hand-encoded Maxwell, no game data), with handles the translator can't trace to a uniform buffer word, so the
// fragment shaders index the pool arrays at run time. Textures (16x16, solid): id 0 blue, 300 red, 301 green, 302
// yellow, 303 white (finalized before the draws). Samplers 0, 300, 303. Five draws, a target each:
//   target 0: red     computed handle: IADD R6 = c[3][0x10] + c[3][0x14] (tic 300, tsc 300 << 20)
//   target 1: dummy   computed, tic 100000: past the texture pool, the clamp to the dummy entry
//   target 2: white   computed, tic 303: a texture finalized while registered; the main line keeps it until its slot
//                     is overwritten (objects.c [slot-fin], b1cfd0ea), so the pool lookup still reads it
//   target 3: green   predicated writer: MOV32I R6, handle 301; @P0 MOV R6, c[3][0x10] (P0 false: stays 301)
//   target 4: yellow  flat attribute: the vertex shader stores handle 302 | tsc 0 (0x12e: a float denormal) to
//                     generic 3.x, the fragment shader's IPA.CONSTANT reads it - the bits must pass untouched
//                     (flat uint varying both sides; a float path that flushes denormals gives texture 0, blue)
//   targets 5-7: the dummy, through 1D, 3D and cube lookups (computed, tic 100000): three new bindings, so in plain
//                     mode each needs another set of the pair while the open command buffer has the others bound -
//                     the third finds all three bound: the command buffer is submitted first ("submitted first
//                     (flush 1)"), never drawn with a stale set (before: the draw was skipped, the clear colour)
//   target 8: red     computed again (2D) after that flush
//   target 9: green   separate handles: IADD R6 = c[2][0x168] + c[2][0x568], the words nvnCommandBufferBindSeparateTexture
//                     (slot 0: 301) and BindSeparateSampler (slot 0: 300 << 20) put there (exec_bind.c c[2]). Before
//                     (12-01): the separate texture went to the combined slot, the sampler nowhere: texture 0, blue
//   pooltex [-v]      exit 0: as above; with POOLTEX_EXPECT_OFF=1 (pool lookups off): every target the clear
//                     colour (the programs fail by name, the draws are skipped), the negative control
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdbool.h>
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
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "pooltex: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "pooltex: no entry point %s\n", name); exit(1); }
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

// TEX.B Rd, Ra, Rb, .LZ, rgba with the dimension field (bits 28-30: 0 1D, 2 2D, 4 3D, 6 cube)
static uint64_t mx_texb_lz(int d, int a, int b, int dim) {
    return (mx_texb_2d_lz(d, a, b) & ~(7ull << 28)) | (uint64_t)dim << 28;
}

// IADD Rd, Ra, Rb (0x5c10.., mask 0xfff8)
static uint64_t mx_iadd(int d, int a, int b) { return 0x5c10000000000000ull | MX_PT | (uint64_t)b << 20 | (uint64_t)a << 8 | (uint64_t)d; }
// IPA Rd, a[addr], mode 2 (constant: flat), multiplier RZ
static uint64_t mx_ipa_flat(int d, uint32_t addr) { return 0xe000000000000000ull | 2ull << 54 | (uint64_t)addr << 28 | MX_RZ << 20 | MX_RZ << 8 | MX_PT | (uint64_t)d; }
// @P0 MOV Rd, c[s][off]
static uint64_t mx_movc_p0(int d, int s, uint32_t off) { return (mx_movc(d, s, off) & ~(0xFull << 16)) | 0ull << 16; }

static uint64_t program(uint64_t dev, uint64_t pmem, const uint64_t *vi, int vn, const uint64_t *fi, int fn) {
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = vi ? mx_stage_blob(P(vs), MX_VERTEX, vi, vn, 0) : mx_vs_fullscreen(P(vs));
    uint32_t fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fi, fn, 0xF);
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

enum { NT = 10 };

static void *game(void *u) {
    (void)u;
    int off = getenv("POOLTEX_EXPECT_OFF") != NULL;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "pooltex: device\n"); exit(1); }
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

    // programs: computed (draws 0-2), predicated (3), flat attribute (4, its own vertex shader)
    const uint32_t half = 0x3f000000u;
    uint64_t f_comp[] = {mx_mov32i(4, half), mx_mov32i(5, half), mx_movc(1, 3, 0x10), mx_movc(2, 3, 0x14), mx_iadd(6, 1, 2),
                         mx_texb_2d_lz(0, 4, 6), mx_exit()};
    uint64_t f_pred[] = {mx_mov32i(4, half), mx_mov32i(5, half), mx_mov32i(6, 301u | 300u << 20), mx_movc_p0(6, 3, 0x10),
                         mx_texb_2d_lz(0, 4, 6), mx_exit()};
    uint64_t f_ipa[] = {mx_mov32i(4, half), mx_mov32i(5, half), mx_ipa_flat(6, 0xB0), mx_texb_2d_lz(0, 4, 6), mx_exit()};
    uint64_t v_ipa[] = {
        mx_ald(0, 0x2fc, 1), mx_shl(1, 0, 1), mx_and32i(1, 1, 2), mx_and32i(2, 0, 2), mx_i2f_u32(4, 1), mx_i2f_u32(5, 2),
        mx_fmul32i(8, 4, 0x40000000u), mx_fadd32i(8, 8, 0xbf800000u), mx_fmul32i(9, 5, 0x40000000u), mx_fadd32i(9, 9, 0xbf800000u),
        mx_mov32i(10, 0), mx_mov32i(11, 0x3f800000u), mx_ast(8, 0x70, 4),
        mx_mov32i(12, 302u), mx_ast(12, 0xB0, 1),  // generic 3.x = handle 302, tsc 0: 0x12e (a denormal as a float)
        mx_exit(),
    };
    uint64_t prog[NT];
    prog[0] = prog[1] = prog[2] = program(dev, pmem, NULL, 0, f_comp, 7);
    prog[3] = program(dev, pmem, NULL, 0, f_pred, 6);
    prog[4] = program(dev, pmem, v_ipa, (int)(sizeof v_ipa / sizeof v_ipa[0]), f_ipa, 5);
    static const int dims[3] = {0, 4, 6};  // 1D, 3D, cube: a binding each the sets so far have not held
    for (int k = 0; k < 3; k++) {
        uint64_t f_dim[] = {mx_mov32i(4, half), mx_mov32i(5, half), mx_mov32i(6, half), mx_movc(1, 3, 0x10), mx_movc(2, 3, 0x14),
                            mx_iadd(8, 1, 2), mx_texb_lz(0, 4, 8, dims[k]), mx_exit()};
        prog[5 + k] = program(dev, pmem, NULL, 0, f_dim, 8);
    }
    prog[8] = prog[0];
    uint64_t f_sep[] = {mx_mov32i(4, half), mx_mov32i(5, half), mx_movc(1, 2, 0x168), mx_movc(2, 2, 0x568), mx_iadd(6, 1, 2),
                        mx_texb_2d_lz(0, 4, 6), mx_exit()};
    prog[9] = program(dev, pmem, NULL, 0, f_sep, 7);

    // textures 0 blue, 300 red, 301 green, 302 yellow, 303 white (ABGR words)
    static const uint32_t id[5] = {0, 300, 301, 302, 303}, col[5] = {0xffff0000u, 0xff0000ffu, 0xff00ff00u, 0xff00ffffu, 0xffffffffu};
    uint64_t tex[5], texels = galloc(T * T * 4, 16), region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = T, rg[4] = T, rg[5] = 1;
    uint64_t tpool = obj(), spool = obj(), sb = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    for (int k = 0; k < 5; k++) {
        tex[k] = texture(dev, pool, T, T, 0);
        for (int i = 0; i < T * T; i++) ((uint32_t *)P(texels))[i] = col[k];
        N(nvnTextureWriteTexels, tex[k], U(0), region, texels);
        N(nvnTexturePoolRegisterTexture, tpool, U(id[k]), tex[k], U(0));
    }
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(0), sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(300), sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(303), sb);
    N(nvnTextureFinalize, tex[4]);  // (303: still registered, finalized: the slot emptied)

    // uniform buffer 0 (fragment): the two handle words at 0x10 / 0x14 per draw (inline updates before draws 1-4)
    static const uint32_t words[NT][2] = {{300, 300u << 20}, {100000, 0}, {303, 303u << 20}, {300, 300u << 20}, {300, 300u << 20},
                                          {100000, 0}, {100000, 0}, {100000, 0}, {300, 300u << 20}, {300, 300u << 20}};
    uint64_t ubo_off = palloc(256, 256), ubo = va + ubo_off;
    memcpy(P(pmem + ubo_off + 0x10), words[0], 8);
    uint64_t upd = galloc(8 * NT, 16);
    memcpy(P(upd), words, sizeof words);

    uint64_t rt[NT], out[NT];
    for (int k = 0; k < NT; k++) rt[k] = texture(dev, pool, T, T, 0), out[k] = palloc(T * T * 4, 256);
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
    N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
    N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
    N(nvnCommandBufferBindUniformBuffer, cb, U(1), U(0), ubo, U(256));  // fragment stage, uniform buffer 0 = c[3]
    for (int k = 0; k < NT; k++) {
        if (k) N(nvnCommandBufferUpdateUniformBuffer, cb, ubo, U(256), U(0x10), U(8), upd + 8 * k);
        N(nvnCommandBufferBindProgram, cb, prog[k], U(3));
        if (k == 9) {  // (fragment stage, slot 0; the combined slot 0 gets red: the separate words must not read it)
            N(nvnCommandBufferBindTexture, cb, U(1), U(0), U(300u | 300u << 20));
            N(nvnCommandBufferBindSeparateTexture, cb, U(1), U(0), U(301));
            N(nvnCommandBufferBindSeparateSampler, cb, U(1), U(0), U(300u << 20));
        }
        *(uint64_t *)P(rtp) = rt[k];
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
    }
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < NT; k++) N(nvnCommandBufferCopyTextureToBuffer, cb, rt[k], U(0), region, va + out[k], U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    static const char *const name[NT] = {"red (computed)", "the dummy (past the pool)", "white (finalized, kept in its slot)",
                                         "green (predicated writer)", "yellow (flat attribute, tsc 0)", "the dummy (1D)",
                                         "the dummy (3D)", "the dummy (cube: all sets bound, flushed first)", "red (computed, after the flush)",
                                         "green (separate texture + sampler words of c[2])"};
    const uint32_t clr = 0xff404040u, red = col[1], green = col[2], yellow = col[3], blue = col[0], white = col[4];
    int bad = 0;
    for (int k = 0; k < NT; k++) {
        uint32_t px = ((uint32_t *)P(pmem + out[k]))[(T / 2) * T + T / 2];
        if (verbose) fprintf(stderr, "pooltex: target %d centre %08x (want %s)\n", k, px, off ? "the clear colour" : name[k]);
        bool ok;
        if (off) ok = px == clr;
        else if (k == 0 || k == 8) ok = px == red;
        else if (k == 3 || k == 9) ok = px == green;
        else if (k == 4) ok = px == yellow;
        else if (k == 2) ok = px == white;
        else ok = px != clr && px != red && px != green && px != yellow && px != blue && px != white;
        if (!ok) {
            fprintf(stderr, "FAIL: target %d %08x, want %s%s\n", k, px, off ? "the clear colour" : name[k],
                    k == 4 && px == blue ? " (blue: texture 0, the handle's bits flushed as a denormal)" : "");
            bad = 1;
        }
    }
    if (!bad) fprintf(stderr, off ? "ok: pooltex: pool lookups off, every pool draw skipped (the clear colour)\n"
                                  : "ok: pooltex: computed red, the dummy, the finalized white, predicated green, flat-attribute yellow, "
                                    "1D / 3D / cube dummies, red after them, separate-handle green\n");
    result = bad;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}


static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
// exit() runs the core's quick-exit handler (vulkan/device.c), which ends the process through host->terminate. The
// default keeps exit()'s status on glibc only; this keeps the verdict as the exit status everywhere.
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("pooltex: heap"); return 1; }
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
