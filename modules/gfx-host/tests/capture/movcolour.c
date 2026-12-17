// tests/capture/movcolour.c: decoded video's colour matrix and range (textures.c renderer_upload_nv12_cs, exec.c
// nv12_rows / nv12.frag; sys-host CONTRACTS 4.14 version 3). A synthetic "game" in bindless.c's form (an
// identity-mapped guest heap, NVN calls by name on a thread of its own), no game data.
// One flat colour, RGB 0xC03050, encoded to NV12 here with each matrix / range (the textbook forward formulas, not the
// library's rows), uploaded with that colour word and read back: within 2 per channel. Also: the same bytes as
// colour clips decode them (the four colour-*.webm of sys-host tests/movie/data, first frame: Y / Cb / Cr measured by
// t_movie_colour), word 0 equals renderer_upload_nv12 bit for bit, and a BT.709 frame converted as BT.601 is off by
// more than 2 (the bug the word fixes).
//   movcolour [-v]   exit 0: all as above
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (64ull << 20)
#define W 64
#define H 32
#define STRIDE 128
#define UV_OFF (STRIDE * H)
#define NV12_SIZE (UV_OFF + STRIDE * H / 2)

// textures.c (the core's, in libgfxhost.a)
_Bool renderer_upload_nv12(void *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);
_Bool renderer_upload_nv12_cs(void *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off, uint32_t colour);
void *nvn_tex_of(uint64_t obj);  // (objects.c: the core's texture behind an NVN texture object)
#define TX(o) nvn_tex_of(o)

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "movcolour: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "movcolour: no entry point %s\n", name); exit(1); }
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

static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); fails++; } else if (verbose) { fprintf(stderr, "ok: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint64_t dev, q, pool, pmem, va, region;

static void copy_out(int n, const uint64_t *tex, const uint64_t *out) {
    uint64_t cb = obj(), handles = galloc(8, 8);
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x10000, 0x1000), U(0x10000));
    N(nvnCommandBufferBeginRecording, cb);
    for (int i = 0; i < n; i++) N(nvnCommandBufferCopyTextureToBuffer, cb, tex[i], U(0), region, va + out[i], U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);
}

// RGB (0..255) -> one flat NV12 frame with that matrix / range (Kr, Kb; full range: Y 0..255, C = 128 + 255 x)
static void encode(uint8_t *nv12, double kr, double kb, bool full, int R, int G, int B, int *yy, int *uu, int *vv) {
    double r = R / 255.0, g = G / 255.0, b = B / 255.0, kg = 1.0 - kr - kb;
    double y = kr * r + kg * g + kb * b, cb = (b - y) / (2.0 * (1.0 - kb)), cr = (r - y) / (2.0 * (1.0 - kr));
    int Y = (int)lround(full ? 255.0 * y : 16.0 + 219.0 * y);
    int Cb = (int)lround(128.0 + (full ? 255.0 : 224.0) * cb), Cr = (int)lround(128.0 + (full ? 255.0 : 224.0) * cr);
    Y = Y < 0 ? 0 : Y > 255 ? 255 : Y, Cb = Cb < 0 ? 0 : Cb > 255 ? 255 : Cb, Cr = Cr < 0 ? 0 : Cr > 255 ? 255 : Cr;
    *yy = Y, *uu = Cb, *vv = Cr;
}
static void fill(uint8_t *nv12, int Y, int Cb, int Cr) {
    memset(nv12, 0, NV12_SIZE);
    for (int y = 0; y < H; y++) memset(nv12 + y * STRIDE, Y, W);
    for (int y = 0; y < H / 2; y++)
        for (int x = 0; x < W / 2; x++) nv12[UV_OFF + y * STRIDE + 2 * x] = (uint8_t)Cb, nv12[UV_OFF + y * STRIDE + 2 * x + 1] = (uint8_t)Cr;
}
static int maxdiff(const uint8_t *px, int R, int G, int B) {
    int d = abs(px[0] - R), e = abs(px[1] - G), f = abs(px[2] - B);
    return d > e ? (d > f ? d : f) : (e > f ? e : f);
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "movcolour: device\n"); exit(1); }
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
    region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = W, rg[4] = H, rg[5] = 1;

    uint64_t ta = texture(dev, pool, W, H), tb = texture(dev, pool, W, H);
    uint64_t out[2] = {palloc(W * H * 4, 256), palloc(W * H * 4, 256)};
    uint64_t two[2] = {ta, tb};
    copy_out(2, two, out);  // (the textures get their images)
    static uint8_t nv12[NV12_SIZE];
    const uint8_t *pa = P(pmem + out[0]), *pb2 = P(pmem + out[1]);
    const int R = 0xC0, G = 0x30, B = 0x50;

    // 1. encoded here, per matrix and range
    static const struct { const char *name; uint32_t word; double kr, kb; bool full; } cs[] = {
        {"BT.601 limited (word 0)", 0x000, 0.299, 0.114, false},   {"BT.601 limited", 0x006, 0.299, 0.114, false},
        {"BT.601 full", 0x106, 0.299, 0.114, true},                {"BT.709 limited", 0x001, 0.2126, 0.0722, false},
        {"BT.709 full", 0x101, 0.2126, 0.0722, true},              {"BT.2020 limited", 0x009, 0.2627, 0.0593, false},
        {"BT.2020 full", 0x109, 0.2627, 0.0593, true},             {"FCC limited", 0x004, 0.30, 0.11, false},
        {"SMPTE 240M limited", 0x007, 0.212, 0.087, false},       {"unknown matrix 3 = BT.601", 0x003, 0.299, 0.114, false},
    };
    for (unsigned i = 0; i < sizeof cs / sizeof *cs; i++) {
        int Y, Cb, Cr;
        encode(nv12, cs[i].kr, cs[i].kb, cs[i].full, R, G, B, &Y, &Cb, &Cr);
        fill(nv12, Y, Cb, Cr);
        CHECK(renderer_upload_nv12_cs(TX(ta), nv12, W, H, STRIDE, UV_OFF, cs[i].word), "%s: taken", cs[i].name);
        copy_out(1, &ta, &out[0]);
        int d = maxdiff(pa + (H / 2 * W + W / 2) * 4, R, G, B), dc = maxdiff(pa, R, G, B);
        CHECK(d <= 2 && dc <= 2, "%s: Y %d Cb %d Cr %d -> %02x%02x%02x (want c03050 +-2; off by %d, corner %d)", cs[i].name, Y, Cb, Cr,
              pa[(H / 2 * W + W / 2) * 4], pa[(H / 2 * W + W / 2) * 4 + 1], pa[(H / 2 * W + W / 2) * 4 + 2], d, dc);
    }

    // 2. the colour clips' first bar (c03050) as FFmpeg decodes it (t_movie_colour prints these; lossless clips)
    static const struct { const char *name; uint32_t word; int y, u, v; } clip[] = {
        {"colour-bt601-tv", 0x006, 97, 121, 189}, {"colour-bt709-tv", 0x001, 86, 128, 190},
        {"colour-bt709-pc", 0x101, 81, 128, 199}, {"colour-undeclared", 0x000, 97, 121, 189},
    };
    for (unsigned i = 0; i < sizeof clip / sizeof *clip; i++) {
        fill(nv12, clip[i].y, clip[i].u, clip[i].v);
        renderer_upload_nv12_cs(TX(ta), nv12, W, H, STRIDE, UV_OFF, clip[i].word);
        copy_out(1, &ta, &out[0]);
        const uint8_t *c = pa + (H / 2 * W + W / 2) * 4;
        CHECK(maxdiff(c, R, G, B) <= 2, "%s (word 0x%03x): %02x%02x%02x (want c03050 +-2)", clip[i].name, clip[i].word, c[0], c[1], c[2]);
    }

    // 3. word 0 = renderer_upload_nv12, bit for bit (a gradient, every texel)
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) nv12[y * STRIDE + x] = (uint8_t)(16 + ((x * 7 + y * 5) % 220));
    for (int y = 0; y < H / 2; y++)
        for (int x = 0; x < W / 2; x++) nv12[UV_OFF + y * STRIDE + 2 * x] = (uint8_t)(40 + x * 5), nv12[UV_OFF + y * STRIDE + 2 * x + 1] = (uint8_t)(200 - y * 9);
    renderer_upload_nv12(TX(ta), nv12, W, H, STRIDE, UV_OFF);
    renderer_upload_nv12_cs(TX(tb), nv12, W, H, STRIDE, UV_OFF, 0);
    copy_out(2, two, out);
    CHECK(!memcmp(pa, pb2, W * H * 4), "word 0 equals renderer_upload_nv12 on a gradient");

    // 4. a BT.709 frame converted as BT.601 (before the word): visibly off
    {
        int Y, Cb, Cr;
        encode(nv12, 0.2126, 0.0722, false, R, G, B, &Y, &Cb, &Cr);
        fill(nv12, Y, Cb, Cr);
        renderer_upload_nv12(TX(ta), nv12, W, H, STRIDE, UV_OFF);
        copy_out(1, &ta, &out[0]);
        const uint8_t *c = pa + (H / 2 * W + W / 2) * 4;
        CHECK(maxdiff(c, R, G, B) > 2, "a BT.709 frame as BT.601 is off (%02x%02x%02x, by %d)", c[0], c[1], c[2], maxdiff(c, R, G, B));
    }

    if (!fails) fprintf(stderr, "ok: movcolour colour words convert c03050 within 2\n");
    result = fails ? 1 : 0;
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
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-v")) verbose = 1;
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("movcolour: heap"); return 1; }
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
