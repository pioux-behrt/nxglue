// HUD layers (src/nvn/hud_layers.c, gfxhost_hud.h, CONTRACTS §1.32): the calls' arguments and limits, image ids,
// replacement and free, the placement rule for every anchor, the linear fade with made-up times, and the snapshot the
// render thread draws (quads, uploads handed over, a freed image's version 0, the live flag). No GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hud_layers.h"
#include "ui_font.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-3f)
#define MS 1000000ull
#define E_INVALID 0x100u
#define E_LIMIT 0x113u

static uint8_t px[8 * 8 * 4];
static GfxhostHudSprite spr(uint32_t image, uint32_t anchor, int32_t x, int32_t y) {
    return (GfxhostHudSprite){.size = sizeof(GfxhostHudSprite), .image = image, .anchor = anchor, .x = x, .y = y,
                              .scale = 1, .alpha = 1};
}
static HudLayerSnap snap;
static void drop_uploads(void) {
    for (int i = 0; i < snap.nup; i++) free(snap.up[i].px);
    snap.nup = 0;
}

static void t_args(void) {
    gfxhost__hud_layers_reset();
    uint32_t id = 0;
    static uint8_t big[4];
    CHECK(gfxhost_hud_image(NULL, NULL, 8, 8, &id) == E_INVALID);
    CHECK(gfxhost_hud_image(NULL, px, 8, 8, NULL) == E_INVALID);
    CHECK(gfxhost_hud_image(NULL, px, 0, 8, &id) == E_INVALID);
    CHECK(gfxhost_hud_image(NULL, big, 1025, 1, &id) == E_LIMIT);
    CHECK(gfxhost_hud_image(NULL, big, 1, 1025, &id) == E_LIMIT);
    CHECK(id == 0 && !gfxhost__hud_layers_live);   // (refused calls change nothing)
    CHECK(gfxhost_hud_image(NULL, px, 8, 8, &id) == 0 && id != 0);
    CHECK(gfxhost__hud_layers_live);
    uint32_t bad = id + 0x100u;   // (another generation of the same slot)
    CHECK(gfxhost_hud_image(NULL, px, 8, 8, &bad) == E_INVALID);
    CHECK(gfxhost_hud_image_free(NULL, bad) == E_INVALID);
    CHECK(gfxhost_hud_image_free(NULL, 0) == E_INVALID);
    GfxhostHudSprite s[GFXHOST_HUD_SPRITES + 1];
    for (int i = 0; i <= (int)GFXHOST_HUD_SPRITES; i++) s[i] = spr(id, GFXHOST_HUD_ANCHOR_TOP_LEFT, 0, 0);
    CHECK(gfxhost_hud_layer_set(NULL, GFXHOST_HUD_LAYERS, s, 1) == E_INVALID);   // bad layer index
    CHECK(gfxhost_hud_layer_set(NULL, 0, NULL, 1) == E_INVALID);
    CHECK(gfxhost_hud_layer_set(NULL, 0, NULL, 0) == 0);                          // (empty: NULL is fine)
    CHECK(gfxhost_hud_layer_set(NULL, 0, s, GFXHOST_HUD_SPRITES + 1) == E_LIMIT);  // n > 16
    CHECK(gfxhost_hud_layer_set(NULL, 0, s, GFXHOST_HUD_SPRITES) == 0);
    GfxhostHudSprite b = s[0];
    b.size = 4; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.anchor = 5; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.anchor = 0x200; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.anchor = GFXHOST_HUD_ANCHOR_CENTRE | GFXHOST_HUD_ANCHOR_SCALED; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == 0);
    b = s[0], b.scale = 0; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.scale = NAN; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.scale = 65; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.alpha = 1.5f; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.alpha = -0.1f; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.image = 0; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.src_x = 4, b.src_w = 5, b.src_h = 1; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);  // past the edge
    b = s[0], b.src_x = 4, b.src_w = 4, b.src_y = 7, b.src_h = 1; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == 0);
    b = s[0], b.src_x = 8, b.src_w = 1, b.src_h = 1; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);
    b = s[0], b.src_x = 0xFFFFFFFFu, b.src_w = 2, b.src_h = 1; CHECK(gfxhost_hud_layer_set(NULL, 1, &b, 1) == E_INVALID);  // (no wrap)
    CHECK(gfxhost_hud_layer_fade(NULL, GFXHOST_HUD_LAYERS, 0, 0) == E_INVALID);
    CHECK(gfxhost_hud_layer_fade(NULL, 0, 2, 0) == E_INVALID);
    CHECK(gfxhost_hud_layer_fade(NULL, 0, NAN, 0) == E_INVALID);
    CHECK(gfxhost_hud_layer_fade(NULL, 0, 0.5f, 0) == 0);
    // the image table's limit
    gfxhost__hud_layers_reset();
    uint32_t ids[GFXHOST_HUD_IMAGES];
    for (uint32_t i = 0; i < GFXHOST_HUD_IMAGES; i++) { ids[i] = 0; CHECK(gfxhost_hud_image(NULL, px, 1, 1, &ids[i]) == 0); }
    uint32_t more = 0;
    CHECK(gfxhost_hud_image(NULL, px, 1, 1, &more) == E_LIMIT);
    CHECK(gfxhost_hud_image_free(NULL, ids[3]) == 0);
    CHECK(gfxhost_hud_image(NULL, px, 1, 1, &more) == 0 && more != ids[3] && (more & 0xFF) == (ids[3] & 0xFF));  // (slot reused, new id)
    CHECK(gfxhost_hud_image_free(NULL, ids[3]) == E_INVALID);   // (the old id stays dead)
    gfxhost__hud_layers_reset();
    CHECK(!gfxhost__hud_layers_live);
}

static void t_place(void) {
    float r[4];
    GfxhostHudSprite s = spr(1, GFXHOST_HUD_ANCHOR_TOP_LEFT, 3, 4);
    // a 1280 x 720 viewport letterboxed at (100, 50) in the window
    gfxhost__hud_place(&s, 8, 8, 100, 50, 1280, 720, r);
    CHECK(NEAR(r[0], 103) && NEAR(r[1], 54) && NEAR(r[2], 111) && NEAR(r[3], 62));
    s.anchor = GFXHOST_HUD_ANCHOR_TOP_RIGHT, s.x = -3, s.y = 4;
    gfxhost__hud_place(&s, 8, 8, 100, 50, 1280, 720, r);
    CHECK(NEAR(r[0], 100 + 1280 - 8 - 3) && NEAR(r[1], 54) && NEAR(r[2], 100 + 1280 - 3));
    s.anchor = GFXHOST_HUD_ANCHOR_BOTTOM_LEFT, s.x = 2, s.y = -2;
    gfxhost__hud_place(&s, 8, 8, 100, 50, 1280, 720, r);
    CHECK(NEAR(r[0], 102) && NEAR(r[3], 50 + 720 - 2) && NEAR(r[1], 50 + 720 - 2 - 8));
    s.anchor = GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT, s.x = -8, s.y = -8, s.scale = 2;
    gfxhost__hud_place(&s, 8, 4, 0, 0, 64, 32, r);
    CHECK(NEAR(r[0], 64 - 16 - 8) && NEAR(r[1], 32 - 8 - 8) && NEAR(r[2], 64 - 8) && NEAR(r[3], 32 - 8));
    s.anchor = GFXHOST_HUD_ANCHOR_CENTRE, s.x = 0, s.y = 0, s.scale = 1;
    gfxhost__hud_place(&s, 8, 8, 0, 0, 64, 32, r);
    CHECK(NEAR(r[0], 28) && NEAR(r[1], 12) && NEAR(r[2], 36) && NEAR(r[3], 20));
    // SCALED: offsets and scale in 720-line units: a 1440-line viewport doubles them
    s.anchor = GFXHOST_HUD_ANCHOR_TOP_LEFT | GFXHOST_HUD_ANCHOR_SCALED, s.x = 10, s.y = 5;
    gfxhost__hud_place(&s, 8, 8, 0, 0, 2560, 1440, r);
    CHECK(NEAR(r[0], 20) && NEAR(r[1], 10) && NEAR(r[2], 36) && NEAR(r[3], 26));
    // whole pixels: a fractional viewport origin rounds the sprite's origin
    s.anchor = GFXHOST_HUD_ANCHOR_TOP_LEFT, s.x = s.y = 0;
    gfxhost__hud_place(&s, 8, 8, 10.6f, 0.4f, 100, 100, r);
    CHECK(NEAR(r[0], 11) && NEAR(r[1], 0) && NEAR(r[2], 19));
}

static void t_fade(void) {
    gfxhost__hud_layers_reset();
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 0), 1));   // (a layer starts at 1)
    CHECK(gfxhost__hud_layer_fade_at(2, 0, 400, 1000 * MS) == 0);
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 1000 * MS), 1));
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 1100 * MS), 0.75f));
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 1200 * MS), 0.5f));
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 1400 * MS), 0));
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 9000 * MS), 0));
    // a fade started mid-way starts from the value now
    CHECK(gfxhost__hud_layer_fade_at(2, 1, 1000, 1400 * MS) == 0);   // (from 0)
    CHECK(gfxhost__hud_layer_fade_at(2, 0, 100, 1900 * MS) == 0);    // (at 0.5)
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 1950 * MS), 0.25f));
    CHECK(gfxhost__hud_layer_fade_at(2, 0.8f, 0, 1800 * MS) == 0);   // ms 0: at once (also with a clock read earlier)
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(2, 1800 * MS), 0.8f));
    CHECK(NEAR(gfxhost__hud_layer_alpha_at(3, 1800 * MS), 1));       // (the others untouched)
}

static void t_snapshot(void) {
    gfxhost__hud_layers_reset();
    uint32_t a = 0, b = 0;
    memset(px, 0x40, sizeof px);
    CHECK(gfxhost_hud_image(NULL, px, 8, 8, &a) == 0);
    CHECK(gfxhost_hud_image(NULL, px, 4, 2, &b) == 0);
    gfxhost__hud_layers_frame(0, 0, 0, 64, 32, &snap);
    CHECK(snap.n == 0 && snap.nup == 2);   // (no layer yet: the uploads only)
    CHECK(snap.up[0].w == 8 && snap.up[0].h == 8 && snap.up[0].px && snap.up[0].px[5] == 0x40);
    CHECK(snap.ver[snap.up[0].slot] == snap.up[0].ver && snap.ver[snap.up[1].slot] == snap.up[1].ver);
    drop_uploads();
    gfxhost__hud_layers_frame(0, 0, 0, 64, 32, &snap);
    CHECK(snap.nup == 0);                  // (taken once)
    GfxhostHudSprite s[2] = {spr(a, GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT, 0, 0), spr(b, GFXHOST_HUD_ANCHOR_TOP_LEFT, 1, 1)};
    s[0].alpha = 0.5f;
    s[1].src_x = 1, s[1].src_w = 2, s[1].src_h = 1;
    CHECK(gfxhost_hud_layer_set(NULL, 5, &s[0], 1) == 0);
    CHECK(gfxhost_hud_layer_set(NULL, 1, &s[1], 1) == 0);
    gfxhost__hud_layers_frame(0, 0, 0, 64, 32, &snap);
    CHECK(snap.n == 2);
    CHECK(snap.q[0].slot == (b & 0xFF) - 1 && NEAR(snap.q[0].x0, 1) && NEAR(snap.q[0].x1, 3) && NEAR(snap.q[0].u0, 1) && NEAR(snap.q[0].u1, 3)
          && NEAR(snap.q[0].v1, 1));       // (layer 1 before layer 5)
    CHECK(NEAR(snap.q[1].x0, 56) && NEAR(snap.q[1].y0, 24) && NEAR(snap.q[1].alpha, 0.5f));
    // a fade multiplies; a layer at 0 drops out
    CHECK(gfxhost__hud_layer_fade_at(5, 0, 100, 0) == 0);
    gfxhost__hud_layers_frame(50 * MS, 0, 0, 64, 32, &snap);
    CHECK(snap.n == 2 && NEAR(snap.q[1].alpha, 0.25f));
    gfxhost__hud_layers_frame(100 * MS, 0, 0, 64, 32, &snap);
    CHECK(snap.n == 1);
    // replacement: same id, new version, an upload; a smaller image cuts the source rect
    uint32_t keep = b;
    CHECK(gfxhost_hud_image(NULL, px, 2, 1, &b) == 0 && b == keep);
    gfxhost__hud_layers_frame(100 * MS, 0, 0, 64, 32, &snap);
    CHECK(snap.nup == 1 && snap.up[0].w == 2 && snap.n == 1 && NEAR(snap.q[0].u0, 1) && NEAR(snap.q[0].u1, 2) && snap.q[0].ver == snap.up[0].ver);
    drop_uploads();
    // free: its sprites draw nothing, its version is 0 (the GPU copy goes); live stays while the layer has sprites
    CHECK(gfxhost_hud_image_free(NULL, b) == 0);
    gfxhost__hud_layers_frame(100 * MS, 0, 0, 64, 32, &snap);
    CHECK(snap.n == 0 && snap.ver[(b & 0xFF) - 1] == 0 && gfxhost__hud_layers_live);
    CHECK(gfxhost_hud_layer_set(NULL, 1, NULL, 0) == 0 && gfxhost_hud_layer_set(NULL, 5, NULL, 0) == 0);
    CHECK(gfxhost__hud_layers_live);       // (image a is still live)
    CHECK(gfxhost_hud_image_free(NULL, a) == 0);
    CHECK(gfxhost__hud_layers_live);       // (until the render thread has seen the free)
    gfxhost__hud_layers_frame(100 * MS, 0, 0, 64, 32, &snap);
    CHECK(!gfxhost__hud_layers_live && snap.n == 0 && snap.nup == 0);
    // pixels replaced twice before a frame: only the last is handed over (the first is freed)
    uint32_t c = 0;
    CHECK(gfxhost_hud_image(NULL, px, 1, 1, &c) == 0 && gfxhost_hud_image(NULL, px, 2, 2, &c) == 0);
    gfxhost__hud_layers_frame(0, 0, 0, 64, 32, &snap);
    CHECK(snap.nup == 1 && snap.up[0].w == 2);
    drop_uploads();
    gfxhost__hud_layers_reset();
}

// text lines (gfxhost_hud_text, §1.33): images made, stacked sprites, replace keeps the id, removal, limits
static void t_text(void) {
    gfxhost__hud_layers_reset();
    gfxhost__hud_text_reset();
    CHECK(gfxhost_hud_text(NULL, GFXHOST_HUD_LAYERS, 0, "x", 0) == E_INVALID);
    CHECK(gfxhost_hud_text(NULL, 7, GFXHOST_HUD_TEXT_LINES, "x", 0) == E_INVALID);
    CHECK(gfxhost_hud_text(NULL, 7, 0, "x", GFXHOST_HUD_ANCHOR_TOP_LEFT | GFXHOST_HUD_ANCHOR_SCALED) == E_INVALID);
    char big[GFXHOST_HUD_TEXT_MAX + 2];
    memset(big, 'a', sizeof big - 1), big[sizeof big - 1] = 0;
    CHECK(gfxhost_hud_text(NULL, 7, 0, big, 0) == E_LIMIT);
    CHECK(!gfxhost__hud_layers_live);
    CHECK(gfxhost_hud_text(NULL, 7, 0, "Coins 12", GFXHOST_HUD_ANCHOR_TOP_RIGHT) == 0);
    CHECK(gfxhost_hud_text(NULL, 7, 3, "Lives 3", GFXHOST_HUD_ANCHOR_TOP_RIGHT) == 0);
    CHECK(gfxhost_hud_text(NULL, 7, 1, "bottom", GFXHOST_HUD_ANCHOR_BOTTOM_LEFT) == 0);
    CHECK(gfxhost__hud_layers_live);
    gfxhost__hud_layers_frame(0, 0, 0, 1280, 720, &snap);
    CHECK(snap.n == 3 && snap.nup == 3);
    // the image: the box colour in a corner, white ink somewhere, height = a row + padding
    UiAtlas a;
    CHECK(gfxhost__ui_atlas_bake(UI_FACE_OVERLAY, 2, &a));
    int white = 0;
    for (int i = 0; i < snap.nup; i++) {
        CHECK(snap.up[i].h == (uint32_t)a.rh + 4);
        CHECK(snap.up[i].px[3] == 160 && snap.up[i].px[0] == 0);
        for (uint32_t k = 0; k < snap.up[i].w * snap.up[i].h; k++) white += snap.up[i].px[4 * k] == 255;
    }
    CHECK(white > 0);
    // lines 0 and 3 stack down from the top-right corner at 720 lines: x ends 8 px in, line 3 below line 0
    CHECK(NEAR(snap.q[0].x1, 1280 - 8) && NEAR(snap.q[0].y0, 8));
    CHECK(NEAR(snap.q[2].x1, 1280 - 8) && snap.q[2].y0 > snap.q[0].y1);
    CHECK(NEAR(snap.q[1].x0, 8) && NEAR(snap.q[1].y1, 720 - 8));   // line 1, bottom-left
    CHECK(NEAR(snap.q[0].y1 - snap.q[0].y0, 2.0f * (float)(a.rh + 4)));
    gfxhost__ui_atlas_free(&a);
    drop_uploads();
    // replacing a line keeps its image id (one upload, still 3 quads); removing one drops its quad
    CHECK(gfxhost_hud_text(NULL, 7, 0, "Coins 13", GFXHOST_HUD_ANCHOR_TOP_RIGHT) == 0);
    gfxhost__hud_layers_frame(0, 0, 0, 1280, 720, &snap);
    CHECK(snap.n == 3 && snap.nup == 1);
    drop_uploads();
    CHECK(gfxhost_hud_text(NULL, 7, 3, NULL, 0) == 0 && gfxhost_hud_text(NULL, 7, 1, "", 0) == 0);
    gfxhost__hud_layers_frame(0, 0, 0, 1280, 720, &snap);
    CHECK(snap.n == 1);
    drop_uploads();
    CHECK(gfxhost_hud_text(NULL, 7, 0, NULL, 0) == 0);
    gfxhost__hud_layers_frame(0, 0, 0, 1280, 720, &snap);
    CHECK(snap.n == 0);
    drop_uploads();
    gfxhost__hud_layers_reset();
    gfxhost__hud_text_reset();
}

int main(void) {
    t_args();
    t_place();
    t_fade();
    t_snapshot();
    t_text();
    if (fails) { fprintf(stderr, "t_core_hudlayers: %d failed\n", fails); return 1; }
    printf("t_core_hudlayers: ok\n");
    return 0;
}
