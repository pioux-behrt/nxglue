// G0: the window shape helpers (src/wide.c, CONTRACTS 6.10) over a fake gfx-host camera aspect and present count.
// SPDX-License-Identifier: MIT
#include "th.h"
#include <math.h>
#include <stdint.h>
#include "nxglue_wide.h"

static float f_aspect = 16.0f / 9.0f;
static uint64_t f_frame = 10;
float gfxhost_camera_aspect(void) { return f_aspect; }
uint64_t gfxhost_present_count(void) { return f_frame; }
static int near(float a, float b) { return fabsf(a - b) < 1e-4f; }

static void t_wide(void) {
    float xy[2] = {100, 50};
    nxglue_wide_spot(xy);
    CHECK(xy[0] == 100 && xy[1] == 50);                                   // no camera update yet: unchanged
    CHECK(near(nxglue_wide_aspect(), 16.0f / 9.0f) && nxglue_wide_factor() == 1.0f);
    f_aspect = 21.0f / 9.0f;
    CHECK(near(nxglue_wide_factor(), 21.0f / 16.0f));
    CHECK(near(nxglue_wide_camera(), 21.0f / 9.0f));
    nxglue_wide_spot(xy);
    CHECK(near(xy[0], 100 * 21.0f / 16.0f) && xy[1] == 50);             // wider: x scaled
    f_frame = 13, xy[0] = 100;
    nxglue_wide_spot(xy);
    CHECK(xy[0] == 100);                                                  // 3 frames after the camera: unchanged
    f_aspect = 4.0f / 3.0f;
    CHECK(nxglue_wide_factor() == 1.0f);                                  // narrower: Hor+ factor 1
    nxglue_wide_camera();
    nxglue_wide_spot(xy);
    CHECK(xy[0] == 100 && near(xy[1], 50 / ((4.0f / 3.0f) / (16.0f / 9.0f))));   // narrower: y divided
    f_aspect = 0.1f;
    CHECK(near(nxglue_wide_aspect(), 16.0f / 9.0f));                      // out of range: 16:9
    f_aspect = 20.0f;
    CHECK(near(nxglue_wide_aspect(), 16.0f / 9.0f) && nxglue_wide_factor() == 1.0f);

}
static const th_case cases[] = {
    TH_CASE(t_wide, "6.10 wide"),
};
TH_MAIN(cases)
