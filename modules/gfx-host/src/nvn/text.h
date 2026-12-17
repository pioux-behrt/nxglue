// gfx-host internal: the on-screen keyboard (include/gfxhost_text.h, CONTRACTS §1.36). src/nvn/text.c keeps the state,
// the layouts and the navigation (no Vulkan, no window); vulkan/osk_draw.c draws its view; menu.c hands it the pad.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_menu.h"

#define OSK_ROWS 14
#define OSK_COLS 48

// What the present path draws: a text box of nrows x ncols (printable ASCII, padded with spaces), the title row in the
// title face, the key under the cursor highlighted (key_row, key_col, key_w cells) and the text cursor (cur_row,
// cur_col: a bar before that cell; -1 none).
typedef struct {
    int nrows, ncols;
    char rows[OSK_ROWS][OSK_COLS + 1];
    int title_row;
    int key_row, key_col, key_w;
    int cur_row, cur_col;
    int field_row, field_col, field_w;   // the text field's cells (drawn on a darker strip)
} OskView;

// 1 while the keyboard is up: device.c's one branch per present
extern _Atomic int gfxhost__text_visible;
// The view as last built (a copy under the keyboard's lock). false: the keyboard is closed (out untouched).
bool gfxhost__text_view(OskView *out);
// menu.c gfxhost_menu_pad, under the menu's lock: the keyboard takes the pad. Returns true while it is up (or while
// the buttons that closed it are still held: the game gets nothing until they are up); events: GFXHOST_MENU_EV_TEXT_DONE
// when it closed since the last call.
bool gfxhost__text_pad(const GfxhostPadState *s, uint32_t *events);
// device.c: a game frame was presented (the run loop presents the last image again only while the game presents none)
extern _Atomic uint64_t gfxhost__text_last_present_ns;
// device.c (at the first present): how the run loop presents the last image again (backend_represent); NULL in the tests
extern void (*gfxhost__text_represent)(void);
extern bool (*gfxhost__text_on_render_thread)(void);   // (device.c: rq_current_item() != 0)
// device.c: the window shot of NXGLUE_DEBUG_SHOT=text_shot (once, that many ms after a keyboard opened): the path, else NULL
const char *gfxhost__text_shot_path(void);
// quit.c gfxhost_quit: the open keyboard (and every later one) closes as CANCELLED; a run returns
void gfxhost__text_quit(void);
// menu.c: > 0 on a thread inside gfxhost_menu_pad (the rows' callbacks run there): gfxhost_text_run refuses
extern _Thread_local int gfxhost__menu_pad_depth;
// tests (tests/core/t_core_text.c): back to the state before the first call
void gfxhost__text_test_reset(void);
