// The on-screen keyboard's picture (include/gfxhost_text.h, CONTRACTS §1.36): src/nvn/text.c builds the view (rows of
// text, the key under the cursor, the text cursor); this file draws it with the menu's text box (hud_draw.h), centred,
// at the menu's scale, after the in-game menu (device.c backend_present_now), so it is over everything the library
// draws. Only while it is up (gfxhost__text_visible). The theme (menu v2) replaces the colours here, nothing else.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "vk.h"
#include "hud_draw.h"
#include "../hud_text.h"
#include "../text.h"

#define OSK_FIELD_BG 0xF00C0A08u   // the text field: a darker strip (night, nearly opaque)
#define OSK_CURSOR   0xFFEFF4F6u   // the text cursor: paper

void gfxhost__osk_draw(VkCommandBuffer cb);
void gfxhost__osk_draw(VkCommandBuffer cb) {
    static OskView v;   // (the render thread's copy: one present at a time)
    if (!gfxhost__text_view(&v)) return;
    int W = (int)g_vk.sc_extent.width, H = (int)g_vk.sc_extent.height;
    int scale = gfxhost__hud_scale((uint32_t)H);
    int cw = gfxhost__ui_cw(UI_FACE_BODY, 2 * scale), rh = gfxhost__ui_rh(UI_FACE_BODY, 2 * scale);
    while (scale > 1 && (v.ncols * cw > W || v.nrows * rh > H))   // (a small window: smaller text)
        scale--, cw = gfxhost__ui_cw(UI_FACE_BODY, 2 * scale), rh = gfxhost__ui_rh(UI_FACE_BODY, 2 * scale);
    int x = (W - v.ncols * cw) / 2, y = (H - v.nrows * rh) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    // the box with every row; the title row blank (its words in the title face below)
    char title[OSK_COLS + 1];
    snprintf(title, sizeof title, "%s", v.rows[v.title_row]);
    const char *rows[OSK_ROWS];
    for (int r = 0; r < v.nrows; r++) rows[r] = v.rows[r];
    rows[v.title_row] = "";
    HudTextBox b = {.rows = rows, .nrows = v.nrows, .ncols = v.ncols, .highlight = -1, .x = x, .y = y, .scale = scale, .face = UI_FACE_BODY};
    gfxhost__text_box_draw(cb, &b);
    int lead = (int)strspn(title, " ");
    if (title[lead]) gfxhost__title_draw(cb, title + lead, x + lead * cw, y + v.title_row * rh, 2 * scale, HUD_COL_FG);
    // the field: a darker strip, its text again over it (the box drew it under the strip), the cursor a bar
    char field[OSK_COLS + 1];
    snprintf(field, sizeof field, "%.*s", v.field_w, v.rows[v.field_row] + v.field_col);
    int fx = x + (v.field_col - 1) * cw, fy = y + v.field_row * rh;
    gfxhost__rect_draw(cb, fx, fy, (v.field_w + 2) * cw, rh, OSK_FIELD_BG);
    const char *frow[1] = {field};
    HudTextBox f = {.rows = frow, .nrows = 1, .ncols = v.field_w, .highlight = -1, .x = fx + cw, .y = fy, .scale = scale, .face = UI_FACE_BODY};
    gfxhost__text_box_draw_c(cb, &f, HUD_COL_FG, 0);
    if (v.cur_row >= 0) gfxhost__rect_draw(cb, x + v.cur_col * cw, fy + rh / 8, scale > 1 ? scale : 2, rh - rh / 4, OSK_CURSOR);
    // the key under the cursor in the highlight colours (the menu's select bar)
    if (v.key_w > 0) {
        char key[16];
        snprintf(key, sizeof key, "%.*s", v.key_w < 15 ? v.key_w : 15, v.rows[v.key_row] + v.key_col);
        const char *krow[1] = {key};
        HudTextBox k = {.rows = krow, .nrows = 1, .ncols = v.key_w, .highlight = 0, .x = x + v.key_col * cw, .y = y + v.key_row * rh,
                        .scale = scale, .face = UI_FACE_BODY};
        gfxhost__text_box_draw(cb, &k);
    }
}
