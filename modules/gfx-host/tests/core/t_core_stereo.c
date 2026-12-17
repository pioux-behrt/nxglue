// 3D display output's packing math (stereo_pack.c; VR V1 S1 + the S6 pack-math tests): the halves (exact, odd sizes),
// the draws of a present (off = the mono present, SBS / TB / swap, a letterboxed game rect, frame-sequential parity),
// the parallax rule, the exact pixel mapping of the CPU reference, and the packed-frame checker: a packed frame's halves
// differ by the expected disparity (and not at all with separation 0). No GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stereo_pack.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define FEQ(a, b) (fabsf((float)(a) - (float)(b)) < 1e-4f)

static void halves(void) {
    int x, y, w, h;
    stereo_half(STEREO_SBS, 1920, 1080, 0, &x, &y, &w, &h);
    CHECK(x == 0 && y == 0 && w == 960 && h == 1080);
    stereo_half(STEREO_SBS, 1920, 1080, 1, &x, &y, &w, &h);
    CHECK(x == 960 && y == 0 && w == 960 && h == 1080);
    stereo_half(STEREO_SBS, 1921, 1081, 0, &x, &y, &w, &h);   // (odd: slot 0 the floor, slot 1 the rest, no gap)
    CHECK(x == 0 && w == 960 && h == 1081);
    stereo_half(STEREO_SBS, 1921, 1081, 1, &x, &y, &w, &h);
    CHECK(x == 960 && w == 961 && h == 1081);
    stereo_half(STEREO_TB, 1280, 720, 0, &x, &y, &w, &h);
    CHECK(x == 0 && y == 0 && w == 1280 && h == 360);
    stereo_half(STEREO_TB, 1280, 720, 1, &x, &y, &w, &h);
    CHECK(x == 0 && y == 360 && w == 1280 && h == 360);
    stereo_half(STEREO_TB, 1280, 721, 1, &x, &y, &w, &h);
    CHECK(y == 360 && h == 361);
    stereo_half(STEREO_SEQ, 1280, 800, 1, &x, &y, &w, &h);    // (frame-sequential: the whole window)
    CHECK(x == 0 && y == 0 && w == 1280 && h == 800);
}

static void parallax(void) {
    StereoCfg c = {.mode = STEREO_SBS, .sep = 3, .conv = 5};
    CHECK(FEQ(stereo_parallax(&c, 0), -0.0075f));             // (the defaults: the test plane behind the screen)
    CHECK(FEQ(stereo_parallax(&c, 0.5f), 0));                 // (the convergence plane: zero)
    CHECK(stereo_parallax(&c, 1) > 0);                        // (near: in front, crossed)
    c.sep = 0;
    CHECK(FEQ(stereo_parallax(&c, 0), 0));
    c.sep = 99, c.conv = -4;                                   // (out of range: clamped)
    CHECK(FEQ(stereo_parallax(&c, 1), 10 * STEREO_SEP_UNIT));
    CHECK(FEQ(stereo_parallax(NULL, 1), 0));
}

static void plans(void) {
    StereoPlan p;
    StereoCfg off = {.mode = STEREO_OFF, .sep = 10, .conv = 0, .swap = true};
    CHECK(stereo_plan(&off, 1920, 1080, 240, 0, 1440, 1080, 7, &p) == 1);   // (off: the mono present, untouched)
    CHECK(FEQ(p.vp[0].x, 240) && FEQ(p.vp[0].y, 0) && FEQ(p.vp[0].w, 1440) && FEQ(p.vp[0].h, 1080) && p.du[0] == 0);
    CHECK(stereo_plan(NULL, 1920, 1080, 0, 0, 1920, 1080, 0, &p) == 1 && p.du[0] == 0);
    StereoCfg bad = {.mode = 9};
    CHECK(!stereo_on(&bad) && stereo_plan(&bad, 1920, 1080, 0, 0, 1920, 1080, 0, &p) == 1 && p.du[0] == 0);

    StereoCfg c = {.mode = STEREO_SBS, .sep = 3, .conv = 5};
    float pp = stereo_parallax(&c, STEREO_TEST_INV_Z);
    CHECK(stereo_plan(&c, 1920, 1080, 240, 0, 1440, 1080, 0, &p) == 2);     // (a 4:3 game letterboxed in 16:9)
    CHECK(FEQ(p.vp[0].x, 120) && FEQ(p.vp[0].w, 720) && FEQ(p.vp[0].y, 0) && FEQ(p.vp[0].h, 1080));
    CHECK(FEQ(p.vp[1].x, 960 + 120) && FEQ(p.vp[1].w, 720) && FEQ(p.vp[1].h, 1080));
    CHECK(p.eye[0] == 0 && p.eye[1] == 1 && FEQ(p.du[0], -pp / 2) && FEQ(p.du[1], pp / 2));
    c.swap = true;
    stereo_plan(&c, 1920, 1080, 0, 0, 1920, 1080, 0, &p);
    CHECK(p.eye[0] == 1 && p.eye[1] == 0 && FEQ(p.du[0], pp / 2) && FEQ(p.du[1], -pp / 2));
    CHECK(FEQ(p.vp[0].x, 0) && FEQ(p.vp[0].w, 960) && FEQ(p.vp[1].x, 960) && FEQ(p.vp[1].w, 960));

    StereoCfg t = {.mode = STEREO_TB, .sep = 3, .conv = 5};
    stereo_plan(&t, 1280, 720, 0, 60, 1280, 600, 0, &p);
    CHECK(p.n == 2 && FEQ(p.vp[0].x, 0) && FEQ(p.vp[0].y, 30) && FEQ(p.vp[0].w, 1280) && FEQ(p.vp[0].h, 300));
    CHECK(FEQ(p.vp[1].y, 360 + 30) && FEQ(p.vp[1].h, 300));

    StereoCfg s = {.mode = STEREO_SEQ, .sep = 3, .conv = 5};  // (S4 stub: the eye by parity, the whole rect)
    for (uint64_t n = 0; n < 6; n++) {
        CHECK(stereo_plan(&s, 1280, 800, 0, 0, 1280, 800, n, &p) == 1);
        CHECK(p.eye[0] == (int)(n & 1) && FEQ(p.vp[0].w, 1280) && FEQ(p.du[0], (n & 1) ? pp / 2 : -pp / 2));
    }
    s.swap = true;
    CHECK(stereo_seq_eye(&s, 0) == 1 && stereo_seq_eye(&s, 1) == 0);

    StereoRect hud = stereo_to_half(STEREO_SBS, 1920, 1080, 1, (StereoRect){0, 0, 1920, 1080});   // (a port's HUD layers)
    CHECK(FEQ(hud.x, 960) && FEQ(hud.w, 960) && FEQ(hud.h, 1080));
    hud = stereo_to_half(STEREO_OFF, 1920, 1080, 1, (StereoRect){5, 6, 7, 8});
    CHECK(FEQ(hud.x, 5) && FEQ(hud.y, 6) && FEQ(hud.w, 7) && FEQ(hud.h, 8));
}

// a source whose pixels name their place: R = x low byte, G = x high byte, B = y
static uint8_t *coord_src(int w, int h) {
    uint8_t *s = malloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t *o = s + ((size_t)y * w + x) * 4;
            o[0] = (uint8_t)x, o[1] = (uint8_t)(x >> 8), o[2] = (uint8_t)y, o[3] = 255;
        }
    return s;
}
static int px_x(const uint8_t *d, int W, int X, int Y) { const uint8_t *o = d + ((size_t)Y * W + X) * 4; return o[0] | o[1] << 8; }
static int px_y(const uint8_t *d, int W, int X, int Y) { return d[((size_t)Y * W + X) * 4 + 2]; }

static void exact_mapping(void) {
    uint8_t *src = coord_src(16, 8), dst[16 * 8 * 4];
    StereoCfg c = {.mode = STEREO_SBS, .sep = 0, .conv = 5};
    stereo_pack_cpu(&c, src, 16, 8, dst, 16, 8, 0);            // (each half: the whole image squeezed 2:1; centre 2x + 1)
    int bad = 0;
    for (int Y = 0; Y < 8; Y++)
        for (int X = 0; X < 16; X++) bad += px_x(dst, 16, X, Y) != 2 * (X % 8) + 1 || px_y(dst, 16, X, Y) != Y;
    CHECK(bad == 0);
    c.mode = STEREO_TB;
    stereo_pack_cpu(&c, src, 16, 8, dst, 16, 8, 0);
    bad = 0;
    for (int Y = 0; Y < 8; Y++)
        for (int X = 0; X < 16; X++) bad += px_x(dst, 16, X, Y) != X || px_y(dst, 16, X, Y) != 2 * (Y % 4) + 1;
    CHECK(bad == 0);
    // separation 10, convergence 10: p = -5% of the eye's width: the left eye samples p/2 = 2.5% further right. A 300
    // texel source in a 400 pixel window: no sample on a texel edge
    uint8_t *s2 = coord_src(300, 4), *d2 = malloc(400 * 4 * 4);
    StereoCfg k = {.mode = STEREO_SBS, .sep = 10, .conv = 10};
    stereo_pack_cpu(&k, s2, 300, 4, d2, 400, 4, 0);
    CHECK(px_x(d2, 400, 100, 0) == 158);                      // (left half x 100: u 0.5025 + 0.025 -> 158.25)
    CHECK(px_x(d2, 400, 300, 0) == 143);                      // (right half x 100: u 0.5025 - 0.025 -> 143.25)
    CHECK(px_x(d2, 400, 0, 0) == 8 && px_x(d2, 400, 399, 0) == 291);
    CHECK(px_x(d2, 400, 200, 0) == 0);                        // (right eye's left edge: u < 0 clamped to texel 0)
    k.swap = true;
    stereo_pack_cpu(&k, s2, 300, 4, d2, 400, 4, 0);
    CHECK(px_x(d2, 400, 100, 0) == 143 && px_x(d2, 400, 300, 0) == 158);
    free(src), free(s2), free(d2);
}

// blocky noise (4 x 4 blocks): a texture the checker can lock on
static uint8_t *noise_src(int w, int h, unsigned seed) {
    uint8_t *s = malloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned v = (unsigned)(x / 4) * 73856093u ^ (unsigned)(y / 4) * 19349663u ^ seed;
            v = (v ^ (v >> 13)) * 0x5bd1e995u;
            uint8_t *o = s + ((size_t)y * w + x) * 4;
            o[0] = (uint8_t)v, o[1] = (uint8_t)(v >> 8), o[2] = (uint8_t)(v >> 16), o[3] = 255;
        }
    return s;
}

static void packed_frame_check(int mode, int W, int H, int sep, int conv, bool swap) {
    uint8_t *src = noise_src(W, H, (unsigned)(W * 31 + H)), *dst = malloc((size_t)W * H * 4);
    StereoCfg c = {.mode = mode, .sep = sep, .conv = conv, .swap = swap};
    stereo_pack_cpu(&c, src, W, H, dst, W, H, 0);
    StereoMeasure m;
    int hw;
    stereo_half(mode, W, H, 0, NULL, NULL, &hw, NULL);
    float want = stereo_expected_shift(&c, hw, STEREO_TEST_INV_Z);
    int maxs = (int)fabsf(want) + 8;
    CHECK(stereo_measure(dst, W, H, mode, maxs, 2, &m));
    CHECK(m.size_w == W && m.size_h == H);
    bool ok = sep == 0 ? !m.differ && m.shift == 0 && m.err == 0 : m.differ && fabsf((float)m.shift - want) <= 1.0f && m.err < m.err0;
    if (!ok) printf("  mode %d %dx%d sep %d conv %d swap %d: shift %d want %.2f err %.2f err0 %.2f differ %d\n", mode, W, H,
                    sep, conv, swap, m.shift, want, m.err, m.err0, m.differ);
    CHECK(ok);
    free(src), free(dst);
}


// S3: the output size row's formats, the display mode picked for one, a HiDPI window's logical size, and the aspect:
// a 16:9 game letterboxed in a window of another shape is 16:9 per eye once the display stretches a half back
static void output_sizes(void) {
    int w = -1, h = -1, hz = -1;
    CHECK(!stereo_format_size(STEREO_FMT_AUTO, &w, &h, &hz) && w == -1);
    CHECK(!stereo_format_size(5, &w, &h, &hz) && !stereo_format_size(-1, &w, &h, &hz));
    CHECK(stereo_format_size(STEREO_FMT_1080P60, &w, &h, &hz) && w == 1920 && h == 1080 && hz == 60);
    CHECK(stereo_format_size(STEREO_FMT_720P60, &w, &h, &hz) && w == 1280 && h == 720 && hz == 60);
    CHECK(stereo_format_size(STEREO_FMT_720P120, &w, &h, &hz) && w == 1280 && h == 720 && hz == 120);
    CHECK(stereo_format_size(STEREO_FMT_800P120, &w, &h, &hz) && w == 1280 && h == 800 && hz == 120);
    CHECK(stereo_format_size(STEREO_FMT_1080P60, NULL, NULL, NULL));
    const StereoMode m[] = {{3840, 2160, 60, 1}, {1920, 1080, 50, 1}, {1920, 1080, 59.94f, 1}, {1920, 1080, 60, 2},
                            {1920, 1080, 60.0f, 1}, {1280, 720, 60, 1}, {1280, 720, 119.88f, 1}, {1280, 800, 60, 1}};
    const int n = (int)(sizeof m / sizeof m[0]);
    CHECK(stereo_pick_mode(m, n, 1920, 1080, 60) == 4);      // (exact rate over 59.94; never the density 2 one)
    CHECK(stereo_pick_mode(m, 4, 1920, 1080, 60) == 2);      // (no exact 60: 59.94)
    CHECK(stereo_pick_mode(m, 2, 1920, 1080, 60) == -1);     // (50 Hz only: none)
    CHECK(stereo_pick_mode(m, n, 1280, 720, 120) == 6);
    CHECK(stereo_pick_mode(m, n, 1280, 800, 120) == -1);     // (800p at 60 only: none, the caller keeps the mode)
    CHECK(stereo_pick_mode(NULL, 0, 1280, 720, 60) == -1);
    int lw, lh;
    stereo_logical_size(1920, 1080, 2.0f, &lw, &lh);
    CHECK(lw == 960 && lh == 540);
    stereo_logical_size(1280, 720, 1.25f, &lw, &lh);
    CHECK(lw == 1024 && lh == 576);
    stereo_logical_size(1280, 800, 0.0f, &lw, &lh);          // (unknown density: 1)
    CHECK(lw == 1280 && lh == 800);
    StereoCfg c = {.mode = STEREO_SBS, .sep = 3, .conv = 5};
    StereoPlan p;
    stereo_plan(&c, 1280, 800, 0, 40, 1280, 720, 0, &p);      // (16:10 window, 16:9 game letterboxed)
    CHECK(p.n == 2 && FEQ(p.vp[0].x, 0) && FEQ(p.vp[0].y, 40) && FEQ(p.vp[0].w, 640) && FEQ(p.vp[0].h, 720));
    CHECK(FEQ(p.vp[1].x, 640) && FEQ(p.vp[1].w, 640));
    CHECK(FEQ(p.vp[0].w * 2 / p.vp[0].h, 16.0f / 9.0f) && FEQ(p.vp[1].w * 2 / p.vp[1].h, 16.0f / 9.0f));
    c.mode = STEREO_TB;
    stereo_plan(&c, 1920, 1200, 0, 60, 1920, 1080, 0, &p);
    CHECK(p.n == 2 && FEQ(p.vp[0].y, 30) && FEQ(p.vp[0].h, 540) && FEQ(p.vp[1].y, 630) && FEQ(p.vp[1].h, 540));
    CHECK(FEQ(p.vp[0].w / (p.vp[0].h * 2), 16.0f / 9.0f));
    c.mode = STEREO_SBS;
    stereo_plan(&c, 1920, 1080, 0, 0, 1920, 1080, 0, &p);     // (1080p60 SBS: each eye 960x1080, a 16:9 game unsqueezed)
    CHECK(FEQ(p.vp[0].w, 960) && FEQ(p.vp[1].x, 960) && FEQ(p.vp[0].h, 1080));
}

// S3e: the output-mode filter (a fixed output offers only its own 3D mode and size) and the fill check (a half laid out
// for another size, its right / bottom third black: G3c rock5 720p60 under labwc)
static void output_filter(void) {
    const StereoOutput o1080 = {1920, 1080, 60.0f}, o720 = {1280, 720, 59.94f}, o720h = {1280, 720, 119.88f},
                       o800h = {1280, 800, 120.0f}, o4k = {3840, 2160, 60.0f}, o1080_50 = {1920, 1080, 50.0f};
    CHECK(stereo_output_format(o1080) == STEREO_FMT_1080P60 && stereo_output_mode(o1080) == STEREO_SBS);
    CHECK(stereo_offers_mode(o1080, STEREO_OFF) && stereo_offers_mode(o1080, STEREO_SBS));
    CHECK(stereo_offers_mode(o1080, STEREO_TB) && !stereo_offers_mode(o1080, STEREO_SEQ));   // (owner 12-03 fu1: 1080p60 SBS + TB)
    CHECK(!stereo_offers_mode(o720, STEREO_SBS) && stereo_offers_mode(o720, STEREO_TB));     // (720p60: TB only)
    CHECK(!stereo_offers_mode(o1080_50, STEREO_TB) && !stereo_offers_mode(o4k, STEREO_TB));  // (TB only at 1080p60 / 720p60)
    CHECK(!stereo_offers_mode(o720h, STEREO_TB) && !stereo_offers_mode(o800h, STEREO_TB));
    CHECK(stereo_offers_format(o1080, STEREO_FMT_AUTO) && stereo_offers_format(o1080, STEREO_FMT_1080P60));
    CHECK(!stereo_offers_format(o1080, STEREO_FMT_720P60) && !stereo_offers_format(o1080, STEREO_FMT_720P120) &&
          !stereo_offers_format(o1080, STEREO_FMT_800P120));
    CHECK(stereo_output_mode(o720) == STEREO_TB && stereo_output_format(o720) == STEREO_FMT_720P60);
    CHECK(stereo_output_mode(o720h) == STEREO_SEQ && stereo_output_format(o720h) == STEREO_FMT_720P120);
    CHECK(stereo_output_mode(o800h) == STEREO_SEQ && stereo_output_format(o800h) == STEREO_FMT_800P120);
    CHECK(stereo_output_mode(o4k) == STEREO_OFF && stereo_output_format(o4k) == STEREO_FMT_AUTO);
    CHECK(stereo_output_mode(o1080_50) == STEREO_OFF);
    CHECK(!stereo_offers_mode(o4k, STEREO_SBS) && stereo_offers_mode(o4k, STEREO_OFF) && stereo_offers_format(o4k, STEREO_FMT_AUTO));
    int m = STEREO_SBS, f = STEREO_FMT_720P60;                       // (the G3c case: a 720p60 ask on a 1080p60 desktop)
    CHECK(stereo_output_fallback(o1080, &m, &f) && m == STEREO_SBS && f == STEREO_FMT_1080P60);
    m = STEREO_TB, f = STEREO_FMT_AUTO;                              // (TB at 1080p60 is offered: kept)
    CHECK(!stereo_output_fallback(o1080, &m, &f) && m == STEREO_TB && f == STEREO_FMT_AUTO);
    m = STEREO_TB, f = STEREO_FMT_720P60;                            // (TB asked at 720p60 on a 1080p60 desktop: TB 1080p60)
    CHECK(stereo_output_fallback(o1080, &m, &f) && m == STEREO_TB && f == STEREO_FMT_1080P60);
    m = STEREO_SEQ, f = STEREO_FMT_AUTO;                             // (not offered at 1080p60: the output's first mode, SBS)
    CHECK(stereo_output_fallback(o1080, &m, &f) && m == STEREO_SBS && f == STEREO_FMT_AUTO);
    m = STEREO_TB, f = STEREO_FMT_AUTO;
    CHECK(stereo_output_fallback(o4k, &m, &f) && m == STEREO_OFF);
    m = STEREO_SBS, f = STEREO_FMT_1080P60;
    CHECK(!stereo_output_fallback(o1080, &m, &f) && m == STEREO_SBS && f == STEREO_FMT_1080P60);
    m = STEREO_SBS, f = STEREO_FMT_1080P60;
    CHECK(stereo_output_fallback(o4k, &m, &f) && m == STEREO_OFF && f == STEREO_FMT_AUTO);
    m = STEREO_OFF, f = STEREO_FMT_AUTO;
    CHECK(!stereo_output_fallback(o4k, &m, &f));
    // fill: a lit SBS frame is full; the same frame with each half's content cut at 2/3 x 2/3 is not
    const int W = 192, H = 108;
    uint8_t *px = malloc((size_t)W * H * 4);
    memset(px, 200, (size_t)W * H * 4);
    float s = -1;
    CHECK(stereo_fill(px, W, H, STEREO_SBS, &s) && s > 0.99f);
    CHECK(stereo_fill(px, W, H, STEREO_TB, &s) && s > 0.99f);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int hx = x % (W / 2);
            if (hx >= (W / 2) * 2 / 3 || y >= H * 2 / 3) memset(px + ((size_t)y * W + x) * 4, 0, 3);
        }
    CHECK(stereo_fill(px, W, H, STEREO_SBS, &s) && s < STEREO_FILL_MIN);
    CHECK(!stereo_fill(px, W, H, STEREO_SEQ, &s) && !stereo_fill(px, 4, 4, STEREO_SBS, &s));
    free(px);
}

// EDID 3D hints: synthetic EDIDs (a base block + one CTA-861 extension) built here; never a real display's dump
static int edid_make(uint8_t *ed, const uint8_t *vics, int nv, const uint8_t *hv, int nh) {
    static const uint8_t hdr[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    memset(ed, 0, 256);
    memcpy(ed, hdr, 8);
    ed[126] = 1;
    uint8_t *x = ed + 128;
    x[0] = 0x02, x[1] = 3;
    int i = 4;
    x[i++] = (uint8_t)(2 << 5 | nv);   // video data block
    for (int k = 0; k < nv; k++) x[i++] = vics[k];
    if (hv) {
        x[i++] = (uint8_t)(3 << 5 | nh);   // vendor-specific data block (hv starts at the OUI)
        for (int k = 0; k < nh; k++) x[i++] = hv[k];
    }
    x[2] = (uint8_t)i;
    return 256;
}
static void edid_hints(void) {
    uint8_t ed[256];
    StereoEdid e;
    const uint8_t vics[] = {16 | 0x80, 4, 31, 5};   // 1080p60 (native), 720p60, 1080p50, 1080i60
    // no HDMI block: CTA found, no 3D
    int n = edid_make(ed, vics, 4, NULL, 0);
    CHECK(stereo_edid_parse(ed, (size_t)n, &e) && e.cta && !e.hdmi && !e.present3d && e.nsvd == 4 && e.vic[0] == 16);
    CHECK(!stereo_edid_lists(&e, STEREO_SBS, STEREO_FMT_1080P60) && !stereo_edid_lists(&e, STEREO_TB, STEREO_FMT_720P60));
    // HDMI block, HDMI_Video_present, 3D_present = 0: no 3D
    const uint8_t h0[] = {0x03, 0x0C, 0x00, 0x10, 0x00, 0x00, 0x3C, 0x20, 0x00, 0x00};
    n = edid_make(ed, vics, 4, h0, (int)sizeof h0);
    CHECK(stereo_edid_parse(ed, (size_t)n, &e) && e.hdmi && !e.present3d && stereo_edid_vic_3d(&e, 16) == 0);
    // 3D_present only: the mandatory set (720p60 FP + TB; 1080i SBS), not 1080p60 SBS
    const uint8_t h1[] = {0x03, 0x0C, 0x00, 0x10, 0x00, 0x00, 0x3C, 0x20, 0x80, 0x00};
    n = edid_make(ed, vics, 4, h1, (int)sizeof h1);
    CHECK(stereo_edid_parse(ed, (size_t)n, &e) && e.present3d && e.multi == 0);
    CHECK(stereo_edid_lists(&e, STEREO_TB, STEREO_FMT_720P60) && !stereo_edid_lists(&e, STEREO_SBS, STEREO_FMT_1080P60));
    CHECK(stereo_edid_vic_3d(&e, 5) == STEREO_EDID_SBS);
    // 3D_Multi_present 01: 3D_Structure_ALL (SBS half + TB) for the first 16 VICs, with the latency fields present
    const uint8_t h2[] = {0x03, 0x0C, 0x00, 0x10, 0x00, 0x00, 0x3C, 0xA0, 0x10, 0x10, 0xA0, 0x02, 0x01, 0x40};
    n = edid_make(ed, vics, 4, h2, (int)sizeof h2);
    CHECK(stereo_edid_parse(ed, (size_t)n, &e) && e.present3d && e.multi == 1 && e.all == 0x0140);
    CHECK(stereo_edid_lists(&e, STEREO_SBS, STEREO_FMT_1080P60) && stereo_edid_lists(&e, STEREO_TB, STEREO_FMT_1080P60));
    CHECK(!stereo_edid_lists(&e, STEREO_SEQ, STEREO_FMT_720P120) && !stereo_edid_lists(&e, STEREO_SBS, STEREO_FMT_800P120));
    // 3D_Multi_present 10 with a mask (only VIC index 1 = 720p60 gets ALL = FP), plus per-VIC entries: index 0 (1080p60)
    // side-by-side half (structure 8, with its 3D_Detail byte), index 2 (1080p50) top-and-bottom (structure 6)
    const uint8_t h3[] = {0x03, 0x0C, 0x00, 0x10, 0x00, 0x00, 0x3C, 0x20, 0xC0, 0x07, 0x00, 0x01, 0x00, 0x02, 0x08, 0x10, 0x26};
    n = edid_make(ed, vics, 4, h3, (int)sizeof h3);
    CHECK(stereo_edid_parse(ed, (size_t)n, &e) && e.multi == 2 && e.all == 0x0001 && e.mask == 0x0002);
    CHECK(stereo_edid_vic_3d(&e, 4) == STEREO_EDID_FP + 0 || stereo_edid_vic_3d(&e, 4) == (STEREO_EDID_FP | STEREO_EDID_TB));
    CHECK(stereo_edid_lists(&e, STEREO_SBS, STEREO_FMT_1080P60) && !stereo_edid_lists(&e, STEREO_TB, STEREO_FMT_1080P60));
    CHECK(stereo_edid_vic_3d(&e, 31) == STEREO_EDID_TB);
    // not an EDID / truncated / no extension
    CHECK(!stereo_edid_parse(ed, 100, &e));
    ed[1] = 0;
    CHECK(!stereo_edid_parse(ed, 256, &e));
    n = edid_make(ed, vics, 4, NULL, 0);
    ed[126] = 0;
    CHECK(!stereo_edid_parse(ed, (size_t)n, &e) && !e.cta);
}
int main(void) {
    halves();
    parallax();
    plans();
    exact_mapping();
    output_sizes();
    output_filter();
    edid_hints();
    packed_frame_check(STEREO_SBS, 640, 360, 10, 10, false);  // (p -5%: -16 px a half)
    packed_frame_check(STEREO_SBS, 640, 360, 10, 10, true);   // (swapped: +16)
    packed_frame_check(STEREO_SBS, 960, 540, 3, 5, false);    // (the defaults: -0.75% of 480 = -3.6)
    packed_frame_check(STEREO_SBS, 641, 361, 6, 10, false);   // (odd sizes: halves 320 / 321)
    packed_frame_check(STEREO_SBS, 640, 360, 0, 5, false);    // (separation 0: identical halves)
    packed_frame_check(STEREO_TB, 640, 360, 10, 10, false);   // (top / bottom: full-width eyes, -32)
    packed_frame_check(STEREO_TB, 1280, 721, 4, 5, true);
    StereoMeasure m;
    uint8_t tiny[4 * 4 * 4] = {0};
    CHECK(!stereo_measure(tiny, 4, 4, STEREO_SEQ, 1, 1, &m));  // (frame-sequential: no halves)
    CHECK(!stereo_measure(tiny, 4, 4, STEREO_SBS, 4, 1, &m));  // (a half too small for the shift range)
    printf("t_core_stereo: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
