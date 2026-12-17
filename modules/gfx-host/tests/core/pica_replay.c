// SPDX-License-Identifier: MIT
// tests/core/pica_replay.c: replays a PICA200 recording through the library's PICA front end and Vulkan renderer at
// render scale 1, and compares both screens of every recorded frame with the recording's picture hashes. Dev-only (a
// test tool, never shipped). Recordings of games are made by a port's recorder, hold game data and stay local; the
// committed fixture tests/data/pica_replay/tiny.picarec is hand-built (`--write-fixture`), no game data.
//
// Recording "PICAREC1" v1: u32 version, u32 page size; then chunks [u32 raw length][u32 LZ4 block length][block]
// whose raw bytes are whole records (little-endian, packed; kind byte first):
//   1 WRITE u32 paddr, u32 len, bytes   guest memory the next job reads, as the recorder saw it (CPU-written)
//   2 LIST  u32 paddr, u32 size         3 FILL u32 start, end, value, width
//   4 XFER  u32 in, out, in_dims, out_dims, flags                 5 COPY u32 in, out, size, in_gap, out_gap
//   6 DMA   u32 dest paddr, u32 len, bytes                         7 FB   u32 screen, active, left, right, stride, format
//   8 REG   u32 gsp offset, u32 value
//   9 FRAME u64 frame, u32 scale, then per screen (top, bottom): u32 address, format, stride, black, u64 hash
// The hash is FNV-1a 64 over the screen as the panel shows it (width x height RGBA8, row-major from the top-left;
// memory is column-major, bottom to top): the recorder's reading of guest memory after its GPU wrote it back.
// Here the same reading is made of the replay's memory after gfxhost_pica_sync.
// Optional (a recorder's per-list option), right after a LIST:
//  10 TARGET   u32 paddr, format, width, height, u64 hash   the colour buffer the list drew into (format: the colour
//              buffer register's 0 RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4), FNV-1a 64 of its tiled bytes
//  11 TARGETPX the same, then those bytes: a pixel count, the largest channel difference and the box of the first
//              differing list (and of every one with --resync or without --quiet)
//
// usage: pica_replay <file> [--frames N] [--dump DIR] [--ref-shots DIR] [--spec] [--quiet]
//                    [--expect-first-diff F] [--expect-target-diff F] [--resync]
//        pica_replay --write-fixture <file>
//   --dump DIR       PPMs of both screens (ours) at the first differing frame and at every --ref-shots frame
//   --ref-shots DIR  the recorder's shot-<frame>-<screen>.ppm: pixel counts and PSNR where we have them
//   --expect-first-diff F  exit 0 only if frames before F are exact and F differs (fixture self-check; 0 = none)
//   --expect-target-diff F the same for the first frame with a differing TARGET list
//   --resync         after a differing TARGETPX list, take the recorder's pixels, so each later list is judged alone
//   --watch ADDR     print each job that writes or reads ADDR (WRITE / DMA / FILL / transfer or copy in or out, LCD
//                    buffer), with its frame: where a screen's picture comes from
// Exit: 0 all compared frames exact (or the expectation met), 1 a frame differs, 2 error, 77 no Vulkan 1.3 device.
// VK_ICD_FILENAMES / VK_DRIVER_FILES pick the driver.
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PVD_WHO "pica_replay"
#include "pica_vk_dev.h"
#include "gfxhost_pica.h"
#include "../../src/pica/pica.h"
#include "../../src/pica/vulkan/vk.h"

// ---- guest memory: VRAM 0x18000000 (6 MB), FCRAM 0x20000000 (256 MB, the New 3DS size; untouched pages stay unbacked)
enum { VRAM = 0x18000000u, VRAM_SIZE = 6u << 20, FCRAM = 0x20000000u, FCRAM_SIZE = 256u << 20 };
static uint8_t *vram, *fcram;
static uint8_t *G(uint32_t a)
{
    if (a >= VRAM && a - VRAM < VRAM_SIZE)
        return vram + (a - VRAM);
    if (a >= FCRAM && a - FCRAM < FCRAM_SIZE)
        return fcram + (a - FCRAM);
    return NULL;
}
static uint8_t *m_span(void *u, uint32_t a, uint32_t len)
{
    (void)u;
    uint8_t *p = len ? G(a) : NULL;
    return p && G(a + len - 1) == p + len - 1 ? p : NULL;
}
static void m_read(void *u, uint32_t a, void *dst, uint32_t len)
{
    (void)u;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t *p = G(a + i);
        ((uint8_t *)dst)[i] = p ? *p : 0;
    }
}
static void m_write(void *u, uint32_t a, const void *src, uint32_t len)
{
    (void)u;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t *p = G(a + i);
        if (p)
            *p = ((const uint8_t *)src)[i];
    }
}

// ---- LZ4 block format (decode; the fixture writer emits literal-only blocks) --------------------------------------
static int lz4_decode(const uint8_t *s, size_t sn, uint8_t *d, size_t dn)
{
    size_t i = 0, o = 0;
    while (i < sn) {
        unsigned tok = s[i++];
        size_t lit = tok >> 4, b;
        if (lit == 15)
            do {
                if (i >= sn)
                    return -1;
                b = s[i++];
                lit += b;
            } while (b == 255);
        if (lit > sn - i || lit > dn - o)
            return -1;
        memcpy(d + o, s + i, lit);
        i += lit;
        o += lit;
        if (i == sn)
            break;   // the last sequence has literals only
        if (sn - i < 2)
            return -1;
        size_t off = s[i] | (size_t)s[i + 1] << 8, ml = (tok & 15) + 4;
        i += 2;
        if (!off || off > o)
            return -1;
        if ((tok & 15) == 15)
            do {
                if (i >= sn)
                    return -1;
                b = s[i++];
                ml += b;
            } while (b == 255);
        if (ml > dn - o)
            return -1;
        for (size_t k = 0; k < ml; k++, o++)
            d[o] = d[o - off];
    }
    return o == dn ? 0 : -1;
}

// ---- the panel's reading of a screen (as the recorder hashes it) --------------------------------------------------
static const uint32_t SW[2] = {400, 320}, SH = 240;
static uint32_t bpp_of(uint32_t f) { return (f & 7) == 0 ? 4 : (f & 7) == 1 ? 3 : 2; }
static void decode(uint32_t f, const uint8_t *b, uint8_t o[4])
{
    uint32_t v = b[0] | (uint32_t)b[1] << 8;
    switch (f & 7) {
    case 0: o[0] = b[3], o[1] = b[2], o[2] = b[1], o[3] = b[0]; break;
    case 1: o[0] = b[2], o[1] = b[1], o[2] = b[0], o[3] = 255; break;
    case 2:
        o[0] = (uint8_t)((v >> 11 & 31) << 3 | (v >> 11 & 31) >> 2), o[1] = (uint8_t)((v >> 5 & 63) << 2 | (v >> 5 & 63) >> 4);
        o[2] = (uint8_t)((v & 31) << 3 | (v & 31) >> 2), o[3] = 255;
        break;
    case 3:
        o[0] = (uint8_t)((v >> 11 & 31) << 3 | (v >> 11 & 31) >> 2), o[1] = (uint8_t)((v >> 6 & 31) << 3 | (v >> 6 & 31) >> 2);
        o[2] = (uint8_t)((v >> 1 & 31) << 3 | (v >> 1 & 31) >> 2), o[3] = v & 1 ? 255 : 0;
        break;
    default:
        o[0] = (uint8_t)((v >> 12 & 15) * 17), o[1] = (uint8_t)((v >> 8 & 15) * 17), o[2] = (uint8_t)((v >> 4 & 15) * 17);
        o[3] = (uint8_t)((v & 15) * 17);
        break;
    }
}
static uint64_t fnv64(const uint8_t *d, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ d[i]) * 0x100000001b3ull;
    return h;
}
// out: SW[s] x SH x 4
static void panel(gfxhost_pica *p, uint32_t s, uint32_t addr, uint32_t fmt, uint32_t stride, uint32_t black,
                  uint8_t *out)
{
    uint32_t w = SW[s], bpp = bpp_of(fmt);
    memset(out, 0, (size_t)w * SH * 4);
    if (black || !addr)
        return;
    if (!stride)
        stride = SH * bpp;
    if (p)
        gfxhost_pica_sync(p, addr, stride * w, 0);
    for (uint32_t x = 0; x < w; x++)
        for (uint32_t y = 0; y < SH; y++) {
            uint32_t off = x * stride + (SH - 1 - y) * bpp;
            if (off + bpp > stride * w)
                continue;
            uint8_t px[4] = {0, 0, 0, 0}, *m = G(addr + off);
            if (m && G(addr + off + bpp - 1) == m + bpp - 1)
                decode(fmt, m, px);
            memcpy(out + ((size_t)y * w + x) * 4, px, 4);
        }
}
static int write_ppm(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (size_t i = 0; i < (size_t)w * h; i++)
        fwrite(rgba + i * 4, 1, 3, f);
    return fclose(f);
}
// a P6 PPM of w x h into rgb (w*h*3); 0 or -1
static int read_ppm(const char *path, uint32_t w, uint32_t h, uint8_t *rgb)
{
    FILE *f = fopen(path, "rb");
    unsigned fw, fh, mx;
    if (!f)
        return -1;
    int ok = fscanf(f, "P6 %u %u %u", &fw, &fh, &mx) == 3 && fw == w && fh == h && mx == 255 && fgetc(f) != EOF &&
             fread(rgb, 1, (size_t)w * h * 3, f) == (size_t)w * h * 3;
    fclose(f);
    return ok ? 0 : -1;
}

// ---- the fixture: two exact frames and a third whose hash is off by one -----------------------------------------
static void put32(FILE *f, uint32_t v) { uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; fwrite(b, 1, 4, f); }
static uint8_t *fx;
static size_t fxn, fxcap;
static void fx_u8(uint8_t v) { if (fxn == fxcap) fx = realloc(fx, fxcap = fxcap * 2 + 4096); fx[fxn++] = v; }
static void fx_u32(uint32_t v) { for (int i = 0; i < 4; i++) fx_u8((uint8_t)(v >> 8 * i)); }
static void fx_rec(uint8_t kind, const uint32_t *w, int n) { fx_u8(kind); for (int i = 0; i < n; i++) fx_u32(w[i]); }
static void fx_bytes(const uint8_t *d, size_t n) { for (size_t i = 0; i < n; i++) fx_u8(d[i]); }
// one chunk: the raw bytes as a literal-only LZ4 block
static void fx_chunk(FILE *f)
{
    put32(f, (uint32_t)fxn);
    size_t lit = fxn, ext = lit >= 15 ? (lit - 15) / 255 + 1 : 0;
    put32(f, (uint32_t)(1 + ext + lit));
    fputc(lit >= 15 ? 0xF0 : (int)(lit << 4), f);
    if (lit >= 15) {
        size_t r = lit - 15;
        for (; r >= 255; r -= 255)
            fputc(255, f);
        fputc((int)r, f);
    }
    fwrite(fx, 1, fxn, f);
    fxn = 0;
}
static void fx_frame(uint64_t frame, const uint32_t scr[2][4], const uint64_t hash[2])
{
    fx_u8(9);
    fx_u32((uint32_t)frame), fx_u32((uint32_t)(frame >> 32)), fx_u32(1);
    for (int s = 0; s < 2; s++) {
        for (int k = 0; k < 4; k++)
            fx_u32(scr[s][k]);
        fx_u32((uint32_t)hash[s]), fx_u32((uint32_t)(hash[s] >> 32));
    }
}
static int write_fixture(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return 2;
    fwrite("PICAREC1", 1, 8, f);
    put32(f, 1), put32(f, 4096);
    enum { TOP = VRAM, BOT = VRAM + 0x100000, OUT = VRAM + 0x200000, LIST = FCRAM };
    const uint32_t tstride = SH * 4, bstride = SH * 3, fill = 0xFF336699u;
    // frame 1: the top buffer filled (RGBA8), a CPU-written RGB8 pattern in one 4 KiB run of the bottom buffer, and
    // a command list that only writes registers (a viewport word, the end-of-list interrupt request)
    uint32_t fb0[] = {0, 0, TOP, 0, tstride, 0}, fb1[] = {1, 0, BOT, 0, bstride, 1};
    fx_rec(7, fb0, 6), fx_rec(7, fb1, 6);
    uint32_t fl[] = {TOP, TOP + tstride * 400, fill, 4};
    fx_rec(3, fl, 4);
    uint8_t pat[4096];
    for (int i = 0; i < 4096; i++)
        pat[i] = (uint8_t)(i * 7 + (i >> 5));
    uint32_t wr[] = {BOT + 0x8000, sizeof pat};
    fx_rec(1, wr, 2), fx_bytes(pat, sizeof pat);
    uint32_t list[] = {0x00450000u, 0x000F0041u, 0x12345678u, 0x000F0010u};
    uint32_t wl[] = {LIST, sizeof list};
    fx_rec(1, wl, 2), fx_bytes((const uint8_t *)list, sizeof list);   // (little-endian host)
    uint32_t ls[] = {LIST, sizeof list};
    fx_rec(2, ls, 2);
    // the expected pictures, from this file's own model of memory
    static uint8_t img[400 * 240 * 4];
    uint8_t *save_v = vram, *save_f = fcram;
    vram = calloc(1, VRAM_SIZE), fcram = calloc(1, FCRAM_SIZE);
    for (uint32_t a = TOP; a < TOP + tstride * 400; a += 4)
        memcpy(G(a), &fill, 4);
    memcpy(G(BOT + 0x8000), pat, sizeof pat);
    // the list's colour target: one 8x8 RGBA8 tile at the top of the filled buffer, exact
    uint64_t th = fnv64(G(TOP), 8 * 8 * 4);
    uint32_t tg[] = {TOP, 0, 8, 8, (uint32_t)th, (uint32_t)(th >> 32)};
    fx_rec(10, tg, 6);
    uint32_t scr[2][4] = {{TOP, 0, tstride, 0}, {BOT, 1, bstride, 0}};
    uint64_t h[2];
    panel(NULL, 0, TOP, 0, tstride, 0, img), h[0] = fnv64(img, 400 * 240 * 4);
    panel(NULL, 1, BOT, 1, bstride, 0, img), h[1] = fnv64(img, 320 * 240 * 4);
    fx_frame(1, scr, h), fx_chunk(f);
    // frame 2: the filled buffer (uniform, so tiled = linear) through a display transfer into OUT, RGBA8 to RGBA8,
    // and the top screen moved to OUT through the LCD registers (gsp offsets: top framebuffer A left 0x400468,
    // format 0x400470, stride 0x400490)
    uint32_t dims = 240u | 400u << 16, xf[] = {TOP, OUT, dims, dims, 0};
    fx_rec(4, xf, 5);
    uint32_t r1[] = {0x400468, OUT}, r2[] = {0x400470, 0}, r3[] = {0x400490, tstride};
    fx_rec(8, r1, 2), fx_rec(8, r2, 2), fx_rec(8, r3, 2);
    for (uint32_t a = OUT; a < OUT + tstride * 400; a += 4)
        memcpy(G(a), &fill, 4);
    scr[0][0] = OUT;
    panel(NULL, 0, OUT, 0, tstride, 0, img), h[0] = fnv64(img, 400 * 240 * 4);
    fx_frame(2, scr, h), fx_chunk(f);
    // frame 3: the bottom screen's hash off by one: the first differing frame; and the same tile again with its pixels,
    // one of them 8 greener: the first differing target (1 px, max channel diff 8)
    uint8_t tile[8 * 8 * 4];
    memcpy(tile, G(TOP), sizeof tile);
    tile[2] = (uint8_t)(tile[2] + 8);   // RGBA8 is stored A, B, G, R: G 0x33 -> 0x3b
    th = fnv64(tile, sizeof tile);
    tg[4] = (uint32_t)th, tg[5] = (uint32_t)(th >> 32);
    fx_rec(11, tg, 6), fx_bytes(tile, sizeof tile);
    h[1] ^= 1;
    fx_frame(3, scr, h), fx_chunk(f);
    free(vram), free(fcram);
    vram = save_v, fcram = save_f;
    free(fx);
    printf("pica_replay: fixture %s written\n", path);
    return fclose(f) ? 2 : 0;
}

// ---- colour targets (TARGET / TARGETPX records) ---------------------------------------------------------------------
// colour buffer format (GPUREG_COLORBUFFER_FORMAT 16-18: 0 RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4) as the LCD
// format decode() takes (2 RGB565, 3 RGB5A1)
static uint32_t cb_lcd(uint32_t f) { return f == 2 ? 3 : f == 3 ? 2 : f; }
// the byte offset of pixel (x, y) in an 8x8-tiled buffer w pixels wide (Morton order inside a tile)
static size_t tiled_off(uint32_t x, uint32_t y, uint32_t w, uint32_t bpp)
{
    uint32_t m = 0;
    for (int b = 0; b < 3; b++)
        m |= ((x >> b) & 1) << (2 * b) | ((y >> b) & 1) << (2 * b + 1);
    return ((size_t)((y >> 3) * (w >> 3) + (x >> 3)) * 64 + m) * bpp;
}
typedef struct {
    uint64_t px, maxd;
    uint32_t x0, y0, x1, y1;
} tdiff;
// pixels of two tiled buffers that differ: how many, the largest 8-bit channel difference, their bounding box
static tdiff target_diff(const uint8_t *a, const uint8_t *b, uint32_t f, uint32_t w, uint32_t h)
{
    tdiff d = {0, 0, UINT32_MAX, UINT32_MAX, 0, 0};
    uint32_t bpp = bpp_of(f), lf = cb_lcd(f);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            size_t o = tiled_off(x, y, w, bpp);
            if (!memcmp(a + o, b + o, bpp))
                continue;
            uint8_t pa[4], pb[4];
            decode(lf, a + o, pa), decode(lf, b + o, pb);
            for (int c = 0; c < 4; c++) {
                uint64_t dd = (uint64_t)abs(pa[c] - pb[c]);
                d.maxd = dd > d.maxd ? dd : d.maxd;
            }
            d.px++;
            d.x0 = x < d.x0 ? x : d.x0, d.y0 = y < d.y0 ? y : d.y0;
            d.x1 = x > d.x1 ? x : d.x1, d.y1 = y > d.y1 ? y : d.y1;
        }
    return d;
}
// a tiled colour buffer as an upright RGB picture (buffer row 0 at the bottom)
static int write_target_ppm(const char *path, const uint8_t *t, uint32_t f, uint32_t w, uint32_t h)
{
    uint8_t *rgba = malloc((size_t)w * h * 4);
    if (!rgba)
        return 1;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            decode(cb_lcd(f), t + tiled_off(x, y, w, bpp_of(f)), rgba + ((size_t)(h - 1 - y) * w + x) * 4);
    int r = write_ppm(path, rgba, w, h);
    free(rgba);
    return r;
}

// ---- replay ---------------------------------------------------------------------------------------------------------
typedef struct {
    uint64_t writes, write_bytes, lists, fills, xfers, copies, dmas, fbs, regs;
} counts;
static const char *KIND[] = {"?", "write", "list", "fill", "xfer", "copy", "dma", "fb", "reg", "frame", "target", "targetpx"};

static uint32_t rd32(const uint8_t *b) { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }
static int in(uint32_t a, uint32_t lo, uint64_t len) { return a >= lo && (uint64_t)a - lo < len; }
// the bytes a display transfer reads (in = 1) or writes, from its dims and the format bits (flags 8-10 in, 12-14 out)
static uint64_t xfer_len(uint32_t dims, uint32_t flags, int in_side)
{
    uint32_t f = in_side ? flags >> 8 & 7 : flags >> 12 & 7;
    return (uint64_t)(dims & 0xFFFF) * (dims >> 16) * bpp_of(f);
}

static void regs_dump(const gfxhost_pica *p)
{
    int n = 0;
    printf("pica_replay:   registers (non-zero, index=value):");
    for (uint32_t i = 0; i < PICA_REGS; i++)
        if (p->regs[i]) {
            printf("%s%03x=%08x", n++ % 8 ? " " : "\n    ", i, p->regs[i]);
        }
    printf("\n");
}

int main(int argc, char **argv)
{
    const char *file = NULL, *dump = NULL, *shots = NULL;
    uint64_t max_frames = UINT64_MAX;
    long expect = -1, expect_target = -1;
    int resync = 0;
    int spec = 0, quiet = 0, watching = 0;
    uint32_t watch = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--write-fixture") && i + 1 < argc)
            return write_fixture(argv[i + 1]);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
            max_frames = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc)
            dump = argv[++i];
        else if (!strcmp(argv[i], "--ref-shots") && i + 1 < argc)
            shots = argv[++i];
        else if (!strcmp(argv[i], "--expect-first-diff") && i + 1 < argc)
            expect = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--expect-target-diff") && i + 1 < argc)
            expect_target = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--resync"))
            resync = 1;
        else if (!strcmp(argv[i], "--watch") && i + 1 < argc)
            watch = (uint32_t)strtoul(argv[++i], NULL, 0), watching = 1;
        else if (!strcmp(argv[i], "--spec"))
            spec = 1;
        else if (!strcmp(argv[i], "--quiet"))
            quiet = 1;
        else if (argv[i][0] != '-' && !file)
            file = argv[i];
        else {
            fprintf(stderr, "usage: pica_replay <file> [--frames N] [--dump DIR] [--ref-shots DIR] [--spec] [--quiet] "
                            "[--expect-first-diff F] [--expect-target-diff F] [--watch ADDR] [--resync] | "
                            "--write-fixture <file>\n");
            return 2;
        }
    }
    if (!file)
        return fprintf(stderr, "pica_replay: no recording given\n"), 2;
    FILE *f = fopen(file, "rb");
    uint8_t hdr[16];
    if (!f || fread(hdr, 1, 16, f) != 16 || memcmp(hdr, "PICAREC1", 8) || rd32(hdr + 8) != 1) {
        fprintf(stderr, "pica_replay: %s: not a PICAREC1 v1 recording (%s)\n", file, f ? "header" : strerror(errno));
        return 2;
    }
    vram = calloc(1, VRAM_SIZE);
    fcram = calloc(1, FCRAM_SIZE);
    if (!vram || !fcram)
        return 2;
    if (setup()) {
        printf("pica_replay: SKIP (no Vulkan 1.3 device)\n");
        return 77;
    }
    {
        VkPhysicalDeviceDriverProperties dp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp};
        vkGetPhysicalDeviceProperties2(phys, &p2);
        printf("pica_replay: driver %s %s, scale 1, %s fragment form\n", dp.driverName, dp.driverInfo,
               spec ? "specialised" : "generic");
    }
    gfxhost_pica_desc d = {.size = sizeof d, .mem = {.size = sizeof d.mem, .span = m_span, .read = m_read,
                                                     .write = m_write}};
    gfxhost_pica *p = gfxhost_pica_create(&d);
    pica_vk_cfg cfg = {.phys = phys, .dev = dev, .queue = queue, .qfam = qfam, .scale = 1, .spec_constants = spec,
                       .compile = compile};
    pica_vk *v = p ? pica_vk_create(&cfg) : NULL;
    if (!v)
        return fprintf(stderr, "pica_replay: renderer create failed\n"), 2;
    pica_vk_attach(p, v);

    counts all = {0}, fr = {0};
    uint64_t frames = 0, exact = 0, scr_exact[2] = {0, 0}, first_diff = 0, lcd_diff = 0, shot_frames = 0, last_frame = 0;
    int first_screens = 0;
    // TARGET records: lists checked / differing (TARGETPX: with pixels), the first differing one's frame, frames whose
    // picture differs with every list exact (pic_only) or the reverse (tgt_only); per frame: differing lists and the
    // first of them; the draws (counted within the frame) the last list made
    uint64_t tgt = 0, tgt_bad = 0, tgt_first = 0, tgt_px = 0, tgt_px_bad = 0, pic_only = 0, tgt_only = 0;
    uint64_t fr_tgt_bad = 0, fr_tgt_list = 0, ld0 = 0, ld1 = 0;
    uint8_t *raw = NULL, *comp = NULL, *img = malloc(400 * 240 * 4), *ref = malloc(400 * 240 * 3);
    size_t raw_cap = 0, comp_cap = 0;
    int err = 0, done = 0;
    gfxhost_pica_stats st0 = {.size = sizeof st0};
    while (!done && !err) {
        uint8_t ch[8];
        size_t got = fread(ch, 1, 8, f);
        if (got == 0)
            break;
        uint32_t rn = rd32(ch), cn = rd32(ch + 4);
        if (got != 8 || rn > (256u << 20) || cn > (256u << 20)) {
            fprintf(stderr, "pica_replay: bad chunk header\n"), err = 1;
            break;
        }
        if (rn > raw_cap)
            raw = realloc(raw, raw_cap = rn);
        if (cn > comp_cap)
            comp = realloc(comp, comp_cap = cn);
        if (fread(comp, 1, cn, f) != cn) {
            fprintf(stderr, "pica_replay: truncated chunk (a recording cut short; frames up to here count)\n");
            break;
        }
        if (lz4_decode(comp, cn, raw, rn)) {
            fprintf(stderr, "pica_replay: bad LZ4 block\n"), err = 1;
            break;
        }
        for (size_t i = 0; i < rn && !err && !done;) {
            uint8_t k = raw[i++];
            const uint8_t *w = raw + i;
#define NEED(n) if (rn - i < (size_t)(n)) { fprintf(stderr, "pica_replay: short %s record\n", k < 12 ? KIND[k] : "?"); err = 1; break; }
            if (watching && k >= 1 && k <= 8) {
                int hit = 0;
                if ((k == 1 || k == 6) && rn - i >= 8)
                    hit = in(watch, rd32(w), rd32(w + 4));
                else if (k == 3 && rn - i >= 16)
                    hit = in(watch, rd32(w), (uint64_t)rd32(w + 4) - rd32(w));
                else if (k == 4 && rn - i >= 20)
                    hit = in(watch, rd32(w), xfer_len(rd32(w + 8), rd32(w + 16), 1)) ? 2 :
                          in(watch, rd32(w + 4), xfer_len(rd32(w + 12), rd32(w + 16), 0));
                else if (k == 5 && rn - i >= 20)
                    hit = in(watch, rd32(w), rd32(w + 8)) ? 2 : in(watch, rd32(w + 4), rd32(w + 8));
                else if (k == 7 && rn - i >= 24)
                    hit = rd32(w + 8) == watch || rd32(w + 12) == watch;
                if (hit)
                    printf("pica_replay: watch frame %llu: %s%s %08x %08x %08x %08x %08x\n",
                           (unsigned long long)last_frame + 1, KIND[k], hit == 2 ? " (reads)" : "", rd32(w),
                           rn - i >= 8 ? rd32(w + 4) : 0, rn - i >= 12 ? rd32(w + 8) : 0, rn - i >= 16 ? rd32(w + 12) : 0,
                           rn - i >= 20 ? rd32(w + 16) : 0);
            }
            switch (k) {
            case 1: case 6: {
                NEED(8);
                uint32_t a = rd32(w), n = rd32(w + 4);
                NEED(8 + (size_t)n);
                gfxhost_pica_sync(p, a, n, 1);
                m_write(NULL, a, w + 8, n);
                if (k == 1)
                    fr.writes++, fr.write_bytes += n;
                else
                    fr.dmas++;
                i += 8 + n;
                break;
            }
            case 2: {
                NEED(8);
                gfxhost_pica_stats sl = {.size = sizeof sl};
                gfxhost_pica_get_stats(p, &sl);
                ld0 = sl.draws - st0.draws;
                gfxhost_pica_run_list(p, rd32(w), rd32(w + 4));
                gfxhost_pica_get_stats(p, &sl);
                ld1 = sl.draws - st0.draws;
                fr.lists++, i += 8;
                break;
            }
            case 10: case 11: {
                // the colour buffer the last list drew into, as the recorder's GPU left it (hash; TARGETPX: the bytes)
                NEED(24);
                uint32_t ta = rd32(w), tf = rd32(w + 4) & 7, tw = rd32(w + 8), th = rd32(w + 12);
                uint64_t want = rd32(w + 16) | (uint64_t)rd32(w + 20) << 32;
                size_t tn = (size_t)tw * th * bpp_of(tf);
                if (k == 11)
                    NEED(24 + tn);
                const uint8_t *ref_px = k == 11 ? w + 24 : NULL;
                gfxhost_pica_sync(p, ta, (uint32_t)tn, 0);
                uint8_t *tm = m_span(NULL, ta, (uint32_t)tn);
                uint64_t have = tm ? fnv64(tm, tn) : 0;
                tgt++, tgt_px += k == 11;
                if (have != want) {
                    tgt_bad++, tgt_px_bad += k == 11;
                    if (!fr_tgt_bad)
                        fr_tgt_list = fr.lists;
                    fr_tgt_bad++;
                    tdiff dd = {0};
                    if (ref_px && tm)
                        dd = target_diff(tm, ref_px, tf, tw, th);
                    if (!tgt_first || (ref_px && (resync || !quiet))) {
                        printf("pica_replay: %s frame %llu list %llu (draws %llu-%llu of the frame): target %08x format %u "
                               "%ux%u",
                               tgt_first ? "target diff" : "FIRST TARGET DIFF", (unsigned long long)last_frame + 1,
                               (unsigned long long)fr.lists, (unsigned long long)ld0 + 1, (unsigned long long)ld1, ta,
                               tf, tw, th);
                        if (ref_px && tm)
                            printf(": %llu px differ, max channel diff %llu, box x %u-%u y %u-%u\n",
                                   (unsigned long long)dd.px, (unsigned long long)dd.maxd, dd.x0, dd.x1, dd.y0, dd.y1);
                        else
                            printf(" (hash only; FLYBOY_PICA_TARGETS=<first>-<last> records pixels)\n");
                    }
                    if (!tgt_first) {
                        tgt_first = last_frame + 1;
                        regs_dump(p);
                        if (dump && ref_px && tm) {
                            char sp[512];
                            snprintf(sp, sizeof sp, "%s/target-%llu-%llu-ours.ppm", dump, (unsigned long long)tgt_first,
                                     (unsigned long long)fr.lists);
                            write_target_ppm(sp, tm, tf, tw, th);
                            snprintf(sp, sizeof sp, "%s/target-%llu-%llu-ref.ppm", dump, (unsigned long long)tgt_first,
                                     (unsigned long long)fr.lists);
                            write_target_ppm(sp, ref_px, tf, tw, th);
                        }
                    }
                    if (resync && ref_px && tm) {
                        // the recorder's pixels from here on, so each later list is judged on its own
                        gfxhost_pica_sync(p, ta, (uint32_t)tn, 1);
                        m_write(NULL, ta, ref_px, (uint32_t)tn);
                    }
                }
                i += 24 + (ref_px ? tn : 0);
                break;
            }
            case 3: NEED(16); gfxhost_pica_memory_fill(p, rd32(w), rd32(w + 4), rd32(w + 8), rd32(w + 12)); fr.fills++; i += 16; break;
            case 4:
                NEED(20);
                gfxhost_pica_display_transfer(p, rd32(w), rd32(w + 4), rd32(w + 8), rd32(w + 12), rd32(w + 16));
                fr.xfers++, i += 20;
                break;
            case 5:
                NEED(20);
                gfxhost_pica_texture_copy(p, rd32(w), rd32(w + 4), rd32(w + 8), rd32(w + 12), rd32(w + 16));
                fr.copies++, i += 20;
                break;
            case 7:
                NEED(24);
                gfxhost_pica_set_framebuffer(p, rd32(w), rd32(w + 4), rd32(w + 8), rd32(w + 12), rd32(w + 16), rd32(w + 20));
                fr.fbs++, i += 24;
                break;
            case 8: NEED(8); gfxhost_pica_write_ext(p, rd32(w), rd32(w + 4)); fr.regs++; i += 8; break;
            case 9: {
                NEED(12 + 2 * 24);
                uint64_t frame = rd32(w) | (uint64_t)rd32(w + 4) << 32;
                uint32_t scale = rd32(w + 8);
                int bad = 0;
                char line[256];
                size_t ln = 0;
                for (uint32_t s = 0; s < 2; s++) {
                    const uint8_t *e = w + 12 + s * 24;
                    uint32_t addr = rd32(e), fmt = rd32(e + 4), stride = rd32(e + 8), black = rd32(e + 12);
                    uint64_t want = rd32(e + 16) | (uint64_t)rd32(e + 20) << 32;
                    gfxhost_pica_fb lfb;
                    if (!gfxhost_pica_framebuffer(p, s, &lfb) && addr && (lfb.left != addr || (lfb.format & 7) != fmt))
                        lcd_diff++;
                    panel(p, s, addr, fmt, stride, black, img);
                    uint64_t have = fnv64(img, (size_t)SW[s] * SH * 4);
                    if (have != want)
                        bad |= 1 << s;
                    char sp[512];
                    int shot = 0;
                    if (shots) {
                        snprintf(sp, sizeof sp, "%s/shot-%llu-%u.ppm", shots, (unsigned long long)frame, s);
                        shot = !read_ppm(sp, SW[s], SH, ref);
                    }
                    if (shot) {
                        uint64_t diffpx = 0;
                        double se = 0;
                        for (size_t q = 0; q < (size_t)SW[s] * SH; q++) {
                            int dpx = 0;
                            for (int c = 0; c < 3; c++) {
                                int dd = img[q * 4 + c] - ref[q * 3 + c];
                                se += (double)dd * dd;
                                dpx |= dd != 0;
                            }
                            diffpx += dpx;
                        }
                        double mse = se / ((double)SW[s] * SH * 3);
                        ln += (size_t)snprintf(line + ln, sizeof line - ln, " s%u: %llu px differ, PSNR %s%.1f dB;", s,
                                               (unsigned long long)diffpx, mse ? "" : ">", mse ? 10 * log10(255.0 * 255 / mse) : 99.0);
                        shot_frames += s == 1;
                    }
                    if (dump && (shot || ((have != want) && !first_diff))) {
                        snprintf(sp, sizeof sp, "%s/replay-%llu-%u.ppm", dump, (unsigned long long)frame, s);
                        write_ppm(sp, img, SW[s], SH);
                    }
                }
                frames++;
                exact += !bad;
                pic_only += bad && tgt && !fr_tgt_bad, tgt_only += !bad && fr_tgt_bad;
                scr_exact[0] += !(bad & 1), scr_exact[1] += !(bad & 2);
                if (ln)
                    printf("pica_replay: frame %llu shots:%s\n", (unsigned long long)frame, line);
                if (bad && !first_diff) {
                    first_diff = frame, first_screens = bad;
                    gfxhost_pica_stats st = {.size = sizeof st};
                    gfxhost_pica_get_stats(p, &st);
                    printf("pica_replay: FIRST DIFF frame %llu (recorded at scale %u): screen%s%s%s\n",
                           (unsigned long long)frame, scale, bad & 1 ? " top" : "", bad & 2 ? " bottom" : "",
                           bad == 3 ? " (both)" : "");
                    printf("pica_replay:   this frame: %llu lists, %llu draws, %llu writes (%llu bytes), %llu fills, "
                           "%llu transfers, %llu copies, %llu dma, %llu lcd, %llu regs\n",
                           (unsigned long long)fr.lists, (unsigned long long)(st.draws - st0.draws),
                           (unsigned long long)fr.writes, (unsigned long long)fr.write_bytes,
                           (unsigned long long)fr.fills, (unsigned long long)fr.xfers, (unsigned long long)fr.copies,
                           (unsigned long long)fr.dmas, (unsigned long long)fr.fbs, (unsigned long long)fr.regs);
                    for (uint32_t s = 0; s < 2; s++) {
                        gfxhost_pica_fb lfb;
                        if (!gfxhost_pica_framebuffer(p, s, &lfb))
                            printf("pica_replay:   lcd %u: left %08x stride %u format %x (active %u)\n", s, lfb.left,
                                   lfb.stride, lfb.format, lfb.active);
                    }
                    regs_dump(p);
                } else if (!quiet && bad)
                    printf("pica_replay: frame %llu differs (%s); %llu of its %llu lists differ, the first list %llu\n",
                           (unsigned long long)frame, bad == 3 ? "both" : bad & 1 ? "top" : "bottom",
                           (unsigned long long)fr_tgt_bad, (unsigned long long)fr.lists,
                           (unsigned long long)fr_tgt_list);
                fr_tgt_bad = 0, fr_tgt_list = 0;
                all.writes += fr.writes, all.write_bytes += fr.write_bytes, all.lists += fr.lists, all.fills += fr.fills;
                all.xfers += fr.xfers, all.copies += fr.copies, all.dmas += fr.dmas, all.fbs += fr.fbs, all.regs += fr.regs;
                memset(&fr, 0, sizeof fr);
                gfxhost_pica_get_stats(p, &st0);
                last_frame = frame;
                if (frames >= max_frames)
                    done = 1;
                i += 12 + 2 * 24;
                break;
            }
            default:
                fprintf(stderr, "pica_replay: unknown record kind %u at chunk byte %zu\n", k, i - 1);
                err = 1;
            }
#undef NEED
        }
    }
    fclose(f);
    gfxhost_pica_stats st = {.size = sizeof st};
    gfxhost_pica_get_stats(p, &st);
    pica_vk_stats vs;
    pica_vk_get_stats(v, &vs);
    printf("pica_replay: %llu frames compared (last %llu), %llu exact (top %llu, bottom %llu), first diff %s%llu%s; %llu lists, %llu draws "
           "(%llu CPU vertex, %llu skipped), %llu pipelines, %llu writes (%llu MB), %llu transfers, %llu copies, "
           "%llu lcd-state mismatches%s\n",
           (unsigned long long)frames, (unsigned long long)last_frame, (unsigned long long)exact,
           (unsigned long long)scr_exact[0], (unsigned long long)scr_exact[1],
           first_diff ? "frame " : "", (unsigned long long)first_diff,
           first_diff ? (first_screens == 3 ? " (both screens)" : first_screens & 1 ? " (top)" : " (bottom)") : " (none)",
           (unsigned long long)st.lists, (unsigned long long)st.draws, (unsigned long long)vs.draws_cpu_vs,
           (unsigned long long)vs.skipped, (unsigned long long)vs.pipelines, (unsigned long long)all.writes,
           (unsigned long long)(all.write_bytes >> 20), (unsigned long long)st.transfers, (unsigned long long)st.copies,
           (unsigned long long)lcd_diff, shot_frames ? " (shot frames above)" : "");
    if (tgt)
        printf("pica_replay: targets: %llu lists checked, %llu differ (with pixels: %llu of %llu), first in frame %llu; "
               "frames differing with every list exact %llu, frames exact with a list differing %llu%s\n",
               (unsigned long long)tgt, (unsigned long long)tgt_bad, (unsigned long long)tgt_px_bad,
               (unsigned long long)tgt_px, (unsigned long long)tgt_first, (unsigned long long)pic_only,
               (unsigned long long)tgt_only, resync ? " (resync on)" : "");
    pica_vk_destroy(v);
    gfxhost_pica_destroy(p);
    teardown();
    free(raw), free(comp), free(img), free(ref), free(vram), free(fcram);
    if (err)
        return 2;
    if (expect >= 0 || expect_target >= 0) {
        int ok = (expect < 0 || (uint64_t)expect == first_diff) &&
                 (expect_target < 0 || (uint64_t)expect_target == tgt_first);
        printf("pica_replay: %s (first diff %llu, expected %ld; first target diff %llu, expected %ld)\n",
               ok ? "PASS" : "FAIL", (unsigned long long)first_diff, expect, (unsigned long long)tgt_first,
               expect_target);
        return ok ? 0 : 1;
    }
    printf("pica_replay: %s\n", first_diff ? "DIFF" : "EXACT");
    return first_diff ? 1 : 0;
}
