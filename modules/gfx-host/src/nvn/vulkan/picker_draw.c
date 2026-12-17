// The quick picker's picture (include/gfxhost_picker.h, CONTRACTS §1.43): src/nvn/picker.c builds the view (a text grid:
// the ring's slots round the centre, or the list's rows; the selected item); this file draws it with the menu's text
// box (hud_draw.h), centred, at the menu's scale, after the in-game menu (device.c backend_present_now). Only while it is
// up (gfxhost__picker_visible). Same drawing as the on-screen keyboard (osk_draw.c).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "vk.h"
#include "hud_draw.h"
#include "../hud_text.h"
#include "../picker.h"

void gfxhost__picker_draw(VkCommandBuffer cb);
void gfxhost__picker_draw(VkCommandBuffer cb) {
    static PickView v;   // (the render thread's copy: one present at a time)
    if (!gfxhost__picker_view(&v)) return;
    int W = (int)g_vk.sc_extent.width, H = (int)g_vk.sc_extent.height;
    int scale = gfxhost__hud_scale((uint32_t)H);
    int cw = gfxhost__ui_cw(UI_FACE_BODY, 2 * scale), rh = gfxhost__ui_rh(UI_FACE_BODY, 2 * scale);
    while (scale > 1 && (v.ncols * cw > W || v.nrows * rh > H))   // (a small window: smaller text)
        scale--, cw = gfxhost__ui_cw(UI_FACE_BODY, 2 * scale), rh = gfxhost__ui_rh(UI_FACE_BODY, 2 * scale);
    int x = (W - v.ncols * cw) / 2, y = (H - v.nrows * rh) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    char title[PICK_COLS + 1];
    snprintf(title, sizeof title, "%s", v.rows[v.title_row]);
    const char *rows[PICK_ROWS];
    for (int r = 0; r < v.nrows; r++) rows[r] = v.rows[r];
    rows[v.title_row] = "";
    HudTextBox b = {.rows = rows, .nrows = v.nrows, .ncols = v.ncols, .highlight = -1, .x = x, .y = y, .scale = scale, .face = UI_FACE_BODY};
    gfxhost__text_box_draw(cb, &b);
    // the title row: the list's has a right part (sort, letter) in the body face; the title words in the title face
    int lead = (int)strspn(title, " ");
    if (title[lead]) {
        char words[PICK_COLS + 1];
        snprintf(words, sizeof words, "%s", title + lead);
        char *gap = strstr(words, "   ");
        if (gap && v.face) {
            const char *right = title + lead + (gap - words);
            right += strspn(right, " ");
            *gap = 0;
            const char *rrow[1] = {right};
            int rc = (int)(right - title);
            HudTextBox r = {.rows = rrow, .nrows = 1, .ncols = v.ncols - rc, .highlight = -1, .x = x + rc * cw, .y = y, .scale = scale, .face = UI_FACE_BODY};
            gfxhost__text_box_draw_c(cb, &r, HUD_COL_FG, 0);
        }
        gfxhost__title_draw(cb, words, x + lead * cw, y + v.title_row * rh, 2 * scale, HUD_COL_FG);
    }
    // the selected item in the highlight colours (the menu's select bar)
    if (v.hl_w > 0) {
        char sel[PICK_COLS + 1];
        snprintf(sel, sizeof sel, "%.*s", v.hl_w, v.rows[v.hl_row] + v.hl_col);
        const char *srow[1] = {sel};
        HudTextBox s = {.rows = srow, .nrows = 1, .ncols = v.hl_w, .highlight = 0, .x = x + v.hl_col * cw, .y = y + v.hl_row * rh,
                        .scale = scale, .face = UI_FACE_BODY};
        gfxhost__text_box_draw(cb, &s);
    }
}
