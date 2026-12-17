// SPDX-License-Identifier: MIT
// An outside renderer's screens in the window (include/gfxhost_vk_external.h, CONTRACTS §1.40 Screens, HOST_ABI 45):
// where each screen image goes for a layout, a swap and a rotation, and the inverse (a window point to a screen's pixel).
// Pure (no state, no environment reads, no GPU): ext_present.c calls it once a present, tests/core/t_core_screens.c
// checks every layout at landscape and portrait windows, the four rotations and the map round trip.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SCREEN_LAYOUT_MAX 4u   // screens a frame (GFXHOST_VK_EXTERNAL_SCREENS)

// The layouts (the [video] screen_layout row's values = GFXHOST_SCREEN_LAYOUT_*; values are stable)
enum {
    SCREEN_AUTO = 0,         // MAIN_LARGE in a landscape window, STACKED in a portrait one (after rotation)
    SCREEN_STACKED = 1,      // a column: main, then the subs (swap: the subs first), each at one height
    SCREEN_SIDE = 2,         // a row: main, then the subs (swap: the subs first), each at one height
    SCREEN_MAIN_ONLY = 3,    // the main screen fitted; the subs not drawn
    SCREEN_MAIN_LARGE = 4,   // a row: the main screen, the subs small at its right (bottom-aligned, one above another)
    SCREEN_SUB_OVERLAY = 5,  // the main screen fitted, the first sub small over its bottom centre, translucent
    SCREEN_SUB_ONLY = 6,     // the first sub fitted; the main screen not shown
    SCREEN_SINGLE_HUD = 7,   // (HOST_ABI 47) the main screen fitted; the subs not drawn whole: parts of them as HUD
                             // widgets (screen_hud)
    SCREEN_LAYOUT_N
};

typedef struct {
    float aspect;            // display aspect (width / height), > 0
    uint32_t main;           // 1: the main screen (exactly one per frame)
    uint32_t w, h;           // the image's size (pixels): the integer filter and the map
    uint32_t integer;        // 1: nearest at the largest whole multiple of w x h that fits its rect (when 1x or more fits; else the plain fit)
} ScreenIn;

typedef struct {
    float x, y, w, h;        // the drawn rect in window pixels (whole pixels)
    uint32_t rot;            // quarter turns clockwise the image is drawn with (0..3, the layout's rotation)
    uint32_t visible;        // 0: not drawn (MAIN_ONLY's subs, SUB_ONLY's main)
    float opacity;           // 1, or the overlay's
    uint32_t order;          // the draw order (0 first; a later one is drawn over an earlier one)
} ScreenRect;

typedef struct {
    float x, y, w, h;        // the area (window pixels): the whole window
    uint32_t layout;         // SCREEN_*
    uint32_t swap;           // 1: the subs before the main screen (stacked / side), the first sub large (large / overlay)
    uint32_t rot;            // quarter turns clockwise (0..3): the arrangement and every image turn with it
    float sub_scale;         // MAIN_LARGE / SUB_OVERLAY: the small screen's height / the large one's (0: 0.35)
    float opacity;           // SUB_OVERLAY: the small screen's opacity (0: 0.6)
    // (HOST_ABI 51) SINGLE_HUD
    uint32_t auto_hud;       // AUTO resolves to SINGLE_HUD: 1 in a landscape area (the port's default is the HUD), 2 in
                             // any area (GFXHOST_HUD_SETS_TALL_HUD too); 0: AUTO as above
    uint32_t hud_top;        // 1: SINGLE_HUD draws the main screen at the top of the area, not centred (screen_hud_top)
    float hud_safe;          // area-anchored widgets keep this many area heights from the area's edges (0..0.25)
    float hud_scale;         // every widget's size times this (the Inset size row; 0: 1); offsets are not scaled
} ScreenArea;

// The layout actually used: AUTO resolved by the area's shape after rotation (auto_hud: SINGLE_HUD); a layout that
// needs a sub falls back to MAIN_ONLY with one screen.
uint32_t screen_layout_resolve(const ScreenArea *a, uint32_t n);

// Rects for n screens (1..SCREEN_LAYOUT_MAX, exactly one main). false: bad input (out untouched).
bool screen_layout(const ScreenArea *a, const ScreenIn *in, uint32_t n, ScreenRect *out);

// A window point to a screen: the drawn screen on top at (wx, wy) (*inside 1), else the screen want (an index, or
// UINT32_MAX: the main screen) with the point clamped to its rect (*inside 0). (*sx, *sy) in that image's pixels.
// Returns the screen index, or UINT32_MAX when none is drawn.
uint32_t screen_map(const ScreenRect *r, const ScreenIn *in, uint32_t n, float wx, float wy, uint32_t want, float *sx,
                    float *sy, uint32_t *inside);
// The other way: image pixel (sx, sy) of screen i -> window point (the tests' round trip).
void screen_unmap(const ScreenRect *r, const ScreenIn *in, uint32_t i, float sx, float sy, float *wx, float *wy);

// ---- (HOST_ABI 47) HUD widgets (SCREEN_SINGLE_HUD): parts of the sub screens drawn over or beside the main screen
#define SCREEN_HUD_MAX 32u           // widgets (GFXHOST_HUD_WIDGETS; HOST_ABI 51: was 16)
#define SCREEN_HUD_IN_WINDOW 0x4u    // HudIn.flags: anchored to the whole area, not the main screen (= GFXHOST_HUD_IN_WINDOW)
#define SCREEN_HUD_INTEGER 0x8u      // (HOST_ABI 51) the crop's pixels at the whole multiple nearest the asked size (>= 1x)
#define SCREEN_HUD_PREFER_BARS 0x10u // (HOST_ABI 51) anchored to the area when the bar on its anchor side holds it
typedef struct {
    uint32_t screen;         // the source screen's index in the frame (a sub)
    float sx, sy, sw, sh;    // the crop in that image's pixels (clipped to the image)
    uint32_t anchor;         // 0..8: top-left, top, top-right, left, centre, right, bottom-left, bottom, bottom-right
    uint32_t flags;          // SCREEN_HUD_IN_WINDOW, _INTEGER, _PREFER_BARS
    float dx, dy;           // offset in main-screen heights (+x right, +y down), before the clamp into the area
    float scale;             // size: the crop as it would be with its screen drawn at the main screen's height, times
                             // this (0: 1)
} HudIn;
// The widgets' rects in the window for the area a, the frame's n screens and their rects r (screen_layout's output for
// a). A widget whose source is not a sub of this frame, or whose crop is empty after the clip, is not visible. Each
// rect: whole pixels, inside the area, turned with the layout (rot), opacity 1, order n + its index (over every screen,
// in table order). The clipped crop goes to crop[4 * i] (x, y, w, h; 0s when not visible; NULL: not wanted).
// (HOST_ABI 51) Sizes times a->hud_scale. PREFER_BARS: anchored to the area (as IN_WINDOW) when a bar between the main
// screen and the area's edge on the anchor's side (either side of a corner; none for the centre) is at least as large
// as the widget across it, else to the main screen. Area-anchored widgets keep a->hud_safe area heights from its
// edges. INTEGER: the crop's pixels at the whole multiple nearest the asked height (at least 1x, at most what fits).
void screen_hud(const ScreenArea *a, const ScreenIn *in, uint32_t n, const ScreenRect *r, const HudIn *w, uint32_t n_w,
                ScreenRect *out, float *crop);
// (HOST_ABI 51) 1 when a widget asks for the main screen at the area's top: PREFER_BARS with a bottom anchor (6..8)
uint32_t screen_hud_top(const HudIn *w, uint32_t n_w);
// A window point on a widget (the last drawn on top) -> its source screen's pixel. Returns the widget's index, or
// UINT32_MAX when the point is on none. crop: screen_hud's.
uint32_t screen_hud_map(const ScreenRect *wr, const float *crop, uint32_t n_w, float wx, float wy, float *sx, float *sy);
