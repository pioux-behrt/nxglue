// HDR output, stage 1 (src/device/hdr_out.h): the encode maths against ST 2084 / BT.2100 reference values, the
// BT.709 -> BT.2020 matrix, the SDR decodes, the BT.2390 EETF's properties, the swapchain pick over fixture surface
// lists (the SDR result is today's pick for every list and mode), the values' precedence, the metadata, and
// displays.ini (parse, write by rename, other sections kept, an unknown monitor, odd names). No GPU.
// Reference values: SMPTE ST 2084 inverse EOTF computed from its published constants (m1 = 2610/16384,
// m2 = 2523/4096 x 128, c1 = 3424/4096, c2 = 2413/4096 x 32, c3 = 2392/4096 x 32): 100 nits 0.508078, 203 nits
// 0.580690, 1000 nits 0.751827, 10000 nits 1.0.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../src/nvn/vulkan/hdr_vk.h"   // (includes src/device/hdr_out.h)

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b, e) (fabs((double)(a) - (double)(b)) <= (e))

// today's pick (device.c create_swapchain before HDR), verbatim
static VkSurfaceFormatKHR old_pick(const VkSurfaceFormatKHR *fmts, uint32_t nf) {
    VkSurfaceFormatKHR sf = fmts[0];
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { sf = fmts[i]; break; }
    return sf;
}
#define F(f, c) {VK_FORMAT_##f, VK_COLOR_SPACE_##c}
// KWin 6.6 with the colour-management protocol (the 11-15 headless probe's kinds; order as Mesa's Wayland WSI lists them)
static const VkSurfaceFormatKHR kwin[] = {
    F(A2R10G10B10_UNORM_PACK32, SRGB_NONLINEAR_KHR), F(A2B10G10R10_UNORM_PACK32, SRGB_NONLINEAR_KHR),
    F(B8G8R8A8_SRGB, SRGB_NONLINEAR_KHR), F(B8G8R8A8_UNORM, SRGB_NONLINEAR_KHR), F(R16G16B16A16_SFLOAT, SRGB_NONLINEAR_KHR),
    F(A2R10G10B10_UNORM_PACK32, HDR10_ST2084_EXT), F(A2B10G10R10_UNORM_PACK32, HDR10_ST2084_EXT),
    F(R16G16B16A16_SFLOAT, EXTENDED_SRGB_LINEAR_EXT), F(B8G8R8A8_UNORM, PASS_THROUGH_EXT), F(B8G8R8A8_UNORM, BT709_NONLINEAR_EXT)};
// sway 1.11 on the Dragon (Turnip, 11-14): sRGB and pass-through only
static const VkSurfaceFormatKHR sway[] = {
    F(B8G8R8A8_SRGB, SRGB_NONLINEAR_KHR), F(B8G8R8A8_UNORM, SRGB_NONLINEAR_KHR), F(R8G8B8A8_SRGB, SRGB_NONLINEAR_KHR),
    F(R8G8B8A8_UNORM, SRGB_NONLINEAR_KHR), F(B8G8R8A8_UNORM, PASS_THROUGH_EXT)};
// Windows NVIDIA with Windows HDR on (11-14)
static const VkSurfaceFormatKHR winnv[] = {
    F(B8G8R8A8_UNORM, SRGB_NONLINEAR_KHR), F(B8G8R8A8_SRGB, SRGB_NONLINEAR_KHR), F(A2B10G10R10_UNORM_PACK32, SRGB_NONLINEAR_KHR),
    F(R16G16B16A16_SFLOAT, EXTENDED_SRGB_LINEAR_EXT), F(A2B10G10R10_UNORM_PACK32, HDR10_ST2084_EXT)};
// scRGB only, and a list without BGRA8 UNORM (today's pick: the first entry)
static const VkSurfaceFormatKHR scrgb_only[] = {F(R8G8B8A8_UNORM, SRGB_NONLINEAR_KHR), F(R16G16B16A16_SFLOAT, EXTENDED_SRGB_LINEAR_EXT)};
static const VkSurfaceFormatKHR no_bgra[] = {F(R8G8B8A8_UNORM, SRGB_NONLINEAR_KHR), F(R8G8B8A8_SRGB, SRGB_NONLINEAR_KHR)};

static bool same_fmt(VkSurfaceFormatKHR a, VkSurfaceFormatKHR b) { return a.format == b.format && a.colorSpace == b.colorSpace; }

static void pick_tests(void) {
    struct { const VkSurfaceFormatKHR *f; uint32_t n; int hdr_kind; const char *name; } L[] = {
        {kwin, sizeof kwin / sizeof kwin[0], GFXHOST_HDR_OUT_HDR10, "kwin"},
        {sway, sizeof sway / sizeof sway[0], GFXHOST_HDR_OUT_SDR, "sway"},
        {winnv, sizeof winnv / sizeof winnv[0], GFXHOST_HDR_OUT_HDR10, "windows"},
        {scrgb_only, 2, GFXHOST_HDR_OUT_SCRGB, "scrgb only"},
        {no_bgra, 2, GFXHOST_HDR_OUT_SDR, "no bgra"}};
    for (size_t k = 0; k < sizeof L / sizeof L[0]; k++)
        for (int mode = 0; mode <= 2; mode++)
            for (int os = -1; os <= 1; os++)
                for (int trust = 0; trust <= 1; trust++)
                    for (int pref = 0; pref <= 2; pref++) {
                        GfxhostScPick p = gfxhost__sc_pick(L[k].f, L[k].n, mode, pref, os, trust);
                        bool want_hdr = L[k].hdr_kind != GFXHOST_HDR_OUT_SDR &&
                                        (mode == GFXHOST_HDR_ON || (mode == GFXHOST_HDR_AUTO && (os == 1 || trust)));
                        if (!want_hdr) {
                            CHECK(p.kind == GFXHOST_HDR_OUT_SDR);
                            CHECK(same_fmt(p.fmt, old_pick(L[k].f, L[k].n)));   // (byte for byte today's)
                            if (!same_fmt(p.fmt, old_pick(L[k].f, L[k].n))) printf("  list %s mode %d os %d\n", L[k].name, mode, os);
                        } else {
                            CHECK(p.kind != GFXHOST_HDR_OUT_SDR);
                            int want = L[k].hdr_kind;
                            if (pref == GFXHOST_HDR_PREF_SCRGB && (L[k].f == kwin || L[k].f == winnv)) want = GFXHOST_HDR_OUT_SCRGB;
                            CHECK(p.kind == want);
                            if (p.kind == GFXHOST_HDR_OUT_HDR10) CHECK(p.fmt.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);
                            if (p.kind == GFXHOST_HDR_OUT_SCRGB)
                                CHECK(p.fmt.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && p.fmt.format == VK_FORMAT_R16G16B16A16_SFLOAT);
                        }
                        CHECK(p.reason && *p.reason);
                    }
    // HDR10 prefers A2B10G10R10 (the KWin list has A2R10G10B10 first)
    GfxhostScPick p = gfxhost__sc_pick(kwin, sizeof kwin / sizeof kwin[0], GFXHOST_HDR_ON, 0, -1, false);
    CHECK(p.fmt.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    // an empty list and a NULL list: SDR, no crash
    p = gfxhost__sc_pick(NULL, 0, GFXHOST_HDR_ON, 0, 1, true);
    CHECK(p.kind == GFXHOST_HDR_OUT_SDR);
    CHECK(gfxhost__sc_lists_hdr(kwin, sizeof kwin / sizeof kwin[0]) && !gfxhost__sc_lists_hdr(sway, sizeof sway / sizeof sway[0]));
    CHECK(!strcmp(gfxhost__hdr_kind_name(GFXHOST_HDR_OUT_HDR10), "hdr10") && !strcmp(gfxhost__hdr_kind_name(GFXHOST_HDR_OUT_SCRGB), "scrgb"));
}

static void maths_tests(void) {
    // ST 2084 reference values
    CHECK(NEAR(gfxhost__pq_encode(100), 0.508078, 5e-6));
    CHECK(NEAR(gfxhost__pq_encode(203), 0.580690, 5e-6));
    CHECK(NEAR(gfxhost__pq_encode(1000), 0.751827, 5e-6));
    CHECK(NEAR(gfxhost__pq_encode(10000), 1.0, 1e-12));
    CHECK(gfxhost__pq_encode(0) < 1e-5);
    CHECK(NEAR(gfxhost__pq_encode(20000), 1.0, 1e-12));   // (clamped)
    // round trip within 1e-6 (relative)
    const double rt[] = {0.005, 0.02, 0.1, 1, 10, 80, 100, 203, 400, 1000, 4000, 10000};
    for (size_t i = 0; i < sizeof rt / sizeof rt[0]; i++) {
        double b = gfxhost__pq_decode(gfxhost__pq_encode(rt[i]));
        CHECK(fabs(b - rt[i]) <= 1e-6 * rt[i] + 1e-9);
    }
    // 10-bit codes the calibration screen steps in (design 2.1): code 153 ~ 1 nit, 668 ~ 400, 923 ~ 4000
    CHECK(NEAR(gfxhost__pq_decode(153 / 1023.0), 1.0, 0.03));
    CHECK(NEAR(gfxhost__pq_decode(668 / 1023.0), 400.0, 3.0));
    CHECK(NEAR(gfxhost__pq_decode(923 / 1023.0), 4000.0, 30.0));
    // SDR decodes
    CHECK(NEAR(gfxhost__sdr_decode(0.5, GFXHOST_HDR_EOTF_GAMMA22), pow(0.5, 2.2), 1e-12));
    CHECK(NEAR(gfxhost__sdr_decode(0.5, GFXHOST_HDR_EOTF_SRGB), 0.214041, 1e-6));
    CHECK(NEAR(gfxhost__sdr_decode(0.04, GFXHOST_HDR_EOTF_SRGB), 0.04 / 12.92, 1e-12));
    CHECK(gfxhost__sdr_decode(1.0, GFXHOST_HDR_EOTF_GAMMA22) == 1.0 && gfxhost__sdr_decode(1.0, GFXHOST_HDR_EOTF_SRGB) == 1.0);
    CHECK(gfxhost__sdr_decode(0.0, GFXHOST_HDR_EOTF_SRGB) == 0.0);
    // the 709 -> 2020 matrix keeps white (and grey)
    double w[3] = {1, 1, 1}, o[3];
    gfxhost__bt709_to_bt2020(w, o);
    for (int c = 0; c < 3; c++) CHECK(NEAR(o[c], 1.0, 2e-6));
    double red[3] = {1, 0, 0};
    gfxhost__bt709_to_bt2020(red, o);
    CHECK(NEAR(o[0], 0.627404, 1e-9) && NEAR(o[1], 0.069097, 1e-9) && NEAR(o[2], 0.016391, 1e-9));
    // EETF: monotonic; unchanged at or under paper white when peak >= paper (black 0); the black lift ends at black;
    // the top ends at peak when peak < paper
    const double peaks[] = {120, 203, 400, 1000, 4000}, papers[] = {80, 203, 300};
    for (size_t a = 0; a < 5; a++)
        for (size_t b = 0; b < 3; b++) {
            double pk = peaks[a], pw = papers[b], prev = -1;
            for (int i = 0; i <= 200; i++) {
                double x = pw * i / 200.0, y = gfxhost__hdr_eetf(x, 0, pk, pw);
                CHECK(y >= prev - 1e-9);
                prev = y;
                if (pk >= pw) CHECK(fabs(y - x) <= 1e-6 * x + 1e-7);
                double yb = gfxhost__hdr_eetf(x, 0.05, pk, pw);
                CHECK(yb >= y - 1e-9);   // (the lift only raises)
            }
            CHECK(fabs(gfxhost__hdr_eetf(0, 0.05, pk, pw) - 0.05) <= 5e-6);   // (PQ(0) is c1^m2, not 0: ~1e-6 nit)
            CHECK(fabs(gfxhost__hdr_eetf(0, 0.5, pk, pw) - 0.5) <= 1e-5);
            if (pk < pw) CHECK(fabs(gfxhost__hdr_eetf(pw, 0, pk, pw) - pk) <= 1e-6 * pk);
        }
    // whole pixels: HDR10 white at paper white 203 = PQ(203); black = 0; scRGB white = paper / 80
    GfxhostHdrEncode e10 = {.paper_nits = 203, .peak_nits = 1000, .black_nits = 0, .kind = GFXHOST_HDR_OUT_HDR10, .eotf = 0};
    double px[3] = {1, 1, 1}, out[3];
    gfxhost__hdr_encode_px(&e10, px, out);
    for (int c = 0; c < 3; c++) CHECK(NEAR(out[c], 0.580690, 2e-5));
    double blk[3] = {0, 0, 0};
    gfxhost__hdr_encode_px(&e10, blk, out);
    for (int c = 0; c < 3; c++) CHECK(out[c] < 1e-5);
    double mid[3] = {0.5, 0.5, 0.5};   // (grey 0.5: 0.5^2.2 x 203 nits)
    gfxhost__hdr_encode_px(&e10, mid, out);
    CHECK(NEAR(out[1], gfxhost__pq_encode(pow(0.5, 2.2) * 203 * (0.069097 + 0.919540 + 0.011362)), 1e-9));
    GfxhostHdrEncode es = {.paper_nits = 80, .peak_nits = 1000, .black_nits = 0, .kind = GFXHOST_HDR_OUT_SCRGB, .eotf = 0};
    gfxhost__hdr_encode_px(&es, px, out);
    for (int c = 0; c < 3; c++) CHECK(NEAR(out[c], 1.0, 1e-6));
    es.paper_nits = 203;
    gfxhost__hdr_encode_px(&es, px, out);
    for (int c = 0; c < 3; c++) CHECK(NEAR(out[c], 203.0 / 80.0, 1e-5));
    // a peak below paper white rolls white off to the peak
    e10.peak_nits = 150;
    gfxhost__hdr_encode_px(&e10, px, out);
    CHECK(NEAR(gfxhost__pq_decode(out[1]), 150.0, 0.5));
}

// (CONTRACTS §1.40 Colour space) an outside renderer's HDR frame: the pixel convert (ext_present.c hx_fs's reference)
// and the encode pass over a 10000-nit source
static void ext_tests(void) {
    // the SDR encode inverts the decode (above 1 too)
    const double v[] = {0.0, 0.001, 0.02, 0.2, 0.5, 1.0, 2.0, 6.0};
    for (int e = 0; e < 2; e++)
        for (size_t i = 0; i < sizeof v / sizeof v[0]; i++)
            CHECK(NEAR(gfxhost__sdr_decode(gfxhost__sdr_encode(v[i], e), e), v[i], 1e-9 + 1e-9 * v[i]));
    // 2020 -> 709 undoes 709 -> 2020
    double c[3] = {0.3, 0.6, 0.1}, a[3], b[3];
    gfxhost__bt709_to_bt2020(c, a);
    gfxhost__bt2020_to_bt709(a, b);
    for (int k = 0; k < 3; k++) CHECK(NEAR(b[k], c[k], 2e-5));
    double o[3];
    // wide: scRGB 1.0 (80 nits) at paper 80 -> 1.0; 2.5375 (203 nits) at paper 203 -> 1.0; scRGB 12.5 (1000 nits)
    // at paper 203 -> encode(1000 / 203)
    double s1[3] = {1, 1, 1}, s2[3] = {203.0 / 80, 203.0 / 80, 203.0 / 80}, s3[3] = {12.5, 0, 0};
    gfxhost__hdr_ext_px(1, s1, 80, GFXHOST_HDR_EOTF_GAMMA22, true, o);
    for (int k = 0; k < 3; k++) CHECK(NEAR(o[k], 1.0, 1e-9));
    gfxhost__hdr_ext_px(1, s2, 203, GFXHOST_HDR_EOTF_SRGB, true, o);
    for (int k = 0; k < 3; k++) CHECK(NEAR(o[k], 1.0, 1e-9));
    gfxhost__hdr_ext_px(1, s3, 203, GFXHOST_HDR_EOTF_GAMMA22, true, o);
    CHECK(NEAR(o[0], pow(1000.0 / 203, 1 / 2.2), 1e-9) && o[1] == 0 && o[2] == 0);
    // HDR10: grey PQ(203) at paper 203 -> 1.0 (grey stays grey through the matrix); PQ(1000) -> encode(1000 / 203)
    double p1[3], p2[3];
    for (int k = 0; k < 3; k++) p1[k] = gfxhost__pq_encode(203), p2[k] = gfxhost__pq_encode(1000);
    gfxhost__hdr_ext_px(2, p1, 203, GFXHOST_HDR_EOTF_GAMMA22, true, o);
    for (int k = 0; k < 3; k++) CHECK(NEAR(o[k], 1.0, 2e-5));
    gfxhost__hdr_ext_px(2, p2, 203, GFXHOST_HDR_EOTF_GAMMA22, true, o);
    for (int k = 0; k < 3; k++) CHECK(NEAR(o[k], pow(1000.0 / 203, 1 / 2.2), 1e-4));
    // the round trip through the encode pass: a wide value -> the encode pass over 10000 nits (peak 10000: no roll-off)
    // gives the frame's own nits back (scRGB out: nits / 80)
    GfxhostHdrEncode es = {.paper_nits = 203, .peak_nits = 10000, .black_nits = 0, .kind = GFXHOST_HDR_OUT_SCRGB, .eotf = 0,
                           .src_nits = (float)GFXHOST_HDR_EXT_WIDE_SRC};
    const double nits[] = {0.5, 20, 80, 203, 600, 1000, 4000};
    for (size_t i = 0; i < sizeof nits / sizeof nits[0]; i++) {
        double in[3] = {nits[i] / 80, nits[i] / 80, nits[i] / 80}, w[3], e[3];
        gfxhost__hdr_ext_px(1, in, 203, GFXHOST_HDR_EOTF_GAMMA22, true, w);
        gfxhost__hdr_encode_px(&es, w, e);
        CHECK(NEAR(e[0] * 80, nits[i], 1e-4 * nits[i]));
    }
    // a 1000-nit display: paper white under the knee (PQ(203)); 10000 nits rolls off to the display's peak
    GfxhostHdrEncode e10 = {.paper_nits = 203, .peak_nits = 1000, .black_nits = 0, .kind = GFXHOST_HDR_OUT_HDR10, .eotf = 0,
                            .src_nits = (float)GFXHOST_HDR_EXT_WIDE_SRC};
    double g[3] = {1, 1, 1}, e[3];
    gfxhost__hdr_encode_px(&e10, g, e);
    for (int k = 0; k < 3; k++) CHECK(NEAR(e[k], 0.580690, 2e-5));
    double t = pow(10000.0 / 203, 1 / 2.2), top[3] = {t, t, t};
    gfxhost__hdr_encode_px(&e10, top, e);
    CHECK(NEAR(gfxhost__pq_decode(e[1]), 1000.0, 2.0));
    // SDR (HDR output off): 0..1, monotonic, 1000 nits and up at paper white (1.0), the darks kept, negatives 0, black 0
    double prev = -1;
    for (int i = 0; i <= 400; i++) {
        double n = 1200.0 * i / 400, in[3] = {n / 80, n / 80, n / 80};
        gfxhost__hdr_ext_px(1, in, 203, GFXHOST_HDR_EOTF_GAMMA22, false, o);
        CHECK(o[0] >= prev - 1e-9 && o[0] >= 0 && o[0] <= 1.0);
        prev = o[0];
        if (n >= 1000) CHECK(NEAR(o[0], 1.0, 1e-6));
    }
    double dark[3] = {5.0 / 80, 5.0 / 80, 5.0 / 80}, neg[3] = {-1, 0.5, 0};
    gfxhost__hdr_ext_px(1, dark, 203, GFXHOST_HDR_EOTF_GAMMA22, false, o);
    CHECK(NEAR(o[0], pow(5.0 / 203, 1 / 2.2), 1e-3));
    gfxhost__hdr_ext_px(1, neg, 203, GFXHOST_HDR_EOTF_GAMMA22, false, o);
    CHECK(o[0] == 0 && o[1] > 0 && o[2] == 0);
    double p0[3] = {gfxhost__pq_encode(0), gfxhost__pq_encode(0), gfxhost__pq_encode(0)};
    gfxhost__hdr_ext_px(2, p0, 203, GFXHOST_HDR_EOTF_SRGB, false, o);
    for (int k = 0; k < 3; k++) CHECK(o[k] < 1e-4);
}

static void values_tests(void) {
    GfxhostHdrValues v;
    gfxhost__hdr_resolve(0, -1, 0, NULL, 0, 0, &v);
    CHECK(v.peak == 1000 && v.black == 0 && v.paper == 203 && !strcmp(v.src, "default"));
    GfxhostHdrCal c = {.have = true, .peak_nits = 1015, .black_mnits = 20, .paper_white = 250};
    gfxhost__hdr_resolve(0, -1, 0, &c, 0, 0, &v);
    CHECK(v.peak == 1015 && NEAR(v.black, 0.020, 1e-6) && v.paper == 250 && !strcmp(v.src, "cal"));
    gfxhost__hdr_resolve(600, 5, 160, &c, 0, 0, &v);   // (rows set: the port's ini / the environment win)
    CHECK(v.peak == 600 && NEAR(v.black, 0.005, 1e-6) && v.paper == 160 && !strcmp(v.src, "set"));
    gfxhost__hdr_resolve(600, -1, 0, &c, 0, 0, &v);    // (each value on its own)
    CHECK(v.peak == 600 && NEAR(v.black, 0.020, 1e-6) && v.paper == 250 && !strcmp(v.src, "cal"));
    GfxhostHdrCal part = {.have = true, .peak_nits = 0, .black_mnits = -1, .paper_white = 300};
    gfxhost__hdr_resolve(0, -1, 0, &part, 800, 0, &v);   // (an entry with one value: the rest from the OS / default)
    CHECK(v.peak == 800 && v.black == 0 && v.paper == 300 && !strcmp(v.src, "default"));
    gfxhost__hdr_resolve(0, -1, 0, NULL, 0, 240, &v);
    CHECK(v.paper == 240);
    // the OS source named (the monitor's EDID): each value's own source, and the lowest one in use
    gfxhost__hdr_resolve_os(0, -1, 0, NULL, 1015, 0, "edid", &v);
    CHECK(v.peak == 1015 && v.black == 0 && v.paper == 203 && !strcmp(v.src_peak, "edid") && !strcmp(v.src_black, "default") &&
          !strcmp(v.src_paper, "default") && !strcmp(v.src, "default"));
    gfxhost__hdr_resolve_os(0, 5, 160, NULL, 1015, 0, "edid", &v);
    CHECK(v.peak == 1015 && !strcmp(v.src, "edid") && !strcmp(v.src_black, "set") && !strcmp(v.src_paper, "set"));
    gfxhost__hdr_resolve_os(0, 5, 160, &c, 1015, 0, "edid", &v);   // (a calibration wins over the EDID)
    CHECK(v.peak == 1015 && !strcmp(v.src_peak, "cal") && !strcmp(v.src, "cal"));
    gfxhost__hdr_resolve(0, -1, 0, NULL, 800, 0, &v);
    CHECK(!strcmp(v.src_peak, "os"));
    gfxhost__hdr_resolve(400, 1000, 0, NULL, 0, 0, &v);
    CHECK(NEAR(v.black, 1.0, 1e-6));
    VkHdrMetadataEXT md;
    gfxhost__hdr_resolve(1000, 20, 203, NULL, 0, 0, &v);
    gfxhost__hdr_metadata(&v, false, &md);
    CHECK(md.sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT && md.maxLuminance == 1000 && NEAR(md.minLuminance, 0.02, 1e-6));
    CHECK(md.maxContentLightLevel == 203 && md.maxFrameAverageLightLevel == 203);
    CHECK(NEAR(md.displayPrimaryRed.x, 0.708, 1e-6) && NEAR(md.displayPrimaryGreen.y, 0.797, 1e-6) && NEAR(md.whitePoint.x, 0.3127, 1e-6));
    gfxhost__hdr_metadata(&v, true, &md);
    CHECK(md.maxContentLightLevel == 1000);
    gfxhost__hdr_resolve(150, -1, 203, NULL, 0, 0, &v);   // (peak under paper: the content level is the peak)
    gfxhost__hdr_metadata(&v, false, &md);
    CHECK(md.maxContentLightLevel == 150);
}

static char *slurp(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    static char b[8192];
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return b;
}

static void store_tests(void) {
    char key[64];
    gfxhost__hdr_display_key("  LG [TV]=1;#x\t", key, sizeof key);
    CHECK(!strcmp(key, "LG _TV__1__x"));
    gfxhost__hdr_display_key(NULL, key, sizeof key);
    CHECK(!strcmp(key, "default"));
    gfxhost__hdr_display_key("   ", key, sizeof key);
    CHECK(!strcmp(key, "default"));
    gfxhost__hdr_display_key("DELL U2723QE (DP-1)", key, sizeof key);
    CHECK(!strcmp(key, "DELL U2723QE (DP-1)"));

    const char *text = "# comment\n[DELL U2723QE (DP-1)]\npeak_nits = 600\nblack_mnits=50\r\npaper_white = 180\nstate = calibrated\n"
                       "[Other]\npeak_nits = 4000\nbogus = 1\npaper_white = x\n";
    GfxhostHdrCal c;
    CHECK(gfxhost__hdr_cal_parse(text, "DELL U2723QE (DP-1)", &c));
    CHECK(c.peak_nits == 600 && c.black_mnits == 50 && c.paper_white == 180 && !strcmp(c.state, "calibrated"));
    CHECK(gfxhost__hdr_cal_parse(text, "Other", &c) && c.peak_nits == 4000 && c.paper_white == 0 && c.black_mnits == -1);
    CHECK(!gfxhost__hdr_cal_parse(text, "Unknown monitor", &c) && !c.have);
    CHECK(!gfxhost__hdr_cal_parse(NULL, "x", &c));
    CHECK(!gfxhost__hdr_cal_parse("[x]\npeak_nits = 99999\n", "x", &c) || c.peak_nits == 0);   // (out of range: not taken)

    char dir[] = "/tmp/t_core_hdr.XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[256];
    snprintf(path, sizeof path, "%s/nxglue/displays.ini", dir);
    CHECK(!gfxhost__hdr_cal_load(path, "A", &c));   // (no file)
    GfxhostHdrCal a = {.peak_nits = 1015, .black_mnits = 20, .paper_white = 203};
    CHECK(gfxhost__hdr_cal_save(path, "Mon [A]", &a) == 0);   // (the folder is made)
    CHECK(gfxhost__hdr_cal_load(path, "Mon [A]", &c) && c.peak_nits == 1015 && c.black_mnits == 20 && c.paper_white == 203);
    CHECK(!strcmp(c.state, "calibrated"));
    GfxhostHdrCal b = {.peak_nits = 400, .black_mnits = -1, .paper_white = 0};
    snprintf(b.state, sizeof b.state, "skipped");
    CHECK(gfxhost__hdr_cal_save(path, "B", &b) == 0);
    CHECK(gfxhost__hdr_cal_load(path, "Mon [A]", &c) && c.peak_nits == 1015);   // (the first kept)
    CHECK(gfxhost__hdr_cal_load(path, "B", &c) && c.peak_nits == 400 && c.black_mnits == -1 && !strcmp(c.state, "skipped"));
    a.peak_nits = 800;
    CHECK(gfxhost__hdr_cal_save(path, "Mon [A]", &a) == 0);   // (replaced, not added twice)
    CHECK(gfxhost__hdr_cal_load(path, "Mon [A]", &c) && c.peak_nits == 800);
    CHECK(gfxhost__hdr_cal_load(path, "B", &c) && c.peak_nits == 400);
    const char *t = slurp(path);
    CHECK(t && strstr(t, "# nxglue") && strstr(t, "[Mon _A_]") && strstr(t, "[B]"));
    int sections = 0;
    for (const char *s = t; s && (s = strstr(s, "[Mon _A_]")); s++) sections++;
    CHECK(sections == 1);
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    CHECK(access(tmp, F_OK) != 0);   // (renamed into place: no temp file left)
    remove(path);
    snprintf(tmp, sizeof tmp, "%s/nxglue", dir);
    rmdir(tmp);
    rmdir(dir);

    // the path: the override, XDG_CONFIG_HOME, HOME
    char p[512];
    CHECK(gfxhost__hdr_cal_path("/x/y.ini", "/cfg", "/hh/x", NULL, p, sizeof p) && !strcmp(p, "/x/y.ini"));
    CHECK(gfxhost__hdr_cal_path(NULL, "/cfg", "/hh/x", NULL, p, sizeof p) && !strcmp(p, "/cfg/nxglue/displays.ini"));
    CHECK(gfxhost__hdr_cal_path("", "rel", "/hh/x", NULL, p, sizeof p) && !strcmp(p, "/hh/x/.config/nxglue/displays.ini"));
    CHECK(!gfxhost__hdr_cal_path(NULL, NULL, NULL, NULL, p, sizeof p));
}

int main(void) {
    pick_tests();
    maths_tests();
    ext_tests();
    values_tests();
    store_tests();
    if (!fails) printf("PASS: hdr - ST 2084 reference values and round trip, SDR decodes, 709->2020 white, BT.2390 EETF (monotonic, SDR unchanged, black lift, top at peak), pixel encode HDR10 / scRGB, outside HDR frames (scRGB / HDR10 convert, round trip over 10000 nits, SDR tone-map), swapchain pick over 5 fixture lists x mode x OS x pref (SDR = today's pick), value precedence, metadata, displays.ini (parse, save by rename, keep other sections, unknown monitor, odd names, path)\n");
    return fails ? 1 : 0;
}
