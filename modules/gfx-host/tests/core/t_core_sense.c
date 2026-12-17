// Sense aid (src/nvn/sense.c, gfxhost_sense.h, CONTRACTS §1.43): the level setting, the warmth bands, projection
// (in view, off to the side, behind; y up and y down), the compass bearing, the call's checks, the sprites per level,
// the stale list, the chime cue's steps and spacing, the atlas made and freed with the level, and the sense sprites
// coming first in the HUD layers' snapshot. Made-up times; no GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hud_layers.h"
#include "sense.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b, e) (fabsf((float)(a) - (float)(b)) < (e))
#define MS 1000000ull
#define E_INVALID 0x100u

// a camera at the origin looking down -z, y up, 90 degrees vertical, square (GL clip: w = -z)
static GfxhostSenseView cam(void) {
    GfxhostSenseView v = {.size = sizeof v, .eye = {0, 0, 0}, .fwd = {0, 0, -1}, .up = {0, 1, 0}};
    v.view_proj[0] = 1, v.view_proj[5] = 1, v.view_proj[10] = -1.002f, v.view_proj[11] = -1, v.view_proj[14] = -0.2f;
    return v;
}
static GfxhostSenseTarget tgt(float x, float y, float z, float r) {
    return (GfxhostSenseTarget){.size = sizeof(GfxhostSenseTarget), .pos = {x, y, z}, .radius = r};
}

static void t_parse(void) {
    CHECK(gfxhost__sense_parse("off") == 0 && gfxhost__sense_parse("chime") == 1);
    CHECK(gfxhost__sense_parse("markers") == 2 && gfxhost__sense_parse("view") == 3);
    CHECK(gfxhost__sense_parse("2") == 2 && gfxhost__sense_parse("4") == -1 && gfxhost__sense_parse("") == -1);
    CHECK(gfxhost__sense_parse(NULL) == -1 && gfxhost__sense_parse("Markers") == -1);
    gfxhost__sense_reset();
    unsetenv("NXGLUE_SENSE");
    CHECK(gfxhost__sense_level_now() == GFXHOST_SENSE_OFF);  // (the default)
    gfxhost__sense_reset();
    setenv("NXGLUE_SENSE", "chime", 1);
    CHECK(gfxhost_sense_level(NULL) == GFXHOST_SENSE_CHIME);
    gfxhost__sense_level = GFXHOST_SENSE_MARKERS;             // (the [video] row wins once set)
    CHECK(gfxhost_sense_level(NULL) == GFXHOST_SENSE_MARKERS);
    unsetenv("NXGLUE_SENSE");
}

static void t_band(void) {
    CHECK(gfxhost__sense_band(1, 60) == 3 && gfxhost__sense_band(15, 60) == 2);
    CHECK(gfxhost__sense_band(30, 60) == 1 && gfxhost__sense_band(50, 60) == 0);
    CHECK(gfxhost__sense_band(61, 60) == -1 && gfxhost__sense_band(1, 0) == -1 && gfxhost__sense_band(NAN, 60) == -1);
}

static void t_project(void) {
    GfxhostSenseView v = cam();
    float xy[2], w;
    CHECK(gfxhost__sense_project(&v, (float[3]){0, 0, -10}, 800, 600, 10, xy, &w) == 1);
    CHECK(NEAR(xy[0], 400, 1e-3f) && NEAR(xy[1], 300, 1e-3f) && NEAR(w, 10, 1e-4f));
    CHECK(gfxhost__sense_project(&v, (float[3]){5, 5, -10}, 800, 600, 10, xy, &w) == 1);
    CHECK(NEAR(xy[0], 600, 1e-3f) && NEAR(xy[1], 150, 1e-3f));  // (y up: above the centre is a smaller y)
    v.flags = GFXHOST_SENSE_VIEW_Y_DOWN;
    CHECK(gfxhost__sense_project(&v, (float[3]){5, 5, -10}, 800, 600, 10, xy, &w) == 1 && NEAR(xy[1], 450, 1e-3f));
    v.flags = 0;
    CHECK(gfxhost__sense_project(&v, (float[3]){30, 0, -10}, 800, 600, 10, xy, &w) == 0);  // off to the right
    CHECK(NEAR(xy[0], 790, 1e-3f) && NEAR(xy[1], 300, 1e-3f));
    CHECK(gfxhost__sense_project(&v, (float[3]){-3, 0, 10}, 800, 600, 10, xy, &w) == -1);  // behind, a bit left
    CHECK(NEAR(xy[0], 10, 1e-3f) && NEAR(xy[1], 300, 1e-3f));
    CHECK(gfxhost__sense_project(&v, (float[3]){0, 0, 10}, 800, 600, 10, xy, &w) == -1);   // straight behind
    CHECK(NEAR(xy[0], 400, 1e-3f) && NEAR(xy[1], 590, 1e-3f));
}

static void t_bearing(void) {
    GfxhostSenseView v = cam();
    CHECK(NEAR(gfxhost__sense_bearing(&v, (float[3]){0, 0, -10}), 0, 1e-5f));
    CHECK(NEAR(gfxhost__sense_bearing(&v, (float[3]){10, 3, 0}), 1.5707963f, 1e-5f));   // right (height ignored)
    CHECK(NEAR(gfxhost__sense_bearing(&v, (float[3]){-10, 0, 0}), -1.5707963f, 1e-5f));
    CHECK(NEAR(fabsf(gfxhost__sense_bearing(&v, (float[3]){0, 0, 10})), 3.1415926f, 1e-5f));
    v.fwd[1] = -0.5f;                                                                  // looking down: same bearings
    CHECK(NEAR(gfxhost__sense_bearing(&v, (float[3]){10, 0, 0}), 1.5707963f, 1e-5f));
}

static void t_frame(void) {
    gfxhost__hud_layers_reset();
    gfxhost__sense_reset();
    GfxhostSenseView v = cam();
    GfxhostSenseTarget t[3] = {tgt(0, 0, -5, 0.5f), tgt(-3, 0, 20, 0), tgt(0, 0, -200, 0)};  // near ahead, behind, too far
    GfxhostHudSprite s[SENSE_SPRITES];
    uint32_t cue = 9;
    // checks
    CHECK(gfxhost_sense_frame(NULL, NULL, t, 3, &cue) == E_INVALID);
    GfxhostSenseView bad = v;
    bad.size = 4;
    CHECK(gfxhost__sense_frame_at(&bad, t, 3, &cue, 0) == E_INVALID);
    bad = v, bad.eye[0] = NAN;
    CHECK(gfxhost__sense_frame_at(&bad, t, 3, &cue, 0) == E_INVALID);
    CHECK(gfxhost__sense_frame_at(&v, NULL, 3, &cue, 0) == E_INVALID);
    // off: accepted, no cue, no atlas, nothing drawn
    gfxhost__sense_level = GFXHOST_SENSE_OFF;
    CHECK(gfxhost__sense_frame_at(&v, t, 3, &cue, 1000 * MS) == 0 && cue == 0);
    CHECK(gfxhost__sense_sprites(1000 * MS, 1280, 720, s, SENSE_SPRITES) == 0 && !gfxhost__hud_layers_live);
    // chime: the compass only; the first target in range is a chime
    gfxhost__sense_level = GFXHOST_SENSE_CHIME;
    CHECK(gfxhost__sense_frame_at(&v, t, 3, &cue, 2000 * MS) == 0 && cue == GFXHOST_SENSE_CUE_CHIME);
    CHECK(gfxhost__hud_layers_live);                     // (the atlas is a live HUD image)
    uint32_t n = gfxhost__sense_sprites(2010 * MS, 1280, 720, s, SENSE_SPRITES);
    CHECK(n == 2);
    CHECK(s[0].src_x == 64 * SENSE_BANDS && NEAR(s[0].x + 32 * s[0].scale, 640, 1.0f));  // the ring, top centre
    CHECK(s[1].src_x == 64 * 3 && NEAR(s[1].x + 32 * s[1].scale, 640, 1.0f));            // hot, straight ahead
    CHECK(gfxhost__sense_sprites(2600 * MS, 1280, 720, s, SENSE_SPRITES) == 0);          // stale
    // the same band again: no chime; a closer band within 1.5 s: none; after: one
    GfxhostSenseTarget far1 = tgt(0, 0, -45, 0), mid = tgt(0, 0, -15, 0);
    gfxhost__sense_level = GFXHOST_SENSE_OFF;     // (off forgets the band; the atlas goes and comes back)
    CHECK(gfxhost__sense_frame_at(&v, NULL, 0, NULL, 9000 * MS) == 0);
    gfxhost__sense_level = GFXHOST_SENSE_CHIME;
    CHECK(gfxhost__sense_frame_at(&v, &far1, 1, &cue, 10000 * MS) == 0 && cue == GFXHOST_SENSE_CUE_CHIME);
    CHECK(gfxhost__sense_frame_at(&v, &far1, 1, &cue, 10100 * MS) == 0 && cue == 0);
    CHECK(gfxhost__sense_frame_at(&v, &mid, 1, &cue, 10200 * MS) == 0 && cue == 0);   // (too soon)
    CHECK(gfxhost__sense_frame_at(&v, &far1, 1, &cue, 12000 * MS) == 0 && cue == 0);  // (colder)
    CHECK(gfxhost__sense_frame_at(&v, &mid, 1, &cue, 12100 * MS) == 0 && cue == GFXHOST_SENSE_CUE_CHIME);
    CHECK(gfxhost__sense_frame_at(&v, NULL, 0, &cue, 14000 * MS) == 0 && cue == 0);   // (none)
    // markers: compass (2) + the near one (glow + ring) + a pip for the one behind; the far one is out of range
    gfxhost__sense_level = GFXHOST_SENSE_MARKERS;
    CHECK(gfxhost__sense_frame_at(&v, t, 3, NULL, 20000 * MS) == 0);
    n = gfxhost__sense_sprites(20000 * MS, 1280, 720, s, SENSE_SPRITES);
    CHECK(n == 5);
    CHECK(NEAR(s[2].x + 32 * s[2].scale, 640, 1.0f) && NEAR(s[2].y + 32 * s[2].scale, 360, 1.0f));  // at the target
    CHECK(s[4].scale * 64 < 16 && s[4].x < 40);          // the pip: small, on the left edge (behind, left)
    CHECK(gfxhost__sense_sprites(20000 * MS, 1280, 720, s, 3) <= 3);  // (max respected)
    // the HUD snapshot: the sense quads first
    static HudLayerSnap snap;
    gfxhost__hud_layers_frame(20000 * MS, 0, 0, 1280, 720, &snap);
    CHECK(snap.n == 5 && snap.nup == 1 && snap.up[0].w == SENSE_ATLAS_W);
    for (int i = 0; i < snap.nup; i++) free(snap.up[i].px);
    // view (level 3) draws as markers until the post-pass exists
    gfxhost__sense_level = GFXHOST_SENSE_VIEW;
    CHECK(gfxhost__sense_sprites(20000 * MS, 1280, 720, s, SENSE_SPRITES) == 5);
    // off again: the atlas goes
    gfxhost__sense_level = GFXHOST_SENSE_OFF;
    CHECK(gfxhost__sense_frame_at(&v, t, 3, &cue, 21000 * MS) == 0 && cue == 0);
    gfxhost__hud_layers_frame(21000 * MS, 0, 0, 1280, 720, &snap);
    CHECK(snap.n == 0);
    gfxhost__hud_layers_frame(21100 * MS, 0, 0, 1280, 720, &snap);
    CHECK(!gfxhost__hud_layers_live);
    // more than GFXHOST_SENSE_TARGETS: the nearest are kept
    static GfxhostSenseTarget many[100];
    for (int i = 0; i < 100; i++) many[i] = tgt(0, 0, -50.0f + 0.45f * (float)i, 0);  // nearest last
    gfxhost__sense_level = GFXHOST_SENSE_MARKERS;
    CHECK(gfxhost__sense_frame_at(&v, many, 100, NULL, 30000 * MS) == 0);
    n = gfxhost__sense_sprites(30000 * MS, 1280, 720, s, SENSE_SPRITES);
    CHECK(n == SENSE_SPRITES);
    gfxhost__sense_level = GFXHOST_SENSE_OFF;
    gfxhost__sense_frame_at(&v, NULL, 0, NULL, 31000 * MS);
    gfxhost__hud_layers_reset();
    gfxhost__sense_reset();
}

static void t_atlas(void) {
    static uint8_t px[SENSE_ATLAS_W * SENSE_ATLAS_H * 4];
    gfxhost__sense_atlas(px, 0x102030);
    const uint8_t *c0 = px + 4 * (32 * SENSE_ATLAS_W + 32), *edge = px + 4 * (0 * SENSE_ATLAS_W + 0);
    CHECK(c0[3] > 200 && edge[3] == 0);                  // a glow: opaque core, clear corner
    const uint8_t *ring = px + 4 * (32 * SENSE_ATLAS_W + 256 + 32 + 25), *rc = px + 4 * (32 * SENSE_ATLAS_W + 256 + 32);
    CHECK(ring[3] > 200 && rc[3] < 10);                  // the ring: solid at 0.78 of its radius, clear inside
    CHECK(ring[0] >= 0x10 && ring[0] < 0x40);            // its base colour (a little whiter)
}

int main(void) {
    t_parse();
    t_band();
    t_project();
    t_bearing();
    t_frame();
    t_atlas();
    if (fails) { fprintf(stderr, "t_core_sense: %d failed\n", fails); return 1; }
    printf("t_core_sense: ok\n");
    return 0;
}
