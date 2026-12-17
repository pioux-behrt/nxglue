// gfx-host internal: the quick picker (include/gfxhost_picker.h, CONTRACTS §1.44). src/nvn/picker.c keeps the state, the
// sorts, the filters and the navigation (no Vulkan, no window); vulkan/picker_draw.c draws its view; menu.c hands it the
// pad (after the on-screen keyboard, before the menu's chord).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_menu.h"

#define PICK_ROWS 17
#define PICK_COLS 60

// What the present path draws: a text box of nrows x ncols (printable ASCII, padded with spaces), the title row in the
// title face, the selected item highlighted (hl_row, hl_col, hl_w cells; hl_w 0: none), items that cannot be picked
// now greyed (dim[row]: 1 the row's item cells from dim_col for dim_w cells; the ring marks them "-").
typedef struct {
    int nrows, ncols;
    char rows[PICK_ROWS][PICK_COLS + 1];
    int title_row;
    int hl_row, hl_col, hl_w;
    int face;                         // GFXHOST_PICKER_RING / _LIST
} PickView;

// 1 while the picker is up: device.c's one branch per present
extern _Atomic int gfxhost__picker_visible;
// The view as last built (a copy under the picker's lock). false: closed (out untouched).
bool gfxhost__picker_view(PickView *out);
// menu.c gfxhost_menu_pad, under the menu's lock, when no keyboard has the pad: the picker's hotkey (only while
// menu_open is false), a pending gfxhost_picker_open, and the pad while it is up. Returns true while it is up (or while
// buttons held at its close are still down: the game gets nothing until every button is up); events:
// GFXHOST_MENU_EV_PICKED after a pick.
bool gfxhost__picker_pad(const GfxhostPadState *s, bool menu_open, uint32_t *events);
// tests (tests/core/t_core_picker.c): back to the state before the first call
void gfxhost__picker_test_reset(void);
