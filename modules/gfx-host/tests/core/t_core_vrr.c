// VRR detection (src/nvn/vrr.c) and its use in fps_target (CONTRACTS §1.22): the EDID range parser on made-up EDIDs,
// the output pick, auto / on / off, the menu footer text, and the ladder with a panel range. No DRM node is opened.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "fps_target.h"
#include "vrr.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void edid_with_range(uint8_t *e, int slot, uint8_t flags, uint8_t lo, uint8_t hi) {
    memset(e, 0, 128);
    static const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(e, hdr, 8);
    e[54] = 0x10, e[55] = 0x27;   // (slot 0: a detailed timing, pixel clock != 0)
    for (int i = 1; i < 4; i++) e[54 + 18 * i + 3] = 0x10;   // (dummy descriptors)
    uint8_t *d = e + 54 + 18 * slot;
    memset(d, 0, 18);
    d[3] = 0xFD, d[4] = flags, d[5] = lo, d[6] = hi;
}
// a made-up 2-block EDID whose CTA extension holds a video block, then the HDR static metadata block given (len = its
// payload bytes after the header, ext tag included)
static void edid_with_hdr(uint8_t *e, const uint8_t *blk, int len) {
    edid_with_range(e, 3, 0, 48, 144);
    memset(e + 128, 0, 128);
    uint8_t *x = e + 128;
    x[0] = 0x02, x[1] = 3;
    int i = 4;
    x[i++] = 0x42, x[i++] = 0x10, x[i++] = 0x04;   // (a video data block: 2 VICs)
    x[i++] = (uint8_t)(0xE0 | len);
    memcpy(x + i, blk, (size_t)len), i += len;
    x[2] = (uint8_t)i;   // (the timings would start here)
}
static int same(const double *a, int n, const double *b, int m) {
    if (n != m) return 0;
    for (int i = 0; i < n; i++) if (fabs(a[i] - b[i]) > 0.01) return 0;
    return 1;
}

static void edid_hdr_tests(void) {   // CTA-861.3 HDR static metadata: 50 * 2^(cv/32) nits; min = max * (cv/255)^2 / 100
    uint8_t e[256];
    float mx, av, mn;
    static const uint8_t full[6] = {0x06, 0x07, 0x01, 0x8B, 0x75, 0x23};   // (ST 2084 + gamma; max 139, average 117, min 35)
    edid_with_hdr(e, full, 6);
    CHECK(gfxhost__vrr_edid_hdr(e, 256, &mx, &av, &mn));
    CHECK(fabs(mx - 1015.1) < 0.5 && fabs(av - 630.3) < 0.5 && fabs(mn - 0.1912) < 0.001);
    static const uint8_t no_min[5] = {0x06, 0x05, 0x01, 0x60, 0x50};   // (max 96 = 400 nits, average 80, no min byte)
    edid_with_hdr(e, no_min, 5);
    CHECK(gfxhost__vrr_edid_hdr(e, 256, &mx, &av, &mn) && fabs(mx - 400) < 0.01 && fabs(av - 282.8) < 0.1 && mn == 0);
    static const uint8_t bare[3] = {0x06, 0x05, 0x01};   // (EOTFs and type only: the block is there, no levels)
    edid_with_hdr(e, bare, 3);
    CHECK(gfxhost__vrr_edid_hdr(e, 256, &mx, &av, &mn) && mx == 0 && av == 0 && mn == 0);
    static const uint8_t colorimetry[3] = {0x05, 0xE3, 0x01};   // (another extended tag: no HDR block)
    edid_with_hdr(e, colorimetry, 3);
    CHECK(!gfxhost__vrr_edid_hdr(e, 256, &mx, &av, &mn));
    CHECK(!gfxhost__vrr_edid_hdr(e, 128, &mx, &av, &mn));   // (no extension block)
    edid_with_hdr(e, full, 6);
    e[128 + 2] = 8;   // (the data blocks end before the HDR block: not read past the end)
    CHECK(!gfxhost__vrr_edid_hdr(e, 256, &mx, &av, &mn));
    // the pick carries the picked output's levels
    GfxhostVrrOutput o[2] = {{.mode_hz = 60, .hdr_max = 400}, {.mode_hz = 120, .hdr_max = 1015, .hdr_avg = 630, .hdr_min = 0.19f}};
    snprintf(o[1].name, sizeof o[1].name, "DP-3");
    GfxhostVrr s;
    gfxhost__vrr_fill(&s, o, 2, 120, "drm");
    CHECK(s.known && !strcmp(s.output, "DP-3") && s.hdr_max == 1015 && s.hdr_avg == 630 && fabs(s.hdr_min - 0.19) < 1e-6);
}

int main(void) {
    uint8_t e[256];
    edid_hdr_tests();
    double lo = 0, hi = 0;
    edid_with_range(e, 3, 0, 48, 144);
    CHECK(gfxhost__vrr_edid_range(e, 128, &lo, &hi) && lo == 48 && hi == 144);
    edid_with_range(e, 2, 2, 48, 5);   // (EDID 1.4: max + 255 = 260)
    CHECK(gfxhost__vrr_edid_range(e, 128, &lo, &hi) && lo == 48 && hi == 260);
    edid_with_range(e, 1, 3, 1, 5);    // (both + 255)
    CHECK(gfxhost__vrr_edid_range(e, 128, &lo, &hi) && lo == 256 && hi == 260);
    edid_with_range(e, 1, 0, 0x60, 0x30);   // (min over max: not a range)
    CHECK(!gfxhost__vrr_edid_range(e, 128, &lo, &hi));
    edid_with_range(e, 1, 0, 48, 144);
    e[54 + 18 + 3] = 0xFC;              // (a name descriptor only)
    CHECK(!gfxhost__vrr_edid_range(e, 128, &lo, &hi));
    CHECK(!gfxhost__vrr_edid_range(e, 100, &lo, &hi) && !gfxhost__vrr_edid_range(NULL, 128, &lo, &hi));

    CHECK(gfxhost__vrr_mode(NULL) == GFXHOST_VRR_AUTO && gfxhost__vrr_mode("auto") == GFXHOST_VRR_AUTO);
    CHECK(gfxhost__vrr_mode("on") == GFXHOST_VRR_ON && gfxhost__vrr_mode("1") == GFXHOST_VRR_ON);
    CHECK(gfxhost__vrr_mode("off") == GFXHOST_VRR_OFF && gfxhost__vrr_mode("0") == GFXHOST_VRR_OFF);

    GfxhostVrrOutput o[3] = {
        {false, false, 60.0, 56, 76, "HDMI-A-1"},
        {true, false, 120.001, 48, 144, "DP-2"},
        {true, true, 60.0, 40, 75, "DP-1"},
    };
    CHECK(gfxhost__vrr_pick(o, 3, 120) == 1);      // (the refresh decides)
    CHECK(gfxhost__vrr_pick(o, 3, 60) == 2);       // (two at 60: the VRR-active one)
    CHECK(gfxhost__vrr_pick(o, 3, 0) == 2);        // (refresh unknown: active, then capable)
    CHECK(gfxhost__vrr_pick(o, 2, 0) == 1);
    CHECK(gfxhost__vrr_pick(o, 0, 60) == -1);

    GfxhostVrr s;
    char t[96];
    gfxhost__vrr_fill(&s, o, 3, 120, "drm");
    CHECK(s.known && s.capable && !s.active && s.outputs == 3 && !strcmp(s.output, "DP-2") && s.max_hz == 144);
    CHECK(!gfxhost__vrr_use(GFXHOST_VRR_AUTO, &s) && gfxhost__vrr_use(GFXHOST_VRR_ON, &s) && !gfxhost__vrr_use(GFXHOST_VRR_OFF, &s));
    gfxhost__vrr_text(GFXHOST_VRR_AUTO, &s, t, sizeof t);
    CHECK(!strcmp(t, "VRR off: DP-2 can, not active now (drm)"));
    o[1].active = true;   // (the window went fullscreen: KWin's Automatic policy turned it on)
    gfxhost__vrr_fill(&s, o, 3, 120, "drm");
    CHECK(gfxhost__vrr_use(GFXHOST_VRR_AUTO, &s));
    gfxhost__vrr_text(GFXHOST_VRR_AUTO, &s, t, sizeof t);
    CHECK(!strcmp(t, "VRR on: DP-2 48-144 Hz (drm)"));
    gfxhost__vrr_text(GFXHOST_VRR_ON, &s, t, sizeof t);
    CHECK(!strcmp(t, "VRR on (NXGLUE_DEBUG_TUNE=vrr=on) 48-144 Hz"));
    gfxhost__vrr_text(GFXHOST_VRR_OFF, &s, t, sizeof t);
    CHECK(!strcmp(t, "VRR off (NXGLUE_DEBUG_TUNE=vrr=off)"));
    gfxhost__vrr_fill(&s, o, 1, 60, "drm");
    gfxhost__vrr_text(GFXHOST_VRR_AUTO, &s, t, sizeof t);
    CHECK(!s.active && !strcmp(t, "VRR off: HDMI-A-1 has fixed refresh (drm)"));
    gfxhost__vrr_fill(&s, NULL, -1, 60, "drm");   // (no DRM node)
    gfxhost__vrr_text(GFXHOST_VRR_AUTO, &s, t, sizeof t);
    CHECK(!s.known && !gfxhost__vrr_use(GFXHOST_VRR_AUTO, &s) && !strcmp(t, "VRR off: not reported here") && !strcmp(s.source, "none"));

    // the ladder with a range: the old one without (0, 0); top = min(refresh, max) - 3; no LFC -> no rung under min
    double r[GFXHOST_FR_RUNGS], q[GFXHOST_FR_RUNGS];
    int n = gfxhost__fr_ladder_range(120, true, 0, 0, 30, true, true, 0, r, GFXHOST_FR_RUNGS);
    int m = gfxhost__fr_ladder(120, true, 30, true, true, 0, q, GFXHOST_FR_RUNGS);
    CHECK(same(r, n, q, m));
    n = gfxhost__fr_ladder_range(120, true, 48, 144, 30, true, true, 0, r, GFXHOST_FR_RUNGS);   // (LFC: 144 >= 2 x 48)
    CHECK(same(r, n, q, m));
    n = gfxhost__fr_ladder_range(144, true, 48, 100, 60, true, true, 0, r, GFXHOST_FR_RUNGS);   // (range under the mode)
    CHECK(n > 0 && fabs(r[0] - 97) < 0.01);
    n = gfxhost__fr_ladder_range(75, true, 48, 75, 60, true, true, 0, r, GFXHOST_FR_RUNGS);     // (no LFC: 48-75)
    { const double want[] = {72, 60, 58}; CHECK(same(r, n, want, 3)); }   // (46 would be under 48)
    n = gfxhost__fr_ladder_range(120, false, 48, 144, 30, true, true, 0, r, GFXHOST_FR_RUNGS);  // (VRR off: divisors)
    m = gfxhost__fr_ladder(120, false, 30, true, true, 0, q, GFXHOST_FR_RUNGS);
    CHECK(same(r, n, q, m));

    // the footer text: none before a probe, or while the port does not let the library pace
    char f[64];
    gfxhost__fr_reset();
    gfxhost__fr_vrr_publish("VRR on: DP-2 48-144 Hz (drm)");
    CHECK(!gfxhost__fr_vrr_text(f, sizeof f));   // (not declared)
    GfxhostFrameRate d = {sizeof d, GFXHOST_TIMING_TIME, GFXHOST_FR_LIBRARY_PACES, 0};
    gfxhost__fr_declare(&d);
    CHECK(gfxhost__fr_vrr_text(f, sizeof f) && !strcmp(f, "VRR on: DP-2 48-144 Hz (drm)"));
    gfxhost__fr_reset();
    gfxhost__fr_declare(&d);
    CHECK(!gfxhost__fr_vrr_text(f, sizeof f));   // (reset clears it)

    // the controller picks up a range change: a new ladder whose top is the range's max - 3
    gfxhost__fr_vrr_range(48, 100);
    gfxhost__fr_frame(1000000000ull, 144, true, 1, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 97) < 0.01);
    gfxhost__fr_vrr_range(0, 0);
    gfxhost__fr_frame(1010000000ull, 144, true, 1, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 90) < 0.01);   // (141 113 90: the rung at or under the one it was on; up later)

    if (!fails) printf("PASS: vrr - EDID range (offsets, none), EDID HDR static metadata (levels, short blocks, none, bounds), output pick, auto / on / off, footer text, ladder with a range (top, no-LFC floor), range change\n");
    return fails ? 1 : 0;
}
