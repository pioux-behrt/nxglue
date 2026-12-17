// The text box the debug HUD draws with (vulkan/hud.c), reusable by anything that draws rows of text into the window image:
// a menu draws its rows with one highlighted. Call it inside the window image's rendering, from the present path (device.c
// backend_present_now, where the HUD is drawn), on the thread that records it. The font, the pipeline and the colours are
// the HUD's; the pipeline is made at the first call. Not thread-safe: one present at a time, as the present path is.
// SPDX-License-Identifier: MIT
#pragma once
#include <vulkan/vulkan.h>
#include "../ui_font.h"

// (ui style: the logo's paper and night; the select bar 5.5:1 with white text)
#define HUD_COL_FG    0xFFEFF4F6u  // text: paper #F6F4EF (the low byte is red)
#define HUD_COL_BG    0xD91F1814u  // box: night #14181F at 85% (dim text keeps 4.5:1 over a white scene)
#define HUD_COL_HI_FG 0xFFFFFFFFu  // the highlighted row: white text
#define HUD_COL_HI_BG 0xF0AA6A34u  // on a mid-blue bar #346AAA

typedef struct {
    const char *const *rows;  // nrows strings, each at most ncols characters (shorter ones are padded with spaces), printable ASCII
    int nrows, ncols;         // ncols at most 64
    int highlight;            // the row drawn in the highlight colours; -1: none
    int x, y;                 // pixels from the window's top-left; -1: the margin (4 * scale)
    int scale;                // the text scale (a row is 9 x scale pixels); 0: the HUD's, height / 360
    int scale2;               // else (when not 0): the scale in half steps (3 = 1.5), over `scale`
    int face;                 // UI_FACE_BODY (0: menus, setup), UI_FACE_OVERLAY (the HUD, toasts), UI_FACE_TITLE (ui_font.h);
                              // a cell is gfxhost__ui_cw x gfxhost__ui_rh pixels at the scale
} HudTextBox;

void gfxhost__text_box_draw(VkCommandBuffer cb, const HudTextBox *b);
// One line in the title face (Barlow Bold, proportional) at (x, y), no background; returns its width in pixels
int gfxhost__title_draw(VkCommandBuffer cb, const char *text, int x, int y, int s2, uint32_t fg);
// The same with these colours for the rows that are not highlighted (bg 0: no background)
void gfxhost__text_box_draw_c(VkCommandBuffer cb, const HudTextBox *b, uint32_t fg, uint32_t bg);
// A filled, blended rectangle in window pixels (ABGR, the low byte red): the screen view's scrim, boxes and bars
void gfxhost__rect_draw(VkCommandBuffer cb, int x, int y, int w, int h, uint32_t abgr);
