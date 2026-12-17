// tests/core/t_core_screens.c: an outside renderer's screens in the window (src/nvn/screen_layout.h, CONTRACTS §1.40
// Screens, HOST_ABI 45). Pure, no GPU: every layout at landscape, portrait and square windows, the four rotations, swap,
// one to four screens: the drawn rects inside the window, the screens' shapes kept, no two opaque screens over each
// other, the map round trip (an image pixel -> the window -> the same screen and pixel); then the exact rects of the
// 3DS shapes in a 320 x 180 window (the ones tests/capture/extpresent.c -screens checks by pixel).
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include "screen_layout.h"
#include <string.h>
#include "ext_screens.h"
#include "gfxhost_vk_external.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static const float wins[][2] = {{320, 180}, {180, 320}, {1920, 1080}, {1080, 1920}, {800, 480}, {640, 640}, {2560, 1080}};
static const ScreenIn ds3[4] = {{5.0f / 3.0f, 1, 400, 240, 0}, {4.0f / 3.0f, 0, 320, 240, 0}, {1.0f, 0, 256, 256, 0}, {2.0f, 0, 128, 64, 0}};

static void t_invariants(void) {
    for (unsigned wi = 0; wi < sizeof wins / sizeof *wins; wi++)
        for (uint32_t n = 1; n <= 4; n++)
            for (uint32_t l = 0; l < SCREEN_LAYOUT_N; l++)
                for (uint32_t rot = 0; rot < 4; rot++)
                    for (uint32_t sw = 0; sw < 2; sw++)
                        for (uint32_t integer = 0; integer < 2; integer++) {
                            ScreenArea a = {.x = 7, .y = 3, .w = wins[wi][0], .h = wins[wi][1], .layout = l, .swap = sw, .rot = rot};
                            ScreenIn in[4];
                            for (uint32_t i = 0; i < n; i++) in[i] = ds3[i], in[i].integer = integer;
                            ScreenRect r[4];
                            CHECK(screen_layout(&a, in, n, r), "layout %u n %u", l, n);
                            uint32_t rl = screen_layout_resolve(&a, n), nvis = 0;
                            for (uint32_t i = 0; i < n; i++) {
                                if (!r[i].visible) continue;
                                nvis++;
                                CHECK(r[i].x >= a.x && r[i].y >= a.y && r[i].x + r[i].w <= a.x + a.w + 0.01f &&
                                      r[i].y + r[i].h <= a.y + a.h + 0.01f, "inside: win %u l %u rot %u screen %u: %.0f,%.0f %.0fx%.0f",
                                      wi, l, rot, i, r[i].x, r[i].y, r[i].w, r[i].h);
                                CHECK(r[i].x == floorf(r[i].x) && r[i].w == floorf(r[i].w), "whole pixels");
                                CHECK(r[i].rot == rot, "rot");
                                float sh = rot & 1 ? r[i].h / r[i].w : r[i].w / r[i].h;
                                float tol = 2.5f / fminf(r[i].w, r[i].h) * in[i].aspect + 0.01f;
                                if (!integer || (rot & 1) == 0)
                                    CHECK(fabsf(sh - in[i].aspect) <= tol + (integer ? 0.0f : 0.0f), "shape: win %u l %u rot %u screen %u: %.3f vs %.3f",
                                          wi, l, rot, i, sh, in[i].aspect);
                                // the round trip at five points of the image
                                const float pts[5][2] = {{0.5f, 0.5f}, {0.1f, 0.1f}, {0.9f, 0.1f}, {0.1f, 0.9f}, {0.9f, 0.9f}};
                                for (int p = 0; p < 5; p++) {
                                    float sx = pts[p][0] * (float)in[i].w, sy = pts[p][1] * (float)in[i].h, wx, wy, mx, my;
                                    uint32_t inside;
                                    screen_unmap(r, in, i, sx, sy, &wx, &wy);
                                    uint32_t s = screen_map(r, in, n, wx, wy, UINT32_MAX, &mx, &my, &inside);
                                    bool covered = s != i && r[s].opacity < 1;   // (under the overlay: the overlay's)
                                    CHECK(inside && (s == i || covered), "map: win %u l %u rot %u screen %u point %d -> %u", wi, l, rot, i, p, s);
                                    if (s == i) {
                                        float px = (float)in[i].w / r[i].w * (rot & 1 ? r[i].w / r[i].h * ((float)in[i].h / (float)in[i].w) : 1);
                                        (void)px;
                                        float tolp = 1.0f + 2.0f * fmaxf((float)in[i].w, (float)in[i].h) / fminf(r[i].w, r[i].h);
                                        CHECK(fabsf(mx - sx) <= tolp && fabsf(my - sy) <= tolp, "map: win %u l %u rot %u screen %u point %d: "
                                              "%.1f,%.1f -> %.1f,%.1f", wi, l, rot, i, p, sx, sy, mx, my);
                                    }
                                }
                            }
                            uint32_t want = rl == SCREEN_MAIN_ONLY || rl == SCREEN_SUB_ONLY || rl == SCREEN_SINGLE_HUD ? 1 : rl == SCREEN_SUB_OVERLAY ? 2 : n;
                            CHECK(nvis == want, "visible: win %u n %u l %u (%u) rot %u: %u, want %u", wi, n, l, rl, rot, nvis, want);
                            for (uint32_t i = 0; i < n; i++)   // (opaque screens never over each other)
                                for (uint32_t j = i + 1; j < n; j++) {
                                    if (!r[i].visible || !r[j].visible || r[i].opacity < 1 || r[j].opacity < 1) continue;
                                    bool ov = r[i].x < r[j].x + r[j].w && r[j].x < r[i].x + r[i].w && r[i].y < r[j].y + r[j].h &&
                                              r[j].y < r[i].y + r[i].h;
                                    CHECK(!ov, "overlap: win %u l %u rot %u screens %u %u", wi, l, rot, i, j);
                                }
                        }
}

static void rect_is(const ScreenRect *r, float x, float y, float w, float h, const char *what) {
    CHECK(r->visible && r->x == x && r->y == y && r->w == w && r->h == h, "%s: %.0f,%.0f %.0fx%.0f, want %.0f,%.0f %.0fx%.0f",
          what, r->x, r->y, r->w, r->h, x, y, w, h);
}
// the 3DS shapes (5:3 main, 4:3 sub) in 320 x 180 (tests/capture/extpresent.c -screens uses the same numbers)
static void t_exact(void) {
    ScreenRect r[2];
    ScreenArea a = {.w = 320, .h = 180};
    a.layout = SCREEN_STACKED; screen_layout(&a, ds3, 2, r);
    rect_is(&r[0], 85, 0, 150, 90, "stacked main"), rect_is(&r[1], 100, 90, 120, 90, "stacked sub");
    a.layout = SCREEN_SIDE; screen_layout(&a, ds3, 2, r);
    rect_is(&r[0], 0, 37, 178, 106, "side main"), rect_is(&r[1], 178, 37, 142, 106, "side sub");
    a.layout = SCREEN_MAIN_ONLY; screen_layout(&a, ds3, 2, r);
    rect_is(&r[0], 10, 0, 300, 180, "main only"); CHECK(!r[1].visible, "main only: no sub");
    a.layout = SCREEN_AUTO; screen_layout(&a, ds3, 2, r);   // (landscape: main large)
    rect_is(&r[0], 0, 15, 250, 150, "auto main"), rect_is(&r[1], 250, 113, 70, 52, "auto sub");
    a.layout = SCREEN_SUB_ONLY; screen_layout(&a, ds3, 2, r);
    rect_is(&r[1], 40, 0, 240, 180, "sub only"); CHECK(!r[0].visible, "sub only: no main");
    a.layout = SCREEN_SUB_OVERLAY; screen_layout(&a, ds3, 2, r);
    rect_is(&r[0], 10, 0, 300, 180, "overlay main"), rect_is(&r[1], 118, 117, 84, 63, "overlay sub");
    CHECK(r[1].opacity > 0.59f && r[1].opacity < 0.61f && r[1].order > r[0].order, "overlay: translucent, drawn over");
    a.layout = SCREEN_STACKED, a.swap = 1; screen_layout(&a, ds3, 2, r);
    rect_is(&r[1], 100, 0, 120, 90, "stacked swap sub"), rect_is(&r[0], 85, 90, 150, 90, "stacked swap main");
    a.swap = 0, a.rot = 1; screen_layout(&a, ds3, 2, r);   // (a quarter turn clockwise: the column becomes a row, main at the right)
    rect_is(&r[0], 160, 0, 108, 180, "stacked rot90 main"), rect_is(&r[1], 52, 18, 108, 144, "stacked rot90 sub");
    a.layout = SCREEN_AUTO; CHECK(screen_layout_resolve(&a, 2) == SCREEN_STACKED, "auto, turned: portrait -> stacked");
    // the map: the sub's centre, a point in the bars (-> the wanted screen, clamped), and the main's top-left pixel turned
    a.layout = SCREEN_STACKED, a.rot = 0; screen_layout(&a, ds3, 2, r);
    float sx, sy;
    uint32_t in, s = screen_map(r, ds3, 2, 160, 135, UINT32_MAX, &sx, &sy, &in);
    CHECK(s == 1 && in && fabsf(sx - 160) < 2 && fabsf(sy - 120) < 2, "map sub centre: %u %u %.1f,%.1f", s, in, sx, sy);
    s = screen_map(r, ds3, 2, 5, 170, 1, &sx, &sy, &in);
    CHECK(s == 1 && !in && sx == 0 && fabsf(sy - 213.33f) < 0.1f, "map outside -> the sub, clamped: %u %u %.1f,%.1f", s, in, sx, sy);
    a.rot = 1; screen_layout(&a, ds3, 2, r);
    s = screen_map(r, ds3, 2, 160 + 108 - 0.5f, 0.5f, UINT32_MAX, &sx, &sy, &in);   // (rot90: the image's top-left is the rect's top-right)
    CHECK(s == 0 && in && sx < 3 && sy < 3, "map rot90 top-left: %u %.1f,%.1f", s, sx, sy);
    // refusals
    ScreenIn two_main[2] = {ds3[0], ds3[0]};
    CHECK(!screen_layout(&a, two_main, 2, r), "two main screens refused");
    ScreenIn no_main[1] = {ds3[1]};
    CHECK(!screen_layout(&a, no_main, 1, r), "no main screen refused");
    a.rot = 4; CHECK(!screen_layout(&a, ds3, 2, r), "rot 4 refused");
    // integer: 400x240 in 1920x1080 main-only -> 4x (1600 x 960), centred
    ScreenIn ig[1] = {ds3[0]};
    ig[0].integer = 1;
    ScreenArea b = {.w = 1920, .h = 1080, .layout = SCREEN_MAIN_ONLY};
    screen_layout(&b, ig, 1, r);
    rect_is(&r[0], 160, 60, 1600, 960, "integer 4x");
}


// (HOST_ABI 47) HUD widgets: exact rects of the 3DS shapes in 320 x 180 (tests/capture/extpresent.c -hud uses the same
// numbers), the map, the clip and the refusals; then every window, rotation and anchor: inside the area, the crop's
// shape kept, the widget's centre mapping to the crop's centre; the table's fallback and shown state (ext_screens.c)
static void t_hud(void) {
    ScreenRect r[2], wr[4];
    float crop[16];
    ScreenArea a = {.w = 320, .h = 180, .layout = SCREEN_SINGLE_HUD};
    CHECK(screen_layout_resolve(&a, 2) == SCREEN_SINGLE_HUD && screen_layout_resolve(&a, 1) == SCREEN_MAIN_ONLY, "hud resolve");
    screen_layout(&a, ds3, 2, r);
    rect_is(&r[0], 10, 0, 300, 180, "hud main"); CHECK(!r[1].visible, "hud: the sub not drawn whole");
    HudIn w[4] = {{.screen = 1, .sx = 240, .sy = 0, .sw = 80, .sh = 40, .anchor = 2},                          // top-right of the main
                  {.screen = 1, .sx = 240, .sy = 0, .sw = 80, .sh = 40, .anchor = 3, .flags = SCREEN_HUD_IN_WINDOW},  // the left bar
                  {.screen = 0, .sx = 0, .sy = 0, .sw = 10, .sh = 10},                                         // the main: not drawn
                  {.screen = 1, .sx = 300, .sy = 200, .sw = 80, .sh = 80, .anchor = 8, .scale = 2, .dx = -0.1f}};  // clipped to 20 x 40
    screen_hud(&a, ds3, 2, r, w, 4, wr, crop);
    rect_is(&wr[0], 250, 0, 60, 30, "hud top-right");
    rect_is(&wr[1], 0, 75, 60, 30, "hud in the window's left bar");
    CHECK(!wr[2].visible, "hud: a widget of the main screen is not drawn");
    CHECK(crop[12] == 300 && crop[13] == 200 && crop[14] == 20 && crop[15] == 40, "hud clip: %.0f,%.0f %.0fx%.0f", crop[12], crop[13], crop[14], crop[15]);
    rect_is(&wr[3], 262, 120, 30, 60, "hud clipped, scale 2, bottom-right, dx -0.1");
    CHECK(wr[0].order > r[0].order && wr[0].order > r[1].order && wr[3].order > wr[0].order, "hud: drawn over every screen, in table order");
    float sx, sy;
    uint32_t j = screen_hud_map(wr, crop, 4, 280, 15, &sx, &sy);
    CHECK(j == 0 && fabsf(sx - 280) < 1.5f && fabsf(sy - 20) < 1.5f, "hud map top-right centre: %u %.1f,%.1f", j, sx, sy);
    j = screen_hud_map(wr, crop, 4, 1, 76, &sx, &sy);
    CHECK(j == 1 && sx < 242 && sy < 2, "hud map bar widget top-left: %u %.1f,%.1f", j, sx, sy);
    CHECK(screen_hud_map(wr, crop, 4, 160, 90, &sx, &sy) == UINT32_MAX, "hud map: the main's middle is on no widget");
    // every window, rotation, anchor and both boxes
    for (unsigned wi = 0; wi < sizeof wins / sizeof *wins; wi++)
        for (uint32_t rot = 0; rot < 4; rot++)
            for (uint32_t an = 0; an < 9; an++)
                for (uint32_t box = 0; box < 2; box++) {
                    ScreenArea b = {.x = 7, .y = 3, .w = wins[wi][0], .h = wins[wi][1], .layout = SCREEN_SINGLE_HUD, .rot = rot};
                    screen_layout(&b, ds3, 2, r);
                    HudIn h = {.screen = 1, .sx = 32, .sy = 48, .sw = 128, .sh = 64, .anchor = an, .flags = box ? SCREEN_HUD_IN_WINDOW : 0,
                               .dx = 0.02f, .dy = -0.03f};
                    screen_hud(&b, ds3, 2, r, &h, 1, wr, crop);
                    CHECK(wr[0].visible && wr[0].rot == rot, "hud vis: win %u rot %u anchor %u", wi, rot, an);
                    CHECK(wr[0].x >= b.x && wr[0].y >= b.y && wr[0].x + wr[0].w <= b.x + b.w + 0.01f && wr[0].y + wr[0].h <= b.y + b.h + 0.01f,
                          "hud inside: win %u rot %u anchor %u box %u: %.0f,%.0f %.0fx%.0f", wi, rot, an, box, wr[0].x, wr[0].y, wr[0].w, wr[0].h);
                    float sh = rot & 1 ? wr[0].h / wr[0].w : wr[0].w / wr[0].h, want = 128.0f / 320.0f * ds3[1].aspect / (64.0f / 240.0f);
                    CHECK(fabsf(sh - want) <= 2.5f / fminf(wr[0].w, wr[0].h) * want + 0.01f, "hud shape: win %u rot %u: %.3f vs %.3f", wi, rot, sh, want);
                    j = screen_hud_map(wr, crop, 1, wr[0].x + wr[0].w / 2, wr[0].y + wr[0].h / 2, &sx, &sy);
                    float tol = 1.0f + 2.0f * 128.0f / fminf(wr[0].w, wr[0].h);
                    CHECK(j == 0 && fabsf(sx - 96) <= tol && fabsf(sy - 80) <= tol, "hud map centre: win %u rot %u anchor %u: %.1f,%.1f", wi, rot, an, sx, sy);
                }
    // the table (ext_screens.c): no table -> the fallback (the touch screen whole, bottom-right, the overlay's scale /
    // opacity); a table -> its shown widgets; hidden ones until shown by name
    gfxhost__ext_screens_test_reset();
    ExtHud got[SCREEN_HUD_MAX];
    uint32_t slot[SCREEN_HUD_MAX];
    uint64_t g0, g1;
    uint32_t k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &g0);
    CHECK(k == 1 && got[0].in.screen == 1 && got[0].in.anchor == 8 && got[0].in.sw == 320 && got[0].in.sh == 240 &&
          fabsf(got[0].in.scale - 0.35f) < 1e-6f && fabsf(got[0].opacity - 0.6f) < 1e-6f && !gfxhost__ext_hud_table(),
          "hud fallback: %u widget(s), screen %u anchor %u", k, got[0].in.screen, got[0].in.anchor);
    ExtHud t[2] = {{.in = {.screen = 1, .sw = 10, .sh = 10}, .name = "map", .opacity = 1},
                   {.in = {.screen = 1, .sw = 10, .sh = 10}, .name = "party", .flags = EXT_HUD_HIDDEN, .opacity = 1}};
    gfxhost__ext_hud_set(t, 2);
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &g1);
    CHECK(k == 1 && !strcmp(got[0].name, "map") && slot[0] == 0 && g1 != g0 && gfxhost__ext_hud_table(), "hud table: the hidden one left out (%u)", k);
    CHECK(gfxhost__ext_hud_visible("party", true) == GFXHOST_OK && gfxhost__ext_hud_visible("nope", true) == GFXHOST_E_INVALID, "hud visible");
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &g0);
    CHECK(k == 2 && !strcmp(got[1].name, "party") && slot[1] == 1 && g0 == g1, "hud: shown by name, same table (%u)", k);
    gfxhost__ext_hud_set(NULL, 0);
}

// (HOST_ABI 51) sets, bars, safe margin, integer snap, top-align, AUTO -> SINGLE_HUD, the scale row (pure), then the
// sets' state in ext_screens.c: masks, the hold, a set's layout under the rows, hud_rects and NO_TOUCH in the map
static bool overlaps(const ScreenRect *a, const ScreenRect *b) {
    return a->x < b->x + b->w && b->x < a->x + a->w && a->y < b->y + b->h && b->y < a->y + a->h;
}
static bool inside_rect(const ScreenRect *a, const ScreenRect *b) {   // a inside b
    return a->x >= b->x - 0.01f && a->y >= b->y - 0.01f && a->x + a->w <= b->x + b->w + 0.01f && a->y + a->h <= b->y + b->h + 0.01f;
}
static void t_hud_sets(void) {
    ScreenRect r[2], wr[2];
    float crop[8];
    // bars: a 80 x 40 crop of the 4:3 sub, bottom-right, PREFER_BARS; exact at rotation 0
    const HudIn bar = {.screen = 1, .sx = 240, .sy = 200, .sw = 80, .sh = 40, .anchor = 8, .flags = SCREEN_HUD_PREFER_BARS};
    CHECK(screen_hud_top(&bar, 1) == 1, "hud top: bars + bottom anchor");
    HudIn nb = bar;
    nb.anchor = 2;
    CHECK(screen_hud_top(&nb, 1) == 0, "hud top: a top anchor does not");
    nb = bar, nb.flags = 0;
    CHECK(screen_hud_top(&nb, 1) == 0, "hud top: no bars flag does not");
    static const struct { float w, h, safe; uint32_t top; float mx, my, mw, mh, x, y, ww, hh; const char *what; } bx[] = {
        {1920, 1080, 0, 1, 60, 0, 1800, 1080, 1500, 900, 360, 180, "16:9: bars of 60 too small, over the picture"},
        {1920, 1200, 0, 1, 0, 0, 1920, 1152, 1536, 960, 384, 192, "16:10: a bar of 48 below, over the picture"},
        {1600, 1200, 0.02f, 1, 0, 0, 1600, 960, 1256, 1016, 320, 160, "4:3: main at the top, the widget in the strip below, safe 24"},
        {1600, 1200, 0.02f, 0, 0, 120, 1600, 960, 1280, 920, 320, 160, "4:3 not top-aligned: a bar of 120 too small, over the picture"},
        {2560, 1080, 0, 1, 380, 0, 1800, 1080, 2200, 900, 360, 180, "21:9: in the right bar"},
        {1080, 1920, 0, 1, 0, 0, 1080, 648, 864, 1812, 216, 108, "upright: main at the top, the widget at the window's bottom"},
    };
    for (unsigned c = 0; c < sizeof bx / sizeof *bx; c++) {
        ScreenArea a = {.w = bx[c].w, .h = bx[c].h, .layout = SCREEN_SINGLE_HUD, .hud_top = bx[c].top, .hud_safe = bx[c].safe};
        CHECK(screen_layout(&a, ds3, 2, r), "bars layout %s", bx[c].what);
        rect_is(&r[0], bx[c].mx, bx[c].my, bx[c].mw, bx[c].mh, bx[c].what);
        screen_hud(&a, ds3, 2, r, &bar, 1, wr, crop);
        rect_is(&wr[0], bx[c].x, bx[c].y, bx[c].ww, bx[c].hh, bx[c].what);
        bool in_bar = !overlaps(&wr[0], &r[0]);
        for (uint32_t rot = 1; rot < 4; rot++) {   // (the same choice, turned; inside the window; wholly in a bar or over the picture)
            ScreenArea b = a;
            b.rot = rot, b.x = 5, b.y = 9;
            if (rot & 1) b.w = a.h, b.h = a.w;
            screen_layout(&b, ds3, 2, r);
            screen_hud(&b, ds3, 2, r, &bar, 1, wr, crop);
            ScreenRect win = {.x = b.x, .y = b.y, .w = b.w, .h = b.h};
            CHECK(wr[0].visible && inside_rect(&wr[0], &win), "bars rot %u %s: inside the window", rot, bx[c].what);
            CHECK(in_bar ? !overlaps(&wr[0], &r[0]) : inside_rect(&wr[0], &r[0]), "bars rot %u %s: %s", rot, bx[c].what,
                  in_bar ? "in a bar" : "over the picture");
        }
    }
    // the scale row multiplies the size, not the offset
    {
        ScreenArea a = {.w = 1920, .h = 1080, .layout = SCREEN_SINGLE_HUD, .hud_scale = 1.5f};
        screen_layout(&a, ds3, 2, r);
        screen_hud(&a, ds3, 2, r, &bar, 1, wr, crop);
        rect_is(&wr[0], 1320, 810, 540, 270, "the scale row 1.5");
        HudIn off = bar;
        off.dx = -0.1f, off.flags = 0;
        screen_hud(&a, ds3, 2, r, &off, 1, wr, crop);
        rect_is(&wr[0], 1212, 810, 540, 270, "scale 1.5, dx -0.1 main heights (108 px, unscaled)");
    }
    // the safe margin of a window-anchored widget; none for one on the main screen
    {
        ScreenArea a = {.w = 1920, .h = 1080, .layout = SCREEN_SINGLE_HUD, .hud_safe = 0.05f};
        screen_layout(&a, ds3, 2, r);
        HudIn h[2] = {{.screen = 1, .sw = 80, .sh = 40, .anchor = 0, .flags = SCREEN_HUD_IN_WINDOW},
                      {.screen = 1, .sw = 80, .sh = 40, .anchor = 0}};
        screen_hud(&a, ds3, 2, r, h, 2, wr, crop);
        rect_is(&wr[0], 54, 54, 360, 180, "safe 0.05: 54 px from the window's corner");
        rect_is(&wr[1], 60, 0, 360, 180, "safe: not for a widget on the main screen");
    }
    // integer: the whole multiple of the crop's pixels nearest the asked height
    {
        ScreenArea a = {.w = 1920, .h = 1080, .layout = SCREEN_SINGLE_HUD};
        screen_layout(&a, ds3, 2, r);
        HudIn h = {.screen = 1, .sw = 64, .sh = 32, .anchor = 0, .flags = SCREEN_HUD_INTEGER, .scale = 0.5f};
        screen_hud(&a, ds3, 2, r, &h, 1, wr, crop);
        rect_is(&wr[0], 60, 0, 128, 64, "integer: 72 px asked -> 2x");
        a.hud_scale = 1.25f;
        screen_hud(&a, ds3, 2, r, &h, 1, wr, crop);
        rect_is(&wr[0], 60, 0, 192, 96, "integer: 90 px asked -> 3x");
        h.scale = 0.05f, a.hud_scale = 0;
        screen_hud(&a, ds3, 2, r, &h, 1, wr, crop);
        rect_is(&wr[0], 60, 0, 64, 32, "integer: at least 1x");
        h.scale = 8;
        screen_hud(&a, ds3, 2, r, &h, 1, wr, crop);
        CHECK(wr[0].w == 1920 && wr[0].h == 960, "integer: at most what fits (%.0fx%.0f)", wr[0].w, wr[0].h);
        for (uint32_t rot = 0; rot < 4; rot++) {
            ScreenArea b = {.w = rot & 1 ? 1080 : 1920, .h = rot & 1 ? 1920 : 1080, .layout = SCREEN_SINGLE_HUD, .rot = rot};
            screen_layout(&b, ds3, 2, r);
            h.scale = 0.5f;
            screen_hud(&b, ds3, 2, r, &h, 1, wr, crop);
            CHECK((rot & 1 ? wr[0].h : wr[0].w) == 128 && (rot & 1 ? wr[0].w : wr[0].h) == 64, "integer rot %u: %.0fx%.0f", rot, wr[0].w, wr[0].h);
        }
    }
    // AUTO -> SINGLE_HUD for a port whose default is the HUD
    {
        ScreenArea a = {.w = 1920, .h = 1080, .layout = SCREEN_AUTO, .auto_hud = 1};
        CHECK(screen_layout_resolve(&a, 2) == SCREEN_SINGLE_HUD, "auto_hud landscape");
        a.w = 1080, a.h = 1920;
        CHECK(screen_layout_resolve(&a, 2) == SCREEN_STACKED, "auto_hud upright: stacked");
        a.auto_hud = 2;
        CHECK(screen_layout_resolve(&a, 2) == SCREEN_SINGLE_HUD, "auto_hud 2 (TALL_HUD): upright too");
        a.auto_hud = 0, a.w = 1920, a.h = 1080;
        CHECK(screen_layout_resolve(&a, 2) == SCREEN_MAIN_LARGE, "auto: main large as before");
        a.auto_hud = 1, a.rot = 1;
        CHECK(screen_layout_resolve(&a, 2) == SCREEN_STACKED, "auto_hud: a quarter turn makes it upright");
    }

    // the state (ext_screens.c): a table of three, sets with masks, a hold and a layout
    gfxhost__ext_screens_test_reset();
    ExtHud t[3] = {{.in = {.screen = 1, .sx = 0, .sy = 0, .sw = 80, .sh = 40, .anchor = 0}, .name = "a", .opacity = 1},
                   {.in = {.screen = 1, .sx = 80, .sy = 0, .sw = 80, .sh = 40, .anchor = 2}, .name = "b", .opacity = 1,
                    .flags = EXT_HUD_NO_TOUCH, .pub = GFXHOST_HUD_NO_TOUCH},
                   {.in = {.screen = 1, .sx = 0, .sy = 200, .sw = 80, .sh = 40, .anchor = 8}, .name = "c", .opacity = 1,
                    .flags = EXT_HUD_HIDDEN, .pub = GFXHOST_HUD_HIDDEN}};
    gfxhost__ext_hud_set(t, 3);
    CHECK(gfxhost__ext_hud_count() == 3, "hud count");
    ExtHudSet s[2] = {{.name = "field", .layout = EXT_HUD_KEEP, .mask = 0x3, .hold = 3},
                      {.name = "touch", .layout = SCREEN_MAIN_LARGE | 0x100u, .mask = 0x4}};
    gfxhost__ext_hud_sets(s, 2, 0.02f, 0);
    ExtHud got[SCREEN_HUD_MAX];
    uint32_t slot[SCREEN_HUD_MAX];
    uint64_t gen;
    uint32_t k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    CHECK(k == 2 && slot[0] == 0 && slot[1] == 1, "sets: none in effect: the table's flags (%u)", k);
    CHECK(gfxhost__ext_hud_pick("nope") == GFXHOST_E_INVALID, "sets: no such set");
    CHECK(gfxhost__ext_hud_pick("touch") == GFXHOST_OK, "sets: pick touch");
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    CHECK(k == 1 && slot[0] == 2, "sets: touch shows only c (%u, slot %u)", k, slot[0]);
    gfxhost__ext_hud_pick("field");
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    CHECK(k == 2 && slot[0] == 0 && slot[1] == 1, "sets: field at once (touch has no hold) (%u)", k);
    CHECK(gfxhost__ext_hud_visible("c", true) == GFXHOST_OK, "sets: hud_visible inside a set");
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    CHECK(k == 3, "sets: hud_visible shows c inside field (%u)", k);
    gfxhost__ext_hud_pick("touch");   // (field holds 3 frames: waits)
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    CHECK(k == 3, "sets: touch waits for field's hold (%u)", k);
    ScreenArea a = {.w = 1920, .h = 1080, .layout = SCREEN_SINGLE_HUD};
    screen_layout(&a, ds3, 2, r);
    for (int f = 1; f <= 3; f++) {
        gfxhost__ext_screens_publish(r, ds3, 2, 1, SCREEN_SINGLE_HUD, 0, 0);
        k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
        CHECK(f < 3 ? k == 3 : k == 1 && slot[0] == 2, "sets: hold frame %d: %u shown", f, k);
    }
    gfxhost__ext_hud_pick("field");
    gfxhost__ext_hud_pick("touch");   // (asked again while field holds: the set in effect drops the wait)
    gfxhost__ext_hud_pick("field");
    for (int f = 0; f < 4; f++) gfxhost__ext_screens_publish(r, ds3, 2, 1, SCREEN_SINGLE_HUD, 0, 0);
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    CHECK(k == 2, "sets: asking for the set in effect drops the waiting one (%u)", k);
    // a set's layout under the rows: the port's default is the HUD
    gfxhost__ext_screens_offer(0, SCREEN_SINGLE_HUD, 0, 0, 0);
    ScreenArea b;
    gfxhost__ext_screens_area(1920, 1080, 2, &b);
    CHECK(b.layout == SCREEN_SINGLE_HUD && fabsf(b.hud_safe - 0.02f) < 1e-6f && fabsf(b.hud_scale - 1) < 1e-6f,
          "area: field keeps the row's hud (%u, safe %.3f, scale %.2f)", b.layout, b.hud_safe, b.hud_scale);
    gfxhost__ext_hud_pick("touch");
    gfxhost__ext_screens_area(1920, 1080, 2, &b);
    CHECK(b.layout == SCREEN_MAIN_LARGE && b.swap == 1, "area: touch's layout and swap under hud + expand (%u, %u)", b.layout, b.swap);
    gfxhost__ext_screens_area(1920, 1080, 1, &b);
    CHECK(b.layout == SCREEN_SINGLE_HUD, "area: one screen a frame: no set layout (%u)", b.layout);
    CHECK(gfxhost__sv_screens_set(SCREEN_AUTO) >= 0, "row: auto");
    gfxhost__ext_screens_area(1920, 1080, 2, &b);
    CHECK(b.layout == SCREEN_MAIN_LARGE && b.auto_hud == 0, "area: auto resolved to the HUD counts as one screen: touch's layout (%u)", b.layout);
    gfxhost__ext_hud_pick("field");
    for (int f = 0; f < 4; f++) gfxhost__ext_screens_publish(r, ds3, 2, 1, SCREEN_SINGLE_HUD, 0, 0);
    gfxhost__ext_screens_area(1920, 1080, 2, &b);
    CHECK(b.layout == SCREEN_AUTO && b.auto_hud == 1 && screen_layout_resolve(&b, 2) == SCREEN_SINGLE_HUD, "area: auto -> hud, landscape");
    gfxhost__ext_screens_area(1080, 1920, 2, &b);
    CHECK(screen_layout_resolve(&b, 2) == SCREEN_STACKED, "area: auto upright stays stacked");
    gfxhost__ext_hud_pick("touch");
    CHECK(gfxhost__sv_screens_set(SCREEN_SIDE) >= 0, "row: side");
    gfxhost__ext_screens_area(1920, 1080, 2, &b);
    CHECK(b.layout == SCREEN_SIDE && b.swap == 0, "area: the player's two-screen layout wins over the set (%u)", b.layout);
    CHECK(gfxhost__sv_screens_set(SCREEN_SINGLE_HUD) >= 0, "row: hud");
    // hud_rects and NO_TOUCH in the map: a and b drawn, c not
    gfxhost__ext_hud_pick("field");
    for (int f = 0; f < 4; f++) gfxhost__ext_screens_publish(r, ds3, 2, 1, SCREEN_SINGLE_HUD, 0, 0);
    k = gfxhost__ext_hud_get(got, slot, ds3, 2, 1, &gen);
    HudIn hi[SCREEN_HUD_MAX];
    for (uint32_t i = 0; i < k; i++) hi[i] = got[i].in;
    ScreenRect hr[SCREEN_HUD_MAX];
    float hc[4 * SCREEN_HUD_MAX];
    screen_hud(&a, ds3, 2, r, hi, k, hr, hc);
    gfxhost__ext_hud_publish(hr, hc, got, slot, k);
    gfxhost__ext_screens_publish(r, ds3, 2, 1, SCREEN_SINGLE_HUD, 0, 0);
    GfxhostHudRect q[4];
    uint32_t nq = 0;
    CHECK(gfxhost__ext_hud_rects(q, 4, &nq) == GFXHOST_OK && nq == 2, "hud_rects: a and c (b is NO_TOUCH) (%u)", nq);
    CHECK(q[0].index == 0 && q[0].shown && q[0].x == hr[0].x && q[0].y == hr[0].y && q[0].w == hr[0].w && q[0].screen == 1 &&
          q[0].sw == 80 && q[0].sh == 40, "hud_rects: a drawn at %.0f,%.0f", q[0].x, q[0].y);
    CHECK(q[1].index == 2 && !q[1].shown && q[1].w == 0 && q[1].flags == GFXHOST_HUD_HIDDEN, "hud_rects: c not drawn");
    CHECK(gfxhost__ext_hud_rects(q, 1, &nq) == GFXHOST_E_LIMIT && nq == 2, "hud_rects: cap 1");
    uint32_t sc, in, hid;
    float px, py;
    CHECK(gfxhost__ext_screens_map(hr[0].x + hr[0].w / 2, hr[0].y + hr[0].h / 2, &sc, &in, &hid, &px, &py) == GFXHOST_OK &&
          sc == 1 && in == 1 && fabsf(px - 40) < 1.5f && fabsf(py - 20) < 1.5f, "map: a's centre -> the sub (%u %.1f,%.1f)", sc, px, py);
    CHECK(gfxhost__ext_screens_map(hr[1].x + hr[1].w / 2, hr[1].y + hr[1].h / 2, &sc, &in, &hid, &px, &py) == GFXHOST_OK &&
          !(sc == 1 && in == 1 && !hid), "map: b is NO_TOUCH: not its crop (%u inside %u hidden %u)", sc, in, hid);
    // a new table drops the sets
    gfxhost__ext_hud_set(t, 3);
    CHECK(gfxhost__ext_hud_pick("field") == GFXHOST_E_INVALID, "a new table drops the sets");
    gfxhost__ext_screens_test_reset();
}

int main(void) {
    t_invariants();
    t_exact();
    t_hud();
    t_hud_sets();
    printf("%s: t_core_screens (%d checks, %d failed)\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
