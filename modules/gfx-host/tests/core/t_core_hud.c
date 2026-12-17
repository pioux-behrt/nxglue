// The debug HUD's pure part (src/nvn/hud_text.c): the level and size names, the glyphs, the 1 s window's numbers, the percentiles, the lines of each mode and the scale per size.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "hud_text.h"
#include "ui_font.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) CHECK(fabs((double)(a) - (double)(b)) < 1e-6 * (1 + fabs((double)(b))))

static HudSample reading(double t, uint64_t f, uint64_t k) {  // k: how many of each counter's units have passed
    HudSample s = {.t = t, .frames = f, .gpu_ns = (int64_t)(k * 1000000), .rss_mb = 1100, .heap_mb = 700, .tex_live = 4000 + k, .tex_reused = k * 2, .wait_ns = (int64_t)(k * 100000)};
    s.c = (HudCounters){.draws = k * 300, .passes = k * 5, .flushes = k, .upload_bytes = k * 2097152, .fbcopy = k * 3, .compiles = k * 2,
                        .pipes = 400, .pipe_hits = 300};
    s.tex_created = k * 4;
    return s;
}

int main(void) {
    CHECK(gfxhost__hud_parse(NULL) == HUD_OFF && gfxhost__hud_parse("") == HUD_OFF && gfxhost__hud_parse("off") == HUD_OFF);
    CHECK(gfxhost__hud_parse("0") == HUD_OFF && gfxhost__hud_parse("fps") == HUD_FPS && gfxhost__hud_parse("1") == HUD_FPS);
    CHECK(gfxhost__hud_parse("frametime") == HUD_FRAMETIME && gfxhost__hud_parse("2") == HUD_FRAMETIME);
    CHECK(gfxhost__hud_parse("full") == HUD_FULL && gfxhost__hud_parse("3") == HUD_FULL && gfxhost__hud_parse("on") == HUD_FULL);
    CHECK(gfxhost__hud_parse("FULL") == -1 && gfxhost__hud_parse("fast") == -1 && gfxhost__hud_parse("4") == -1);
    CHECK(gfxhost__hud_size_parse(NULL) == HUD_SMALL && gfxhost__hud_size_parse("") == HUD_SMALL && gfxhost__hud_size_parse("small") == HUD_SMALL);
    CHECK(gfxhost__hud_size_parse("medium") == HUD_MEDIUM && gfxhost__hud_size_parse("1") == HUD_MEDIUM);
    CHECK(gfxhost__hud_size_parse("large") == HUD_LARGE && gfxhost__hud_size_parse("2") == HUD_LARGE && gfxhost__hud_size_parse("huge") == -1);

    CHECK(gfxhost__hud_corner_parse(NULL) == HUD_CORNER_TL && gfxhost__hud_corner_parse("") == HUD_CORNER_TL && gfxhost__hud_corner_parse("top-left") == HUD_CORNER_TL);
    CHECK(gfxhost__hud_corner_parse("top-right") == HUD_CORNER_TR && gfxhost__hud_corner_parse("1") == HUD_CORNER_TR);
    CHECK(gfxhost__hud_corner_parse("bottom-left") == HUD_CORNER_BL && gfxhost__hud_corner_parse("2") == HUD_CORNER_BL);
    CHECK(gfxhost__hud_corner_parse("bottom-right") == HUD_CORNER_BR && gfxhost__hud_corner_parse("3") == HUD_CORNER_BR);
    CHECK(gfxhost__hud_corner_parse("Top-Right") == -1 && gfxhost__hud_corner_parse("middle") == -1 && gfxhost__hud_corner_parse("4") == -1);

    // the menu's scale (height / 360), at least 1
    CHECK(gfxhost__hud_scale(0) == 1 && gfxhost__hud_scale(359) == 1 && gfxhost__hud_scale(360) == 1);
    CHECK(gfxhost__hud_scale(720) == 2 && gfxhost__hud_scale(1080) == 3 && gfxhost__hud_scale(1440) == 4);
    // the overlay's font ladder: base rung by the nearest capital height (height / 150) of Tiny5 1x (5),
    // m5x7 1x (7), Pixel Operator 16 1x (9), m5x7 2x (14), Pixel Operator 16 2x (18); medium +1 rung, large +2; beyond the top the top font at the next scale
#define RUNG(h, sz, f, s) do { HudRung r_ = gfxhost__hud_rung((h), (sz)); CHECK(r_.face == (f) && r_.s2 == (s)); } while (0)
    RUNG(0, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(480, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(720, HUD_SMALL, UI_FACE_OVERLAY, 2);
    RUNG(1080, HUD_SMALL, UI_FACE_OVL_M5X7, 2); RUNG(1440, HUD_SMALL, UI_FACE_OVL_PO16, 2); RUNG(2160, HUD_SMALL, UI_FACE_OVL_M5X7, 4);
    // odd sizes: 1278x692 and 800x480 are Tiny5, 1918x1052 (windowed 1080p) is m5x7, 1280x800 and 1366x768 Tiny5, 1920x1200 PO16 / m5x7 edge
    RUNG(692, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(480, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(1052, HUD_SMALL, UI_FACE_OVL_M5X7, 2);
    RUNG(768, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(800, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(1200, HUD_SMALL, UI_FACE_OVL_M5X7, 2);   // (1200: tie 7 / 9: the smaller)
    RUNG(1201, HUD_SMALL, UI_FACE_OVL_PO16, 2); RUNG(900, HUD_SMALL, UI_FACE_OVERLAY, 2); RUNG(901, HUD_SMALL, UI_FACE_OVL_M5X7, 2);
    RUNG(1725, HUD_SMALL, UI_FACE_OVL_PO16, 2); RUNG(1726, HUD_SMALL, UI_FACE_OVL_M5X7, 4); RUNG(4320, HUD_SMALL, UI_FACE_OVL_PO16, 4);   // (8K: the 5th rung is a base there)
    // the size steps up the ladder; past the top, the top font at the next integer scales
    RUNG(720, HUD_MEDIUM, UI_FACE_OVL_M5X7, 2); RUNG(720, HUD_LARGE, UI_FACE_OVL_PO16, 2);
    RUNG(1080, HUD_MEDIUM, UI_FACE_OVL_PO16, 2); RUNG(1080, HUD_LARGE, UI_FACE_OVL_M5X7, 4);
    RUNG(1440, HUD_MEDIUM, UI_FACE_OVL_M5X7, 4); RUNG(1440, HUD_LARGE, UI_FACE_OVL_PO16, 4);
    RUNG(2160, HUD_MEDIUM, UI_FACE_OVL_PO16, 4); RUNG(2160, HUD_LARGE, UI_FACE_OVL_PO16, 6);   // (4K toasts PO16 2x, large 3x)
    { HudRung r = gfxhost__hud_rung_at(HUD_LADDER_N + 1); CHECK(r.face == UI_FACE_OVL_PO16 && r.s2 == 8); }   // beyond the top: PO16 3x -> 4x
    CHECK(gfxhost__hud_rung_base(2160) == 3 && gfxhost__hud_rung_base(1440) == 2 && gfxhost__hud_rung_base(1080) == 1 && gfxhost__hud_rung_base(720) == 0);
    CHECK(gfxhost__ui_cw(UI_FACE_OVL_PO16, 4) == 16 && gfxhost__ui_rh(UI_FACE_OVL_PO16, 4) == 26 && gfxhost__ui_cw(UI_FACE_OVL_PO16, 6) == 24 && gfxhost__ui_rh(UI_FACE_OVL_PO16, 6) == 39);
    for (uint32_t hh = 360; hh <= 2160; hh += 90) {  // small is never above medium, medium never above large; always whole
        int bs = gfxhost__hud_rung_base(hh);   // the ladder only goes up: a bigger window never gets a smaller rung; the size steps up one rung each
        CHECK(bs >= 0 && bs < HUD_LADDER_N && (hh == 360 || bs >= gfxhost__hud_rung_base(hh - 90)));
        for (int z = HUD_SMALL; z < HUD_LARGE; z++) {
            HudRung a = gfxhost__hud_rung(hh, z), b = gfxhost__hud_rung(hh, z + 1);
            CHECK(a.s2 % 2 == 0 && b.s2 % 2 == 0 && gfxhost__ui_rh(b.face, b.s2) >= gfxhost__ui_rh(a.face, a.s2));   // (a row never gets shorter)
        }
    }

    // the UI fonts (ui_font.h): the three faces are embedded and parse; the cells (Tiny5 5 x 9 at 1x, whole multiples;
    // Inconsolata 9 x 18 at 720p's menu scale, 14 x 27 at 1080p's); the atlases have ink in every printable glyph but the
    // space, the overlay's whole pixels only
    for (int f = 0; f < UI_FACES; f++) { size_t n = 0; CHECK(gfxhost__ui_font_data(f, &n) != NULL && n > 1000); }
    { size_t n = 1; CHECK(gfxhost__ui_font_data(UI_FACES, &n) == NULL && n == 0); }
    CHECK(gfxhost__ui_cw(UI_FACE_OVERLAY, 2) == 5 && gfxhost__ui_rh(UI_FACE_OVERLAY, 2) == 9);
    CHECK(gfxhost__ui_cw(UI_FACE_OVERLAY, 4) == 10 && gfxhost__ui_cw(UI_FACE_OVERLAY, 6) == 15 && gfxhost__ui_rh(UI_FACE_OVERLAY, 6) == 27);
    CHECK(gfxhost__ui_cw(UI_FACE_OVL_M5X7, 2) == 7 && gfxhost__ui_rh(UI_FACE_OVL_M5X7, 2) == 11 && gfxhost__ui_cw(UI_FACE_OVL_M5X7, 4) == 14 && gfxhost__ui_rh(UI_FACE_OVL_M5X7, 4) == 22);
    CHECK(gfxhost__ui_cw(UI_FACE_OVL_PO16, 2) == 8 && gfxhost__ui_rh(UI_FACE_OVL_PO16, 2) == 13);
    CHECK(gfxhost__ui_text_w(UI_FACE_OVL_M5X7, 2, "iii") == 9 && gfxhost__ui_text_w(UI_FACE_OVL_M5X7, 4, "iii") == 18 && gfxhost__ui_text_w(UI_FACE_OVL_PO16, 2, "iii") == 15);   // (proportional advances)
    CHECK(gfxhost__ui_cw(UI_FACE_BODY, 4) == 9 && gfxhost__ui_rh(UI_FACE_BODY, 4) == 18);
    CHECK(gfxhost__ui_cw(UI_FACE_BODY, 6) == 14 && gfxhost__ui_rh(UI_FACE_BODY, 6) == 27);
    CHECK(gfxhost__ui_text_w(UI_FACE_BODY, 4, "abc") == 27 && gfxhost__ui_text_w(UI_FACE_TITLE, 4, "Menu") > 0);
    CHECK(gfxhost__ui_text_w(UI_FACE_TITLE, 4, "MMMM") > gfxhost__ui_text_w(UI_FACE_TITLE, 4, "iiii"));   // (proportional)
    for (int f = 0; f < UI_FACES; f++) {
        UiAtlas at;
        CHECK(gfxhost__ui_atlas_bake(f, 4, &at) && at.w == UI_ATLAS_COLS * at.cw && at.h == UI_ATLAS_ROWS * at.rh);
        if (!at.px) continue;
        int lit = 0, grey = 0;
        for (int g = 32; g <= 126; g++) {   // (the ASCII slots)
            int n = 0;
            for (int y = 0; y < at.rh; y++)
                for (int x = 0; x < at.cw; x++) {
                    uint8_t v = at.px[(size_t)((g / UI_ATLAS_COLS) * at.rh + y) * (size_t)at.w + (size_t)((g % UI_ATLAS_COLS) * at.cw + x)];
                    n += v != 0, grey += v != 0 && v != 255;
                }
            if (g == ' ') CHECK(n == 0);
            lit += n > 0;
        }
        CHECK(lit == 94);
        if (gfxhost__ui_pixel(f)) CHECK(grey == 0 && at.s2 == 2 && at.cw == gfxhost__ui_cw(f, 2) && at.rh == gfxhost__ui_rh(f, 2));
        else CHECK(grey > 0);   // (antialiased)
        gfxhost__ui_atlas_free(&at);
    }

    // 60 fps for 1.5 s: presents every 1/60 s, a 40 ms hitch in the second half, readings every 0.5 s. The game thread uses
    // 3 ms of CPU a frame, the render thread 2 ms; frame 0 is the one the clocks start in
    Hud h = {0};
    HudView v = gfxhost__hud_view(&h);
    CHECK(!v.ok);
    double t = 10.0;
    uint64_t f = 0, k = 0;
    gfxhost__hud_frame(&h, t, 0, 0);
    gfxhost__hud_reading(&h, reading(t, f, k));
    CHECK(!gfxhost__hud_view(&h).ok);  // one reading: no window yet
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < 30; i++) {
            t += (r == 2 && i == 10) ? 1.0 / 60 + 0.040 : 1.0 / 60;
            f++;
            gfxhost__hud_frame(&h, t, (int64_t)(f * 3000000), (int64_t)(f * 2000000));
        }
        k = f;
        gfxhost__hud_reading(&h, reading(t, f, k));
    }
    CHECK(h.n == HUD_KEEP);  // the oldest was dropped
    v = gfxhost__hud_view(&h);
    CHECK(v.ok);
    double span = 60.0 / 60 + 0.040;  // the last two intervals: 60 frames and the hitch
    NEAR(v.span_s, span);
    NEAR(v.fps, 60 / span);
    NEAR(v.avg_ms, span * 1000 / 60);
    NEAR(v.max_ms, 1000.0 / 60 + 40);  // the hitch frame
    NEAR(v.p99_ms, 1000.0 / 60 + 40);  // 60 frames: the 99th percentile (nearest rank) is the slowest one
    NEAR(v.fps_low, 1000.0 / (1000.0 / 60 + 40));
    NEAR(v.game.avg, 3.0); NEAR(v.game.p99, 3.0); NEAR(v.game.max, 3.0);
    NEAR(v.render.avg, 2.0); NEAR(v.render.max, 2.0);
    NEAR(v.gpu_ms, 1.0);               // (1 ms of GPU per frame in the made-up readings)
    NEAR(v.wait_ms, 0.1);
    NEAR(v.draws_f, 300);
    NEAR(v.passes_f, 5);
    NEAR(v.flushes_f, 1);
    NEAR(v.upload_mbs, 60 * 2.0 / span);
    NEAR(v.fbcopy_s, 60 * 3 / span);
    NEAR(v.compile_s, 60 * 2 / span);
    NEAR(v.tex_created_s, 60 * 4 / span);
    NEAR(v.tex_reused_s, 60 * 2 / span);
    CHECK(v.tex_live == 4000 + 90 && v.rss_mb == 1100 && v.heap_mb == 700);
    CHECK(v.bound == HUD_BOUND_NONE);  // GPU 1 ms, CPU 3 ms of 17: capped by something else

    // p99 over many frames is not the max: 200 frames at 5 ms and 3 at 50 ms: rank ceil(0.99 * 203) = 202 -> the second slowest
    {
        Hud p = {0};
        double tt = 1.0;
        gfxhost__hud_frame(&p, tt, -1, -1);
        gfxhost__hud_reading(&p, reading(tt, 0, 0));
        for (int i = 0; i < 203; i++) { tt += i < 200 ? 0.005 : 0.050; gfxhost__hud_frame(&p, tt, -1, -1); }
        gfxhost__hud_reading(&p, reading(tt, 203, 203));
        HudView pv = gfxhost__hud_view(&p);
        NEAR(pv.p99_ms, 50);
        NEAR(pv.max_ms, 50);
        CHECK(pv.game.avg < 0 && pv.render.avg < 0 && pv.game.p99 < 0);  // no CPU clocks: blank
    }

    // the hitch leaves the window two readings after it: only the newest reading's own interval and the one before count
    for (int r = 0; r < 2; r++) {
        for (int i = 0; i < 30; i++) { t += 1.0 / 60; f++; gfxhost__hud_frame(&h, t, (int64_t)(f * 3000000), (int64_t)(f * 2000000)); }
        gfxhost__hud_reading(&h, reading(t, f, f));
    }
    CHECK(gfxhost__hud_view(&h).max_ms < 17);
    CHECK(gfxhost__hud_view(&h).p99_ms < 17);

    // bound tag: GPU busy against the frame time, else the busiest CPU thread
    {
        Hud g = h;
        HudSample *a0 = &g.s[0], *b0 = &g.s[g.n - 1];
        b0->gpu_ns = a0->gpu_ns + (int64_t)((double)(b0->frames - a0->frames) * 15e6);   // 15 ms of GPU a frame
        CHECK(gfxhost__hud_view(&g).bound == HUD_BOUND_GPU);
        b0->gpu_ns = a0->gpu_ns + (int64_t)((double)(b0->frames - a0->frames) * 5e6);
        CHECK(gfxhost__hud_view(&g).bound == HUD_BOUND_NONE);
        for (uint64_t i = 0; i < g.nf && i < HUD_FRAMES; i++) g.f[i].game_ms = 16;       // the game thread busy the whole frame
        CHECK(gfxhost__hud_view(&g).bound == HUD_BOUND_CPU);
        b0->gpu_ns = -1;                                                               // no GPU timer: the wait decides
        b0->wait_ns = a0->wait_ns + (int64_t)((double)(b0->frames - a0->frames) * 12e6);
        CHECK(gfxhost__hud_view(&g).bound == HUD_BOUND_GPU);
    }

    char L[HUD_LINES][HUD_LINE_MAX];
    HudInfo info = {.render_w = 1280, .render_h = 720, .out_w = 1920, .out_h = 1080, .drs = 0, .scaler = 1,
                    .cpu_ghz = 3.94, .gpu_mhz = 2700, .temp_c = 61.2};
    snprintf(info.driver, sizeof info.driver, "radv Mesa 26.0.1 / AMD Radeon 780M");
    // a fresh window for the text: the numbers of the first 1.5 s again
    Hud h2 = {0};
    t = 10.0, f = 0, k = 0;
    gfxhost__hud_frame(&h2, t, 0, 0);
    gfxhost__hud_reading(&h2, reading(t, f, k));
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < 30; i++) { t += (r == 2 && i == 10) ? 1.0 / 60 + 0.040 : 1.0 / 60; f++; gfxhost__hud_frame(&h2, t, (int64_t)(f * 3000000), (int64_t)(f * 2000000)); }
        k = f;
        gfxhost__hud_reading(&h2, reading(t, f, k));
    }
    v = gfxhost__hud_view(&h2);
    // fps: one line
    int n = gfxhost__hud_lines(&v, &info, HUD_FPS, L);
    CHECK(n == 1 && !strcmp(L[0], "57.7 fps"));
    HudView none = {0};
    n = gfxhost__hud_lines(&none, &info, HUD_FPS, L);
    CHECK(n == 1 && !strcmp(L[0], "-- fps"));
    n = gfxhost__hud_lines(&none, &info, HUD_FULL, L);
    CHECK(n == 1 && !strcmp(L[0], "-- fps"));
    // frametime: header, fps, frame, game, render, GPU: label 13 + three fields of 7
    n = gfxhost__hud_lines(&v, &info, HUD_FRAMETIME, L);
    CHECK(n == 6);
    for (int i = 0; i < n; i++) puts(L[i]);
    CHECK(!strcmp(L[0], "                 avg    p99    max"));
    CHECK(!strcmp(L[1], "fps (1%lo)      57.7   17.6       "));
    CHECK(!strcmp(L[2], "frame ms        17.3   56.7   56.7"));
    CHECK(!strcmp(L[3], "game ms          3.0    3.0    3.0") && !strcmp(L[4], "render ms        2.0    2.0    2.0"));
    CHECK(!strcmp(L[4], "render ms        2.0    2.0    2.0"));
    CHECK(!strcmp(L[5], "GPU ms           1.0              "));
    for (int i = 0; i < 5; i++) CHECK(strlen(L[i]) == 34);   // every row the same width: the columns line up
    // the decimal points sit in the same columns on every row that has the value
    CHECK(L[1][18] == '.' && L[2][18] == '.' && L[3][18] == '.' && L[4][18] == '.' && L[5][18] == '.');
    CHECK(L[1][25] == '.' && L[2][25] == '.' && L[3][32] == '.' && L[2][32] == '.' && L[4][32] == '.');
    // the bound state is a " (B)" suffix in the limiter row's label; the width never changes
    HudView gb = v;
    gb.bound = HUD_BOUND_GPU;
    n = gfxhost__hud_lines(&gb, &info, HUD_FRAMETIME, L);
    CHECK(!strcmp(L[5], "GPU ms (B)       1.0              ") && !strcmp(L[3], "game ms          3.0    3.0    3.0"));
    for (int i = 0; i < 6; i++) CHECK(strlen(L[i]) == 34);
    gb.bound = HUD_BOUND_CPU;  // game 3.0 > render 2.0
    n = gfxhost__hud_lines(&gb, &info, HUD_FRAMETIME, L);
    CHECK(!strcmp(L[3], "game ms (B)      3.0    3.0    3.0") && !strcmp(L[5], "GPU ms           1.0              "));
    gb.game.avg = 1.0;  // render is busier
    n = gfxhost__hud_lines(&gb, &info, HUD_FRAMETIME, L);
    CHECK(!strcmp(L[4], "render ms (B)    2.0    2.0    2.0"));
    for (int i = 0; i < 6; i++) CHECK(strlen(L[i]) == 34);
    // blank cells: no CPU clocks, no GPU timer
    HudView w = v;
    w.game = w.render = (HudStat){-1, -1, -1};
    w.gpu_ms = -1;
    n = gfxhost__hud_lines(&w, &info, HUD_FRAMETIME, L);
    CHECK(!strcmp(L[3], "game ms                           ") && !strcmp(L[4], "render ms                         "));
    CHECK(!strcmp(L[5], "GPU ms                            "));
    // a value too wide for its field
    w = v;
    w.avg_ms = 12345678.0;
    n = gfxhost__hud_lines(&w, &info, HUD_FRAMETIME, L);
    CHECK(strlen(L[2]) == 34 && !memcmp(L[2] + 13, "    ***", 7));

    // full: the table, then three columns (label 11, value 7, gap 2: 58 wide), then the text rows
    n = gfxhost__hud_lines(&v, &info, HUD_FULL, L);
    CHECK(n == 6 + 6 + 2);
    for (int i = 0; i < n; i++) { CHECK(strlen(L[i]) <= 58); puts(L[i]); }
    CHECK(!strcmp(L[6], "draws/f        300  passes/f         5  flushes/f        1"));
    CHECK(strstr(L[7], "upload MB/s") == L[7] + 0 && strstr(L[7], "fbcopy/s") == L[7] + 20 && strstr(L[7], "compiles/s") == L[7] + 40);
    CHECK(strstr(L[8], "tex live") == L[8] && strstr(L[8], "tex new/s") == L[8] + 20 && strstr(L[8], "reused/s") == L[8] + 40);
    CHECK(strstr(L[9], "pipelines") == L[9] && strstr(L[9], "cache hits") == L[9] + 20 && strstr(L[9], "hit %") == L[9] + 40);
    CHECK(strstr(L[9], "  400") && strstr(L[9], "  300") && strstr(L[9], "   75"));  // (400 made, 300 hits: 75 %)
    CHECK(strstr(L[10], "RAM MB") == L[10] && strstr(L[10], "GPU heap MB") == L[10] + 20 && strstr(L[10], "CPU GHz") == L[10] + 40);
    CHECK(strstr(L[10], "1100") && strstr(L[10], " 700") && strstr(L[10], " 3.9"));
    CHECK(strstr(L[11], "GPU MHz") == L[11] && strstr(L[11], "2700") && strstr(L[11], "temp C") == L[11] + 20 && strstr(L[11], "  61"));
    CHECK(!strcmp(L[12], "res 1280x720 -> 1920x1080  DRS off  scaler on"));
    CHECK(!strcmp(L[13], "radv Mesa 26.0.1 / AMD Radeon 780M"));
    // the value fields end at the same columns in every row (value at 11..17, 31..37, 51..57)
    for (int i = 6; i <= 10; i++) CHECK(strlen(L[i]) == 58 && L[i][17] != ' ' && L[i][37] != ' ' && L[i][18] == ' ' && L[i][19] == ' ');
    // no info (NULL): the rows that need it are left out
    n = gfxhost__hud_lines(&v, NULL, HUD_FULL, L);
    CHECK(n == 6 + 5);
    // the info's unknowns: blank fields, no driver row, no DRS / scaler words
    HudInfo bare = {.drs = -1, .scaler = -1, .cpu_ghz = -1, .gpu_mhz = -1, .temp_c = -1};
    n = gfxhost__hud_lines(&v, &bare, HUD_FULL, L);
    CHECK(n == 6 + 6 + 1 && !strcmp(L[12], "res -"));
    CHECK(strstr(L[11], "GPU MHz") && strlen(L[11]) == 58 - 20);  // (two columns: no blank third one)
    // no memory figures: blank
    w = v;
    w.rss_mb = -1, w.heap_mb = -1;
    n = gfxhost__hud_lines(&w, &info, HUD_FULL, L);
    CHECK(strstr(L[10], "RAM MB") == L[10] && !strstr(L[10], "1100"));
    // every line fits the pipeline's 64 columns (the box adds 2)
    n = gfxhost__hud_lines(&v, &info, HUD_FULL, L);
    for (int i = 0; i < n; i++) CHECK(strlen(L[i]) <= HUD_LINE_MAX - 2);

    // the frame-time graph: right of the table (columns 1..34), inside the box, rows 1..6 (header .. GPU ms)
    {
        HudGraphPlace g;
        CHECK(gfxhost__hud_graph_place(60, UI_FACE_OVERLAY, 2, &g));  // full at its narrowest: 58 columns + 2 (Tiny5 cells: 5 px at 1x)
        CHECK(g.x == HUD_GRAPH_COL * 5 && g.x > 35 * 5);  // after the table
        CHECK(g.x + g.w <= (60 - 1) * 5 && g.n == 23 * 5 && g.bar_w == 1 && g.w == g.n);  // inside the box, its blank margin kept
        CHECK(g.y == 9 && g.h == 51 && g.y + g.h <= 7 * 9 - 2);  // from the header row's top, a gap above the row under
        CHECK(g.n >= 100 && g.n <= HUD_GRAPH_MAX);
        CHECK(gfxhost__hud_graph_place(64, UI_FACE_OVERLAY, 6, &g) && g.bar_w == 3 && g.n == 27 * 5 && g.w == g.n * 3 && g.y == 27 && g.h == 153);
        CHECK(g.x + g.w <= 63 * 5 * 3);
        CHECK(gfxhost__hud_graph_place(64, UI_FACE_OVERLAY, 4, &g) && g.bar_w == 2 && g.n == 135 && g.w == 270 && g.y == 18 && g.x + g.w <= 63 * 10);  // 2x
        CHECK(gfxhost__hud_graph_place(HUD_GRAPH_COL + 1 + HUD_GRAPH_FT_COLS, UI_FACE_OVERLAY, 4, &g) && g.n == HUD_GRAPH_FT_COLS * 5);  // frametime's
        CHECK(!gfxhost__hud_graph_place(36, UI_FACE_OVERLAY, 2, &g) && !gfxhost__hud_graph_place(44, UI_FACE_OVERLAY, 4, &g));  // the plain 34-wide box: none
        // levels: 0 ms at the bottom, 50 ms and over at the top; the reference lines inside
        CHECK(gfxhost__hud_graph_y(0, 45, HUD_GRAPH_TOP_MS) == 45 && gfxhost__hud_graph_y(-1, 45, HUD_GRAPH_TOP_MS) == 45 && gfxhost__hud_graph_y(50, 45, HUD_GRAPH_TOP_MS) == 0 && gfxhost__hud_graph_y(99, 45, HUD_GRAPH_TOP_MS) == 0);
        // the automatic top: the smallest step holding the p99; the lines scale with it
        CHECK(gfxhost__hud_graph_step(5) == 20 && gfxhost__hud_graph_step(20) == 20 && gfxhost__hud_graph_step(21) == 25);
        CHECK(gfxhost__hud_graph_step(30) == 33.3 && gfxhost__hud_graph_step(40) == 50 && gfxhost__hud_graph_step(80) == 100 && gfxhost__hud_graph_step(900) == 200);
        CHECK(gfxhost__hud_graph_y(10, 40, 20.0) == 20 && gfxhost__hud_graph_y(20, 40, 20.0) == 0 && gfxhost__hud_graph_byte(10, 0, 20.0) == 64);
        CHECK(gfxhost__hud_graph_y(16.7, 45, HUD_GRAPH_TOP_MS) == 30 && gfxhost__hud_graph_y(33.3, 45, HUD_GRAPH_TOP_MS) == 15);
        CHECK(gfxhost__hud_graph_byte(-1, 16.7, HUD_GRAPH_TOP_MS) == 0 && gfxhost__hud_graph_byte(0, 16.7, HUD_GRAPH_TOP_MS) == 1 && gfxhost__hud_graph_byte(50, 0, HUD_GRAPH_TOP_MS) == 127);
        CHECK(gfxhost__hud_graph_byte(200, 0, HUD_GRAPH_TOP_MS) == 127 && gfxhost__hud_graph_byte(16.7, 0, HUD_GRAPH_TOP_MS) == 42);
        CHECK(gfxhost__hud_graph_byte(25.1, 16.7, HUD_GRAPH_TOP_MS) == (0x80 | 64) && gfxhost__hud_graph_byte(24.0, 16.7, HUD_GRAPH_TOP_MS) == 61);  // spike: over 1.5 x avg
        CHECK(gfxhost__hud_graph_byte(200, 16.7, HUD_GRAPH_TOP_MS) == 0xFF && !(gfxhost__hud_graph_byte(200, 0, HUD_GRAPH_TOP_MS) & 0x80));
        // the ring: the newest n, oldest first; the four series; 0 where not known
        Hud gh = {0};
        static uint8_t buf[HUD_S_N][HUD_GRAPH_MAX];
        uint8_t *o[HUD_S_N] = {buf[0], buf[1], buf[2], buf[3]};
        CHECK(gfxhost__hud_graph_bytes(&gh, 144, 16.7, HUD_GRAPH_TOP_MS, o) == 0);
        double tt = 1.0;
        int64_t gn = 0, rn = 0;
        gfxhost__hud_frame(&gh, tt, gn, rn);
        for (int i = 0; i < 600; i++) {
            tt += (i == 590 ? 40.0 : 16.0) / 1000.0;
            gn += 5000000, rn += 8000000;  // 5 ms game, 8 ms render a frame
            gfxhost__hud_frame(&gh, tt, gn, rn);
            if (i % 2) gfxhost__hud_frame_gpu(&gh, 10.0);
        }
        int k = gfxhost__hud_graph_bytes(&gh, 144, 16.7, HUD_GRAPH_TOP_MS, o);
        CHECK(k == 144);
        CHECK(o[0][143] == gfxhost__hud_graph_byte(16.0, 16.7, HUD_GRAPH_TOP_MS) && (o[0][134] & 0x80) && (o[0][134] & 127) == 102);  // frame 590 = 9 before the newest
        CHECK(o[1][143] == gfxhost__hud_graph_byte(5.0, 0, HUD_GRAPH_TOP_MS) && o[2][143] == gfxhost__hud_graph_byte(8.0, 0, HUD_GRAPH_TOP_MS) && !(o[1][134] & 0x80));
        CHECK(o[3][143] == gfxhost__hud_graph_byte(10.0, 0, HUD_GRAPH_TOP_MS) && o[3][142] == 0);
        CHECK(gfxhost__hud_graph_bytes(&gh, 1000, 16.7, HUD_GRAPH_TOP_MS, o) == HUD_GRAPH_MAX);
        Hud few = {0};
        gfxhost__hud_frame(&few, 1.0, -1, -1), gfxhost__hud_frame(&few, 1.016, -1, -1), gfxhost__hud_frame(&few, 1.032, -1, -1);
        CHECK(gfxhost__hud_graph_bytes(&few, 144, 0, HUD_GRAPH_TOP_MS, o) == 2 && o[3][0] == 0 && o[1][0] == 0 && o[0][0] == gfxhost__hud_graph_byte(16.0, 0, HUD_GRAPH_TOP_MS));
    }

    {   // overlay v3 (owner 11-18, meter pitch 5): the sizes table of the mock (art/ui-style/scripts/overlay_v3.py with
        // range(5,30); Tiny5 at x1 / x2 / x3, plate edge to plate edge) and its fit check; then every ladder rung, both modes
        static HudOvList L;
        static const struct { int s2, fw, fh, cw, ch; } sz[3] = {{2, 310, 131, 140, 187}, {4, 616, 258, 278, 373}, {6, 926, 389, 418, 560}};
        for (int i = 0; i < 3; i++) {
            int n = gfxhost__hud_ov_layout(HUD_OV_FULL, UI_FACE_OVERLAY, sz[i].s2, NULL, &L);
            if (n || L.w != sz[i].fw || L.h != sz[i].fh)
                fprintf(stderr, "  full x%d: %dx%d (want %dx%d) frame %d load %d mem %d graph %d table %d pitches %d/%d issues %d %s\n", sz[i].s2 / 2,
                        L.w, L.h, sz[i].fw, sz[i].fh, L.frame_w, L.load_w, L.mem_w, L.graph_w, L.table_w, L.pitch_load, L.pitch_mem, n, L.issue);
            CHECK(n == 0 && L.w == sz[i].fw && L.h == sz[i].fh);
            CHECK(L.pitch_load >= HUD_OV_PITCH_MIN * L.t && L.pitch_mem >= HUD_OV_PITCH_MIN * L.t);
            CHECK(L.load_w + L.gap + L.mem_w == L.frame_w);   // (the lower row fills the frame's width exactly)
            n = gfxhost__hud_ov_layout(HUD_OV_COMPACT, UI_FACE_OVERLAY, sz[i].s2, NULL, &L);
            if (n || L.w != sz[i].cw || L.h != sz[i].ch)
                fprintf(stderr, "  compact x%d: %dx%d (want %dx%d) table %d meters %d/%d left %d/%d issues %d %s\n", sz[i].s2 / 2, L.w, L.h, sz[i].cw, sz[i].ch,
                        L.table_w, L.meter_load, L.meter_mem, L.left_load, L.left_mem, n, L.issue);
            CHECK(n == 0 && L.w == sz[i].cw && L.h == sz[i].ch);
        }
        static const uint32_t hs[] = {480, 720, 1080, 1440, 2160, 4320};
        for (unsigned i = 0; i < sizeof hs / sizeof *hs; i++)
            for (int size = HUD_SMALL; size <= HUD_LARGE; size++)
                for (int mode = HUD_OV_FULL; mode <= HUD_OV_COMPACT; mode++) {
                    HudRung r = gfxhost__hud_rung(hs[i], size);
                    int n = gfxhost__hud_ov_layout(mode, r.face, r.s2, NULL, &L);
                    if (n) fprintf(stderr, "  %up size %d mode %d face %d s2 %d: %s\n", hs[i], size, mode, r.face, r.s2, L.issue);
                    CHECK(n == 0 && L.w > 0 && L.h > 0 && L.n < HUD_OV_ITEMS);
                    if (!size && !mode) printf("  overlay v3 %up: face %d x%d full %dx%d\n", hs[i], r.face, r.s2 / 2, L.w, L.h);
                }
        // real numbers lay out inside the worst-case slots
        HudView v = {.ok = true, .fps = 59.8, .fps_low = 40.3, .avg_ms = 16.9, .p99_ms = 24.8, .max_ms = 30.9, .game = {1.3, 1.9, 3.8},
                     .render = {0.9, 2.0, 3.6}, .gpu_ms = 5.3, .heap_mb = 509, .bound = HUD_BOUND_GPU};
        HudOvIn in = {.v = &v, .out_h = 1080, .driver = "RADV RENOIR", .cpu_pct = 38, .gpu_pct = 31, .cpu_ghz = 3.4, .gpu_mhz = 2000,
                      .temp_c = 38, .rss_mb = 803, .ram_mb = 16384, .vram_total_mb = 4096, .tex_live = 1389, .upload_mbs = 8.3,
                      .budget_ms = gfxhost__hud_budget_ms(16.9), .span_s = 1.2};
        CHECK(gfxhost__hud_ov_layout(HUD_OV_FULL, UI_FACE_OVL_M5X7, 2, &in, &L) == 0);
        int seen = 0;
        for (int i = 0; i < L.n; i++) {
            if (L.it[i].kind != HUD_OV_TEXT_I) continue;
            seen |= !strcmp(L.it[i].s, "1% low") << 0 | !strcmp(L.it[i].s, "1080p") << 1 | !strcmp(L.it[i].s, "RADV RENOIR") << 2;
            seen |= !strcmp(L.it[i].s, "803M/16G") << 3 | !strcmp(L.it[i].s, "509M/4G") << 4 | !strcmp(L.it[i].s, "M/s") << 5;
            seen |= (!strcmp(L.it[i].s, "GPU ms") && L.it[i].col == HUD_OC_TXT) << 6;   // (the bound row's label is bright)
            seen |= !strcmp(L.it[i].s, "33") << 7 | !strcmp(L.it[i].s, "17") << 8;
        }
        CHECK(seen == 0x1FF);
        for (int i = 0; i < L.n; i++)
            if (L.it[i].kind == HUD_OV_METER) CHECK(L.it[i].b >= 1 && L.it[i].b <= 10 && L.it[i].a >= 5);
        CHECK(fabs(gfxhost__hud_budget_ms(0) - 1000.0 / 60) < 1e-9 && fabs(gfxhost__hud_budget_ms(16.9) - 1000.0 / 60) < 1e-9);
        CHECK(fabs(gfxhost__hud_budget_ms(33.4) - 1000.0 / 30) < 1e-9 && fabs(gfxhost__hud_budget_ms(50) - 1000.0 / 20) < 1e-9);
        char d[40];
        gfxhost__hud_ov_driver("radv", "Mesa 26.0.3", "AMD Radeon Graphics (RADV RENOIR)", d, sizeof d);
        CHECK(!strcmp(d, "RADV RENOIR"));
        gfxhost__hud_ov_driver("turnip", "Mesa 26.1.0-devel", "Turnip Adreno (TM) 643", d, sizeof d);
        CHECK(!strcmp(d, "Turnip Adreno 643"));
        gfxhost__hud_ov_driver("Mali", "v1.r38p1-01eac0", "Mali-G610", d, sizeof d);
        CHECK(!strcmp(d, "Mali-G610"));
        gfxhost__hud_ov_mem(803, 16384, d, sizeof d);
        CHECK(!strcmp(d, "803M/16G"));
        gfxhost__hud_ov_mem(509, 512, d, sizeof d);
        CHECK(!strcmp(d, "509M/512M"));
        gfxhost__hud_ov_mem(-1, 512, d, sizeof d);
        CHECK(!strcmp(d, "-"));
    }

    puts(fails ? "FAIL" : "PASS t_core_hud");
    return fails != 0;
}
