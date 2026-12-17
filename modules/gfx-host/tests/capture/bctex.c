// tests/capture/bctex.c: BC textures through the whole upload path, per format, natively and held decoded
// (NXGLUE_BC_DECODE, texdec.c). pooltex.c's synthetic "game" (an identity-mapped guest heap, NVN calls by name,
// hand-encoded Maxwell, no game data). Blocks are random bytes from a fixed seed per texture (tests/core/bc_blocks.h's
// generator), written with nvnTextureWriteTexels (the library swizzles them into the guest pool).
//   Textures: every NVN BC format 0x41-0x50 (BC1 RGB / RGBA, BC2, BC3, their sRGB forms, BC4 / BC5 UNORM and SNORM,
//   BC7 and BC7 sRGB, BC6H SF and UF), 29 x 30 with 3 levels (29x30, 14x15, 7x7: edge blocks clipped); a 2-layer BC5
//   SNORM array, 2 levels; a 3D BC1 12 x 8 x 3; a BC4 texture whose level 1 then gets a 2 x 1 block region from a
//   buffer at (4, 8) (copy_buffer_to_texture).
//   Draws: each (texture, level, layer or slice) sampled with point filtering and LOD 0 through a view of that level
//   (and layer) into an RGBA32F target of the level's size; the fragment shader takes the handle from uniform buffer 0
//   (MOV R8, c[3][0x10]; TEX.B), the vertex shader is mx_vs_fullscreen (uv = texel centres).
//   Expected: the CPU decode of the same blocks (texdec_decode), sRGB through the transfer function: each sampled value
//   is taken back to the decode's own domain (UNORM x 255, SNORM x 127, sRGB encoded x 255, BC6H to half) and
//   compared. Held decoded (BCTEX_MODE=decoded) the bar is the rounding of one conversion (1 byte, sRGB 1.1, BC6H
//   exact); natively (BCTEX_MODE=native, the GPU's own decoder) t_core_texdec's tolerances (2, BC7 1, BC6H 1 ULP).
//   Readbacks: nvnCommandBufferCopyTextureToBuffer of level 0 and 1 of every 2D texture, of layer 1 of the array and
//   of all slices of the 3D texture must give the guest's blocks bit-exact - natively from the GPU's block image, held
//   decoded from guest memory (vk_tex_guest_blocks). The BC4 texture a buffer copy wrote: decoded, its readback is
//   skipped (GPU-owned; the buffer keeps its fill), natively it reads back.
//   Decoded only: a BC4 UNORM texture viewed as BC4 SNORM samples its own UNORM decode (not reinterpreted bytes; natively
//   not checked: reinterpreted, or its own format under lean_usage), and a
//   copy from the decoded BC7 texture into a plain RGBA8 texture of the same size is skipped (its fill stays).
//   bctex [-v]   exit 0: all as above. BCTEX_MODE=native|decoded (default decoded) says which the run must see.
// SPDX-License-Identifier: MIT
#include <math.h>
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
#include "texdec.h"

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
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "bctex: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "bctex: no entry point %s\n", name); exit(1); }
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

// MOV Rd, c[s][off]
static uint64_t mx_movc(int d, int s, uint32_t off) {
    return 0x4c98000000000000ull | 0xFull << 39 | (uint64_t)s << 34 | (uint64_t)(off / 4) << 20 | MX_PT | (uint64_t)d;
}
// TEX.B Rd, Ra, Rb, .LZ, rgba; dimension bits 28-30 (2: 2D, 4: 3D)
static uint64_t mx_texb_lz(int d, int a, int b, int dim) {
    return 0xdeb8000000000000ull | 1ull << 37 | 0xFull << 31 | (uint64_t)dim << 28 | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}

static uint64_t program(uint64_t dev, uint64_t pmem, const uint64_t *fi, int fn) {
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_vs_fullscreen(P(vs));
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

static uint64_t rng(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }

// ---- the textures
enum { TW = 29, TH = 30, TLV = 3, MAXD = 96 };
typedef struct {
    uint32_t nvn, target, w, h, d, levels;   // target: 1 2D, 2 3D, 4 2D array (d = layers)
    uint64_t tex;
    uint8_t *blocks[TLV][3];                // [level][layer or 0] linear block rows (3D: all slices in [lv][0])
    uint32_t wb[TLV], hb[TLV], lw[TLV], lh[TLV];
    TexDec dc;
} Tex;
static Tex texs[24];
static int ntex;

static uint64_t texture(uint64_t dev, uint64_t pool, uint32_t nvnf, uint32_t target, uint32_t w, uint32_t h, uint32_t d, uint32_t levels) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetTarget, tb, U(target));
    if (target == 1) N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    else N(nvnTextureBuilderSetSize3D, tb, U(w), U(h), U(d));
    N(nvnTextureBuilderSetFormat, tb, U(nvnf));
    N(nvnTextureBuilderSetLevels, tb, U(levels));
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}
static uint64_t view(uint32_t lv, int layer) {
    uint64_t v = obj();
    N(nvnTextureViewSetDefaults, v);
    N(nvnTextureViewSetLevels, v, U(lv), U(1));
    if (layer >= 0) N(nvnTextureViewSetLayers, v, U(layer), U(1));
    return v;
}

static Tex *make_tex(uint64_t dev, uint64_t pool, uint32_t nvnf, uint32_t target, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint64_t seed) {
    Tex *t = &texs[ntex++];
    memset(t, 0, sizeof *t);
    t->nvn = nvnf, t->target = target, t->w = w, t->h = h, t->d = d, t->levels = levels;
    if (!texdec_bc_for(nvnf, false, &t->dc)) { fprintf(stderr, "bctex: %#x is no BC format\n", nvnf); exit(1); }
    t->tex = texture(dev, pool, nvnf, target, w, h, d, levels);
    uint64_t s = 0x9E3779B97F4A7C15ull * seed;
    uint64_t region = galloc(24, 8);
    int32_t *rg = P(region);
    for (uint32_t lv = 0; lv < levels; lv++) {
        uint32_t lw = w >> lv ? w >> lv : 1, lh = h >> lv ? h >> lv : 1;
        t->lw[lv] = lw, t->lh[lv] = lh, t->wb[lv] = (lw + 3) / 4, t->hb[lv] = (lh + 3) / 4;
        uint32_t nz = target == 2 ? d : 1, nl = target == 4 ? d : 1;
        uint64_t sz = (uint64_t)t->wb[lv] * t->hb[lv] * t->dc.bpb * nz;
        for (uint32_t ly = 0; ly < nl; ly++) {
            uint64_t ga = galloc(sz, 16);
            uint8_t *b = P(ga);
            for (uint64_t i = 0; i < sz; i += 8) { uint64_t r = rng(&s); memcpy(b + i, &r, 8); }
            t->blocks[lv][ly] = b;
            rg[0] = rg[1] = 0, rg[2] = (int32_t)(target == 4 ? ly : 0), rg[3] = (int32_t)lw, rg[4] = (int32_t)lh, rg[5] = (int32_t)nz;
            N(nvnTextureWriteTexels, t->tex, view(lv, -1), region, ga);
        }
    }
    return t;
}

// ---- checks
static float srgb_enc(float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1 / 2.4f) - 0.055f; }
static uint16_t f2h(float f) {  // exact for values that came from a half
    uint32_t u;
    memcpy(&u, &f, 4);
    uint32_t sign = (u >> 16) & 0x8000, e = (u >> 23) & 0xFF, m = u & 0x7FFFFF;
    if (e == 0xFF) return (uint16_t)(sign | 0x7C00 | (m ? 0x200 : 0));
    int he = (int)e - 127 + 15;
    if (he >= 31) return (uint16_t)(sign | 0x7C00);
    if (he <= 0) {  // subnormal half
        if (he < -10) return (uint16_t)sign;
        m |= 0x800000;
        uint32_t sh = (uint32_t)(14 - he);
        uint32_t hm = m >> sh, rem = m & ((1u << sh) - 1), half = 1u << (sh - 1);
        if (rem > half || (rem == half && (hm & 1))) hm++;
        return (uint16_t)(sign | hm);
    }
    uint32_t hm = m >> 13, rem = m & 0x1FFF;
    uint16_t h = (uint16_t)(sign | (uint32_t)he << 10 | hm);
    if (rem > 0x1000 || (rem == 0x1000 && (hm & 1))) h++;
    return h;
}
static int hsig(uint16_t h) { return h & 0x8000 ? -(int)(h & 0x7FFF) : (int)h; }

static bool native_mode;
static int fails;
// compare one sampled level image (RGBA32F, w x h) with the decode of `blocks`; label for the log
static void check_level(const char *label, const TexDec *dc, bool srgb, const uint8_t *blocks, uint32_t w, uint32_t h, const float *got) {
    static uint8_t exp[MAXD * MAXD * 8];
    texdec_decode(dc, blocks, w, h, exp);
    int nch = dc->out_bpp == 8 ? 3 : dc->out_bpp;
    double tol = native_mode ? (dc->kind == TEXDEC_BC7 ? 1.1 : 2.6) : (srgb ? 1.1 : 0.6);
    int htol = native_mode ? 1 : 0;
    double maxd = 0;
    int bad = 0;
    for (uint32_t i = 0; i < w * h; i++) {
        const float *g = got + i * 4;
        for (int c = 0; c < (dc->out_bpp == 4 ? 4 : nch); c++) {
            double dd;
            if (dc->out_bpp == 8) {
                uint16_t e;
                memcpy(&e, exp + i * 8 + c * 2, 2);
                dd = abs(hsig(f2h(g[c])) - hsig(e));
                if (dd > htol) { if (bad++ < 3) fprintf(stderr, "  %s texel %u ch %d: got %g (%04x) want %04x\n", label, i, c, g[c], f2h(g[c]), e); }
            } else {
                uint8_t eb = exp[i * dc->out_bpp + c];
                double want = dc->sgn ? (double)(int8_t)eb : (double)eb, v;
                if (dc->sgn) v = g[c] * 127.0, want = want < -127 ? -127 : want;
                else if (srgb && c < 3) v = srgb_enc(g[c]) * 255.0;
                else v = g[c] * 255.0;
                dd = fabs(v - want);
                if (dd > tol && bad++ < 3) fprintf(stderr, "  %s texel %u ch %d: got %g (%.2f) want %.0f\n", label, i, c, g[c], v, want);
            }
            if (dd > maxd) maxd = dd;
        }
        if (dc->out_bpp == 8 && fabsf(g[3] - 1.0f) > 1e-6f && bad++ < 3) fprintf(stderr, "  %s texel %u: alpha %g, want 1\n", label, i, g[3]);
    }
    if (bad) { fprintf(stderr, "FAIL: %s: %d values over the bar (max diff %.2f%s)\n", label, bad, maxd, dc->out_bpp == 8 ? " ULP" : ""); fails++; }
    else if (verbose) fprintf(stderr, "  ok %s: max diff %.2f%s\n", label, maxd, dc->out_bpp == 8 ? " ULP" : "");
}

enum { MAXDRAW = 96, MAXRB = 48 };

static void *game(void *u) {
    (void)u;
    const char *mode = getenv("BCTEX_MODE");
    native_mode = mode && !strcmp(mode, "native");
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "bctex: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 24ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    uint64_t va = N(nvnMemoryPoolGetBufferAddress, pool);

    uint64_t f2d[] = {mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_movc(8, 3, 0x10), mx_texb_lz(0, 4, 8, 2), mx_exit()};
    uint64_t prog2d = program(dev, pmem, f2d, 5), prog3d[3];
    for (int z = 0; z < 3; z++) {
        float w = (z + 0.5f) / 3.0f;
        uint32_t wb;
        memcpy(&wb, &w, 4);
        uint64_t f3d[] = {mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_mov32i(6, wb), mx_movc(8, 3, 0x10), mx_texb_lz(0, 4, 8, 4), mx_exit()};
        prog3d[z] = program(dev, pmem, f3d, 6);
    }

    // textures
    static const uint32_t fmts[] = {0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x50};
    const int nf = (int)(sizeof fmts / sizeof fmts[0]);
    for (int k = 0; k < nf; k++) make_tex(dev, pool, fmts[k], 1, TW, TH, 1, TLV, 100 + k);
    Tex *arr = make_tex(dev, pool, 0x4C, 4, TW, TH, 2, 2, 200);
    Tex *vol = make_tex(dev, pool, 0x42, 2, 12, 8, 3, 1, 201);
    Tex *part = make_tex(dev, pool, 0x49, 1, TW, TH, 2, 2, 202);
    Tex *sgv = make_tex(dev, pool, 0x49, 1, 16, 16, 1, 1, 203);   // viewed as 0x4A (decoded: kept UNORM)
    Tex *bc7 = &texs[12];                                         // 0x4D: the copy source
    if (bc7->nvn != 0x4D) { fprintf(stderr, "bctex: texture table\n"); exit(1); }
    // the plain RGBA8 copy destination, filled with 0x5A
    uint64_t rgba;
    {
        uint64_t tb = obj();
        rgba = obj();
        N(nvnTextureBuilderSetDevice, tb, dev);
        N(nvnTextureBuilderSetDefaults, tb);
        N(nvnTextureBuilderSetSize2D, tb, U(TW), U(TH));
        N(nvnTextureBuilderSetFormat, tb, U(0x25));
        N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
        N(nvnTextureInitialize, rgba, tb);
        uint64_t px = galloc(TW * TH * 4, 16), region = galloc(24, 8);
        memset(P(px), 0x5A, TW * TH * 4);
        int32_t *rg = P(region);
        rg[0] = rg[1] = rg[2] = 0, rg[3] = TW, rg[4] = TH, rg[5] = 1;
        N(nvnTextureWriteTexels, rgba, U(0), region, px);
    }
    // the buffer copy into part's level 1: blocks (1..2, 2) from new random blocks
    uint8_t pblk[2 * 8];
    { uint64_t s = 0x1234567ull; for (int i = 0; i < 16; i += 8) { uint64_t r = rng(&s); memcpy(pblk + i, &r, 8); } }
    uint64_t poff_src = palloc(64, 256);
    memcpy(P(pmem + poff_src), pblk, 16);

    uint64_t tpool = obj(), spool = obj(), sb = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);      // (nearest)
    N(nvnSamplerBuilderSetWrapMode, sb, U(2), U(2), U(2));   // clamp to edge
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(1), sb);

    // draws: (texture, level, layer / slice) -> a target; pool ids from 10
    typedef struct { Tex *t; uint32_t lv; int ly; int z; uint64_t rt, out; uint32_t w, h; char label[64]; } Draw;
    static Draw dr[MAXDRAW];
    int nd = 0, id = 10;
    for (int k = 0; k < ntex; k++) {
        Tex *t = &texs[k];
        for (uint32_t lv = 0; lv < t->levels; lv++) {
            int nl = t->target == 4 ? (int)t->d : 1, nz = t->target == 2 ? (int)t->d : 1;
            for (int ly = 0; ly < nl; ly++)
                for (int z = 0; z < nz; z++) {
                    Draw *d = &dr[nd++];
                    d->t = t, d->lv = lv, d->ly = t->target == 4 ? ly : -1, d->z = t->target == 2 ? z : -1;
                    d->w = t->lw[lv], d->h = t->lh[lv];
                    snprintf(d->label, sizeof d->label, "%s%s%s nvn %#x level %u%s", texdec_name(&t->dc), t->dc.srgb ? " sRGB" : "",
                             t->dc.sgn ? " signed" : "", t->nvn, lv, t->target == 4 ? (ly ? " layer 1" : " layer 0") : t->target == 2 ? (z == 0 ? " slice 0" : z == 1 ? " slice 1" : " slice 2") : "");
                    uint64_t v = obj();
                    N(nvnTextureViewSetDefaults, v);
                    N(nvnTextureViewSetLevels, v, U(lv), U(1));
                    if (t->target == 4) N(nvnTextureViewSetLayers, v, U(ly), U(1)), N(nvnTextureViewSetTarget, v, U(1));
                    if (t == sgv) N(nvnTextureViewSetFormat, v, U(0x4A));
                    N(nvnTexturePoolRegisterTexture, tpool, U(id), t->tex, v);
                    d->rt = (uint64_t)id++;   // (its pool id: the handle in its uniform buffer)
                }
        }
    }
    if (nd > MAXDRAW) { fprintf(stderr, "bctex: too many draws\n"); exit(1); }
    uint64_t ubo_off = palloc(256 * (uint64_t)nd, 256);
    uint64_t tgt[MAXDRAW];
    for (int k = 0; k < nd; k++) {
        uint32_t handle = (uint32_t)dr[k].rt | 1u << 20;
        *(uint32_t *)P(pmem + ubo_off + 256 * (uint64_t)k + 0x10) = handle;
        uint64_t tb = obj(), t = obj();
        N(nvnTextureBuilderSetDevice, tb, dev);
        N(nvnTextureBuilderSetDefaults, tb);
        N(nvnTextureBuilderSetSize2D, tb, U(dr[k].w), U(dr[k].h));
        N(nvnTextureBuilderSetFormat, tb, U(0x2E));   // RGBA32F
        N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
        N(nvnTextureInitialize, t, tb);
        tgt[k] = t;
        dr[k].out = palloc((uint64_t)dr[k].w * dr[k].h * 16, 256);
    }
    // readbacks: level 0 / 1 of every 2D texture (not part, below), layer 1 of the array (level 0), all slices of vol
    typedef struct { Tex *t; uint32_t lv; int z0, nz; uint64_t out, size; const uint8_t *want; char label[64]; } Rb;
    static Rb rb[MAXRB];
    int nrb = 0;
    for (int k = 0; k < ntex; k++) {
        Tex *t = &texs[k];
        if (t == part) continue;
        for (uint32_t lv = 0; lv < t->levels && lv < 2; lv++) {
            if (t == vol && lv) break;
            Rb *r = &rb[nrb++];
            r->t = t, r->lv = lv, r->z0 = t == arr ? 1 : 0, r->nz = t == vol ? (int)t->d : 1;
            r->size = (uint64_t)t->wb[lv] * t->hb[lv] * t->dc.bpb * r->nz;
            r->want = t->blocks[lv][t == arr ? 1 : 0];
            r->out = palloc(r->size, 256);
            memset(P(pmem + r->out), 0xEE, r->size);
            snprintf(r->label, sizeof r->label, "readback %s nvn %#x level %u%s", texdec_name(&t->dc), t->nvn, lv,
                     t == arr ? " layer 1" : t == vol ? " slices 0-2" : "");
        }
    }
    // part's readback after its buffer copy (level 1)
    Rb *prb = &rb[nrb++];
    prb->t = part, prb->lv = 1, prb->z0 = 0, prb->nz = 1, prb->size = (uint64_t)part->wb[1] * part->hb[1] * 8;
    prb->out = palloc(prb->size, 256);
    memset(P(pmem + prb->out), 0xEE, prb->size);
    snprintf(prb->label, sizeof prb->label, "readback BC4 nvn 0x49 level 1 after a buffer copy");
    uint64_t rgba_out = palloc(TW * TH * 4, 256);

    uint64_t attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), handles = galloc(8, 8), clear = galloc(16, 16);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);
    float *cc = P(clear);
    cc[0] = cc[1] = cc[2] = cc[3] = -7.0f;

    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x80000, 0x1000), U(0x80000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferSetTexturePool, cb, tpool);
    N(nvnCommandBufferSetSamplerPool, cb, spool);
    N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
    N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
    // part's level 1: blocks (1, 2) and (2, 2) from the buffer (texels (4, 8), 8 x 4)
    uint64_t creg = galloc(24, 8), pview = view(1, -1);
    {
        int32_t *rg = P(creg);
        rg[0] = 4, rg[1] = 8, rg[2] = 0, rg[3] = 8, rg[4] = 4, rg[5] = 1;
        N(nvnCommandBufferCopyBufferToTexture, cb, va + poff_src, part->tex, pview, creg, U(0));
        // the expectation: the same blocks in the CPU copy of level 1
        uint8_t *b = part->blocks[1][0];
        uint32_t brow = part->wb[1] * 8;
        memcpy(b + 2 * brow + 1 * 8, pblk, 16);
    }
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < nd; k++) {
        N(nvnCommandBufferBindUniformBuffer, cb, U(1), U(0), va + ubo_off + 256 * (uint64_t)k, U(256));  // fragment c[3]
        N(nvnCommandBufferBindProgram, cb, dr[k].t->target == 2 ? prog3d[dr[k].z] : prog2d, U(3));
        *(uint64_t *)P(rtp) = tgt[k];
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(dr[k].w), U(dr[k].h));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(dr[k].w), U(dr[k].h));
        N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
    }
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    // decoded BC7 -> plain RGBA8 (decoded: skipped)
    uint64_t freg = galloc(24, 8);
    { int32_t *rg = P(freg); rg[0] = rg[1] = rg[2] = 0, rg[3] = TW, rg[4] = TH, rg[5] = 1; }
    if (!native_mode) N(nvnCommandBufferCopyTextureToTexture, cb, bc7->tex, U(0), freg, rgba, U(0), freg, U(0));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < nd; k++) {
        uint64_t reg = galloc(24, 8);
        int32_t *rg = P(reg);
        rg[0] = rg[1] = rg[2] = 0, rg[3] = (int32_t)dr[k].w, rg[4] = (int32_t)dr[k].h, rg[5] = 1;
        N(nvnCommandBufferCopyTextureToBuffer, cb, tgt[k], U(0), reg, va + dr[k].out, U(0));
    }
    for (int k = 0; k < nrb; k++) {
        Rb *r = &rb[k];
        uint64_t reg = galloc(24, 8);
        int32_t *rg = P(reg);
        rg[0] = rg[1] = 0, rg[2] = r->z0, rg[3] = (int32_t)r->t->lw[r->lv], rg[4] = (int32_t)r->t->lh[r->lv], rg[5] = r->nz;
        N(nvnCommandBufferCopyTextureToBuffer, cb, r->t->tex, view(r->lv, -1), reg, va + r->out, U(0));
    }
    N(nvnCommandBufferCopyTextureToBuffer, cb, rgba, U(0), freg, va + rgba_out, U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    // ---- verdicts
    int nsampled = 0;
    for (int k = 0; k < nd; k++) {
        Draw *d = &dr[k];
        const float *got = P(pmem + d->out);
        Tex *t = d->t;
        if (got[0] == -7.0f && got[1] == -7.0f && got[2] == -7.0f) { fprintf(stderr, "FAIL: %s: the clear colour (no draw)\n", d->label); fails++; continue; }
        const uint8_t *blocks = t->blocks[d->lv][d->ly > 0 ? d->ly : 0];
        static uint8_t slice_blocks[MAXD * MAXD];
        if (t->target == 2) {
            uint64_t bs = (uint64_t)t->wb[d->lv] * t->hb[d->lv] * t->dc.bpb;
            memcpy(slice_blocks, blocks + bs * (uint64_t)d->z, bs);
            blocks = slice_blocks;
        }
        // (natively the SNORM view reinterprets the blocks, or keeps its own format where the device's images take
        // only their own and the sRGB twin as view formats - lean_usage, integrated GPUs: not this test's subject)
        if (t == sgv && native_mode) continue;
        TexDec dc = t->dc;
        check_level(d->label, &dc, dc.srgb, blocks, d->w, d->h, got);
        nsampled++;
    }
    for (int k = 0; k < nrb; k++) {
        Rb *r = &rb[k];
        const uint8_t *got = P(pmem + r->out);
        if (r == prb && !native_mode) {   // GPU-owned after the buffer copy: skipped, the fill stays
            bool fill = true;
            for (uint64_t i = 0; i < r->size; i++) fill &= got[i] == 0xEE;
            if (!fill) { fprintf(stderr, "FAIL: %s: decoded, GPU-owned: expected the readback skipped (fill kept)\n", r->label); fails++; }
            else if (verbose) fprintf(stderr, "  ok %s: skipped (GPU-owned, decoded)\n", r->label);
            continue;
        }
        const uint8_t *want = r == prb ? part->blocks[1][0] : r->want;
        uint64_t diff = 0;
        for (uint64_t i = 0; i < r->size; i++) diff += got[i] != want[i];
        if (diff) { fprintf(stderr, "FAIL: %s: %llu of %llu bytes differ from the guest's blocks\n", r->label, (unsigned long long)diff, (unsigned long long)r->size); fails++; }
        else if (verbose) fprintf(stderr, "  ok %s: %llu bytes bit-exact\n", r->label, (unsigned long long)r->size);
    }
    if (!native_mode) {
        const uint8_t *g = P(pmem + rgba_out);
        bool fill = true;
        for (int i = 0; i < TW * TH * 4; i++) fill &= g[i] == 0x5A;
        if (!fill) { fprintf(stderr, "FAIL: decoded BC7 -> plain RGBA8 copy was not skipped\n"); fails++; }
        else if (verbose) fprintf(stderr, "  ok decoded BC7 -> RGBA8 copy skipped\n");
    }
    if (!fails) fprintf(stderr, "ok: bctex (%s): %d sampled levels / layers / slices of %d textures (16 BC formats, array, 3D, a buffer copy) "
                                "within the bar, %d readbacks bit-exact%s\n", native_mode ? "native" : "decoded", nsampled, ntex,
                        native_mode ? nrb : nrb - 1, native_mode ? "" : ", the GPU-owned readback and the BC7 -> RGBA8 copy skipped, the sign-changing view kept UNORM");
    result = fails != 0;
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
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("bctex: heap"); return 1; }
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
