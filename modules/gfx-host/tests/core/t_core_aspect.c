// The present's aspect layout (aspect_layout.c, research/aspect-narrow-design-20261202.md §4.1, §4.5, §6): window shapes
// 4:3, 5:4, 3:2, 16:10, 16:9 (identity), 21:9 and 32:9 per mode, the zoom limit, the focus clamp, the text rule (the UI
// rect is always whole inside the window at the fit scale). Pure, no GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include "aspect_layout.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-6)

typedef struct { const char *name; double w, h; } Win;
static const Win wins[] = {{"4:3", 1440, 1080}, {"4:3b", 1024, 768}, {"5:4", 1280, 1024}, {"3:2", 1620, 1080},
                           {"3:2b", 2160, 1440}, {"16:10", 1680, 1050}, {"16:10b", 2560, 1600}, {"16:9", 1920, 1080},
                           {"16:9b", 1280, 720}, {"21:9", 2560, 1080}, {"21:9b", 3440, 1440}, {"32:9", 3840, 1080}};

// every mode, every window: the UI rect is whole inside the window at the fit scale (text never cut, §6.1); the
// visible rect is inside the window; the uv crop is inside the image; fit / crop / zoom keep the 16:9 shape (no stretch)
static void t_invariants(void) {
    for (unsigned i = 0; i < sizeof wins / sizeof *wins; i++)
        for (int m = 0; m < ASPECT_N; m++)
            for (double z = 0; z <= 1.0001; z += 0.25) {
                AspectLayout a;
                double W = wins[i].w, H = wins[i].h;
                aspect_layout(W, H, m, z, 1, 0, 0, &a);
                CHECK(a.ui_x >= -1e-9 && a.ui_y >= -1e-9 && a.ui_x + a.ui_w <= W + 1e-6 && a.ui_y + a.ui_h <= H + 1e-6);
                CHECK(a.vis_x >= 0 && a.vis_y >= 0 && a.vis_x + a.vis_w <= W + 1e-6 && a.vis_y + a.vis_h <= H + 1e-6);
                CHECK(a.uv_x >= 0 && a.uv_y >= 0 && a.uv_x + a.uv_w <= 1 + 1e-9 && a.uv_y + a.uv_h <= 1 + 1e-9);
                if (m == ASPECT_FIT || m == ASPECT_CROP || m == ASPECT_ZOOM) {
                    CHECK(NEAR(a.scene_w / a.scene_h, 16.0 / 9.0));
                    CHECK(NEAR(a.ui_w / a.ui_h, 16.0 / 9.0));
                    CHECK(a.ui_k <= 1 + 1e-9 && a.ui_k > 0);
                    CHECK(NEAR(a.ui_w, a.scene_w * a.ui_k));
                    CHECK(a.s >= a.fit - 1e-9 && a.s <= a.cover + 1e-9);
                }
                if (m == ASPECT_FIT) CHECK(!a.cut && NEAR(a.ui_k, 1) && NEAR(a.s, a.fit));
            }
}

// 16:9: every mode is the identity (no bars, no cut, UI not moved)
static void t_identity(void) {
    for (int k = 7; k <= 8; k++)
        for (int m = 0; m < ASPECT_N; m++) {
            AspectLayout a;
            aspect_layout(wins[k].w, wins[k].h, m, 1, 1, 0.7, -0.3, &a);
            CHECK(NEAR(a.vis_x, 0) && NEAR(a.vis_y, 0) && NEAR(a.vis_w, wins[k].w) && NEAR(a.vis_h, wins[k].h));
            CHECK(NEAR(a.uv_w, 1) && NEAR(a.uv_h, 1) && !a.cut && NEAR(a.ui_k, 1) && NEAR(a.shape, 1));
        }
}

// fit: bars on the short axis (letterbox at 4:3 / 3:2 / 16:10, pillarbox at 21:9 / 32:9), image whole
static void t_fit(void) {
    AspectLayout a;
    aspect_layout(1440, 1080, ASPECT_FIT, 0, 1, 0, 0, &a);   // 4:3: 1440x810, bars 135 top and bottom
    CHECK(NEAR(a.vis_w, 1440) && NEAR(a.vis_h, 810) && NEAR(a.vis_y, 135) && NEAR(a.uv_w, 1));
    aspect_layout(1620, 1080, ASPECT_FIT, 0, 1, 0, 0, &a);   // 3:2: 1620x911.25
    CHECK(NEAR(a.vis_h, 911.25) && NEAR(a.vis_x, 0));
    aspect_layout(1680, 1050, ASPECT_FIT, 0, 1, 0, 0, &a);   // 16:10: 1680x945
    CHECK(NEAR(a.vis_h, 945) && NEAR(a.vis_y, 52.5));
    aspect_layout(2560, 1080, ASPECT_FIT, 0, 1, 0, 0, &a);   // 21:9: pillarbox 1920x1080 at x 320
    CHECK(NEAR(a.vis_w, 1920) && NEAR(a.vis_x, 320) && NEAR(a.vis_h, 1080));
}

// crop: the scene covers the window; the cut and the UI squeeze are the window shape's (4:3: 12.5% each side, UI 0.75)
static void t_crop(void) {
    AspectLayout a;
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 1, 0, 0, &a);
    CHECK(NEAR(a.s, 1) && NEAR(a.uv_w, 0.75) && NEAR(a.uv_x, 0.125) && NEAR(a.uv_h, 1) && NEAR(a.ui_k, 0.75) && a.cut);
    CHECK(NEAR(a.vis_w, 1440) && NEAR(a.vis_h, 1080) && NEAR(a.ui_w, 1440) && NEAR(a.ui_h, 810));
    CHECK(NEAR(a.ui_cx, 0.5) && NEAR(a.ui_cy, 0.5));
    aspect_layout(1280, 1024, ASPECT_CROP, 0, 1, 0, 0, &a);   // 5:4: sides 0.7031 of the image
    CHECK(NEAR(a.uv_w, 1280.0 / (1920.0 * 1024 / 1080)) && NEAR(a.ui_k, a.uv_w));
    aspect_layout(1620, 1080, ASPECT_CROP, 0, 1, 0, 0, &a);   // 3:2: 84.375% of the width
    CHECK(NEAR(a.uv_w, 0.84375) && NEAR(a.ui_k, 0.84375));
    aspect_layout(1680, 1050, ASPECT_CROP, 0, 1, 0, 0, &a);   // 16:10: 90%
    CHECK(NEAR(a.uv_w, 0.9) && NEAR(a.ui_k, 0.9) && NEAR(a.vis_h, 1050));
    aspect_layout(2560, 1080, ASPECT_CROP, 0, 1, 0, 0, &a);   // 21:9: top and bottom cut, 75% of the height
    CHECK(NEAR(a.uv_h, 0.75) && NEAR(a.uv_w, 1) && NEAR(a.uv_y, 0.125) && NEAR(a.ui_k, 0.75) && NEAR(a.vis_w, 2560));
    aspect_layout(3840, 1080, ASPECT_CROP, 0, 1, 0, 0, &a);   // 32:9: half the height
    CHECK(NEAR(a.uv_h, 0.5) && NEAR(a.ui_k, 0.5));
}

// zoom: geometric between fit and cover; z 0 = fit, z 1 = crop; the port's limit scales it
static void t_zoom(void) {
    AspectLayout a, f, c;
    aspect_layout(1440, 1080, ASPECT_ZOOM, 0.5, 1, 0, 0, &a);
    CHECK(NEAR(a.s, 0.75 * sqrt(1 / 0.75)) && a.cut && a.vis_h < 1080 && a.vis_w == 1440);
    aspect_layout(1440, 1080, ASPECT_ZOOM, 0, 1, 0, 0, &f);
    aspect_layout(1440, 1080, ASPECT_FIT, 0, 1, 0, 0, &c);
    CHECK(NEAR(f.s, c.s) && NEAR(f.vis_h, c.vis_h) && !f.cut);
    aspect_layout(1440, 1080, ASPECT_ZOOM, 1, 1, 0, 0, &f);
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 1, 0, 0, &c);
    CHECK(NEAR(f.s, c.s) && NEAR(f.uv_w, c.uv_w));
    // the limit: CROP_MAX 0.4 caps crop at 40% of the way (geometric), and zoom 1 the same; 0 = fit
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 0.4, 0, 0, &c);
    CHECK(NEAR(c.s, 0.75 * pow(1 / 0.75, 0.4)));
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 0, 0, 0, &c);
    CHECK(NEAR(c.s, 0.75) && !c.cut);
    aspect_layout(1440, 1080, ASPECT_ZOOM, 7, 9, 0, 0, &c);   // (clamped to 1, 1)
    CHECK(NEAR(c.s, 1));
}

// focus: moves the crop window within the overflow only; clamped; the UI box stays at the window's centre
static void t_focus(void) {
    AspectLayout a;
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 1, 1, 0, &a);   // rightmost: the image's right edge at the window's
    CHECK(NEAR(a.uv_x, 0.25) && NEAR(a.uv_x + a.uv_w, 1) && NEAR(a.ui_cx, 0.625));
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 1, -5, 3, &a);   // (clamped; y has no overflow at 4:3)
    CHECK(NEAR(a.uv_x, 0) && NEAR(a.uv_y, 0) && NEAR(a.vis_h, 1080));
    aspect_layout(1440, 1080, ASPECT_FIT, 0, 1, 1, 1, &a);   // fit has no overflow: the focus does nothing
    CHECK(NEAR(a.vis_y, 135) && NEAR(a.uv_x, 0));
}

// fill (GFXHOST_WIDE): the image fills the window at the window's shape; stretch: fills it at 16:9 (distorts)
static void t_fill_stretch(void) {
    AspectLayout a;
    aspect_layout(2560, 1080, ASPECT_FILL, 0, 1, 0, 0, &a);
    CHECK(NEAR(a.shape, (2560.0 / 1080) / (16.0 / 9)) && NEAR(a.vis_w, 2560) && !a.cut && NEAR(a.ui_w, 1920) && NEAR(a.ui_x, 320));
    aspect_layout(1440, 1080, ASPECT_FILL, 0, 1, 0, 0, &a);   // narrow fill (Vert+): shape 0.75, UI 16:9 box by width
    CHECK(NEAR(a.shape, 0.75) && NEAR(a.ui_w, 1440) && NEAR(a.ui_h, 810));
    aspect_layout(1440, 1080, ASPECT_STRETCH, 0, 1, 0, 0, &a);
    CHECK(NEAR(a.shape, 1) && NEAR(a.vis_w, 1440) && NEAR(a.vis_h, 1080) && NEAR(a.uv_w, 1));
}

// the executor's composite test (fix 12-04, chain "presented <- U", composite of a non-scalable target): a draw the split classes composite ('c': it covers the target and
// samples a target written this frame) stays whole even when what it samples is not scene class (a non-scalable post
// target); UI-like, mixed and depth-tested draws into the chain are squeezed; the old scene-class / fade rules stay
static void t_composite(void) {
    CHECK(aspect_draw_composite('c', 0, 0, 0) == 1);   // (a composite of a class-none target: was squeezed)
    CHECK(aspect_draw_composite('u', 0, 0, 0) == 0 && aspect_draw_composite('m', 0, 0, 0) == 0 && aspect_draw_composite('z', 0, 0, 0) == 0);
    CHECK(aspect_draw_composite(0, 0, 0, 0) == 0);     // (not recorded: UI, as before)
    CHECK(aspect_draw_composite('u', 1, 0, 0) == 1 && aspect_draw_composite('u', 0, 1, 0) == 1 && aspect_draw_composite('u', 0, 0, 1) == 1);
}

// the present's layout source (fix 12-04): the UI base U is squeezed and copied into the presented image (chain
// "presented <- U"), so the presented texture has no latch of its own this generation: the frame's latch is shown (not
// the fit box, which showed the squeezed image shrunk by k again); a stale latch (an older generation) never counts
static void t_present_source(void) {
    CHECK(aspect_present_source(7, 7, 1, 7) == 2);   // draws into the presented image squeezed
    CHECK(aspect_present_source(7, 6, 1, 7) == 1);   // U squeezed, copied in: the frame's latch (was 0: fit box)
    CHECK(aspect_present_source(7, 0, 0, 7) == 1);   // (a presented texture never drawn into)
    CHECK(aspect_present_source(7, 7, 0, 6) == 0);   // nothing squeezed this generation: fit
    CHECK(aspect_present_source(7, 6, 1, 6) == 0);   // stale latches: fit
    // the shown layout is the crop's (output_scale's rect and uv), whichever latch: at 4:3 the window is covered
    AspectLayout a;
    aspect_layout(1440, 1080, ASPECT_CROP, 0, 1, 0, 0, &a);
    CHECK(NEAR(a.vis_x, 0) && NEAR(a.vis_y, 0) && NEAR(a.vis_w, 1440) && NEAR(a.vis_h, 1080) && NEAR(a.uv_w, 0.75) && NEAR(a.ui_k, 0.75));
}

static void t_names(void) {
    for (int m = 0; m < ASPECT_N; m++) CHECK(aspect_parse(aspect_name(m)) == m);
    CHECK(aspect_parse("2") == ASPECT_CROP && aspect_parse("auto") == -1 && aspect_parse("") == -1 && aspect_parse(0) == -1);
}

int main(void) {
    t_invariants(); t_identity(); t_fit(); t_crop(); t_zoom(); t_focus(); t_fill_stretch(); t_composite(); t_present_source(); t_names();
    printf("t_core_aspect: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
