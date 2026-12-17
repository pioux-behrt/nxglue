// tests/unit/t_setup_assets.c: the setup screen's embedded art and music (include/syshost_setup.h, setup S4):
// both decode, have the shipped geometry and length, and the music loop has no step at the seam.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_setup.h"

#include <stdlib.h>
#include <string.h>

static void t_art(void) {
    SyshostSetupArt a = {.size = sizeof a};
    CHECK(syshost_setup_art(NULL) == SYSHOST_SETUP_E_INVALID);
    SyshostSetupArt small = {.size = 4};
    CHECK(syshost_setup_art(&small) == SYSHOST_SETUP_E_INVALID);
    CHECK(syshost_setup_art(&a) == SYSHOST_SETUP_OK);
    CHECK(a.w == 384 && a.h == 216);
    CHECK(a.n_frames == 32 && a.frame_ms == 167);   // (v17d, the 32-frame 5.33 s loop)
    CHECK(a.safe_x == 58 && a.safe_y == 130 && a.safe_w == 268 && a.safe_h == 81);
    CHECK(a.crop43_x0 == 48 && a.crop43_x1 == 336);
    CHECK(a.frames && a.credit && strstr(a.credit, "CC BY 4.0"));
    size_t px = (size_t)a.w * a.h;
    int opaque = 1, moving = 0;
    for (uint32_t f = 0; f < a.n_frames; f++) {
        CHECK(a.frames[f] != NULL);
        for (size_t i = 0; i < px; i++) if (a.frames[f][4 * i + 3] != 255) opaque = 0;
        if (f && memcmp(a.frames[f], a.frames[0], px * 4)) moving++;
    }
    CHECK(opaque);
    CHECK(moving == (int)a.n_frames - 1);   // every frame of the loop differs from the first (smoke, LEDs, light)
    // the text band is dark: mean luminance inside the safe rect stays low on every frame
    for (uint32_t f = 0; f < a.n_frames; f++) {
        double sum = 0;
        for (int y = a.safe_y; y < a.safe_y + a.safe_h; y++)
            for (int x = a.safe_x; x < a.safe_x + a.safe_w; x++) {
                const uint8_t *p = a.frames[f] + 4 * ((size_t)y * a.w + (size_t)x);
                sum += 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
            }
        CHECK(sum / ((double)a.safe_w * a.safe_h) < 40.0);
    }
    SyshostSetupArt b = {.size = sizeof b};
    CHECK(syshost_setup_art(&b) == SYSHOST_SETUP_OK && b.frames[0] == a.frames[0]);   // decoded once
    syshost_setup_assets_free();
}
static void t_music(void) {
    SyshostSetupMusic m = {.size = sizeof m};
    CHECK(syshost_setup_music(NULL) == SYSHOST_SETUP_E_INVALID);
    CHECK(syshost_setup_music(&m) == SYSHOST_SETUP_OK);
    CHECK(m.rate == 48000 && m.channels == 2);
    CHECK(m.frames == 3072000);                 // 64 s at 48 kHz (24 bars at 90 BPM)
    CHECK(m.pcm && m.credit);
    int peak = 0;
    for (uint64_t i = 0; i < m.frames * m.channels; i++) { int v = abs((int)m.pcm[i]); if (v > peak) peak = v; }
    CHECK(peak > 3000 && peak < 32767);         // not silent, not clipped
    // the seam: the last frame -> first frame step is no bigger than an ordinary step (at least 1 % of the loop's own
    // frame-to-frame steps are as big). sync_groove3a through stb_vorbis: seam 0.021 FS, ordinary p50 0.0067, p99 0.031.
    int seam = 0;
    for (uint32_t c = 0; c < m.channels; c++) {
        int d = abs((int)m.pcm[c] - (int)m.pcm[(m.frames - 1) * m.channels + c]);
        if (d > seam) seam = d;
    }
    uint64_t as_big = 0;
    for (uint64_t i = 1; i < m.frames; i++) {
        int d = 0;
        for (uint32_t c = 0; c < m.channels; c++) {
            int e = abs((int)m.pcm[i * m.channels + c] - (int)m.pcm[(i - 1) * m.channels + c]);
            if (e > d) d = e;
        }
        if (d >= seam) as_big++;
    }
    CHECK(seam < 32768 / 20 && as_big >= m.frames / 100);
    syshost_setup_assets_free();
    SyshostSetupMusic m2 = {.size = sizeof m2};
    CHECK(syshost_setup_music(&m2) == SYSHOST_SETUP_OK && m2.frames == m.frames);   // decodes again after a free
    syshost_setup_assets_free();
}
static const th_case cases[] = {TH_CASE(t_art, "setup art v17d"), TH_CASE(t_music, "setup music sync_groove3a")};
TH_MAIN(cases)
