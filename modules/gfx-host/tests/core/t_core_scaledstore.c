// tests/core/t_core_scaledstore.c: compute stores into a resolution-scaled texture (storage_side.h). One game fills a
// 1600x900 RGBA8 render target (its light data) from 4 compute dispatches a frame; the target is scalable, and its
// storage view was a 1x1 dummy at every scale, so the stores were dropped and the whole field drew dark (render scale
// 0.667 and 1x alike; NXGLUE_DEBUG_FEATURE=-scale lit it). Now: exactly 1x a direct view, other scales a game-size side image
// (blitted in, stored to, blitted back), graphics stages the dummy as before. No GPU: the path and rectangle rules only.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "vulkan/storage_side.h"

static void t_path(void) {
    CHECK(sside_path(false, 1, 1, 1, 1, true) == SSIDE_DIRECT);              // not scalable
    CHECK(sside_path(false, 0.667f, 0.667f, 0.667f, 0.667f, false) == SSIDE_DIRECT);
    CHECK(sside_path(true, 1, 1, 1, 1, true) == SSIDE_DIRECT);               // scalable at exactly 1x: its own image
    CHECK(sside_path(true, 1, 1, 1, 1, false) == SSIDE_DIRECT);
    CHECK(sside_path(true, 0.667f, 0.667f, 0.667f, 0.667f, true) == SSIDE_SIDE);   // the dark field's case
    CHECK(sside_path(true, 0.667f, 0.667f, 0.667f, 0.667f, false) == SSIDE_NONE);  // (a graphics stage: no blit in a pass)
    CHECK(sside_path(true, 0.667f, 0.667f, 1, 1, true) == SSIDE_SIDE);       // Dynamic: full allocation, part drawn
    CHECK(sside_path(true, 2, 2, 2, 2, true) == SSIDE_SIDE);                 // above 1x
    CHECK(sside_path(true, 1, 0.5f, 1, 1, true) == SSIDE_SIDE);
}

static void t_rect_1x_and_0667(void) {
    // 1600x900 at 1x (image 1600x900): side and contents both whole
    SsideRect r = sside_rect(1600, 900, 1600, 900, 0, 1, 1);
    CHECK(r.side_w == 1600 && r.side_h == 900 && r.img_w == 1600 && r.img_h == 900);
    // at 0.667: the image 1067x600, the contents the same
    r = sside_rect(1600, 900, 1067, 600, 0, 0.667f, 0.667f);
    CHECK(r.side_w == 1600 && r.side_h == 900);
    CHECK(r.img_w == 1067 && r.img_h == 600);
    // level 1: 800x450 game texels, 534x300 rounded, clamped to the image's level (533x300)
    r = sside_rect(1600, 900, 1067, 600, 1, 0.667f, 0.667f);
    CHECK(r.side_w == 800 && r.side_h == 450);
    CHECK(r.img_w == 533 && r.img_h == 300);
    // Dynamic: a full-size allocation drawn at 0.5 uses its top-left part
    r = sside_rect(1600, 900, 1600, 900, 0, 0.5f, 0.5f);
    CHECK(r.img_w == 800 && r.img_h == 450 && r.side_w == 1600);
    // 2x: the contents are twice the game size
    r = sside_rect(1600, 900, 3200, 1800, 0, 2, 2);
    CHECK(r.img_w == 3200 && r.img_h == 1800 && r.side_w == 1600 && r.side_h == 900);
    // tiny levels never reach 0
    r = sside_rect(4, 2, 3, 1, 4, 0.667f, 0.667f);
    CHECK(r.side_w == 1 && r.side_h == 1 && r.img_w == 1 && r.img_h == 1);
}

static const th_case cases[] = {
    TH_CASE(t_path, "dark field 12-02"),
    TH_CASE(t_rect_1x_and_0667, "dark field 12-02"),
};
TH_MAIN(cases)
