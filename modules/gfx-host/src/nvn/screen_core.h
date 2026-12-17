// gfx-host internal: the screen view's pure part (include/gfxhost_screen.h, CONTRACTS §1.27). The page copy, the
// navigation (edges, repeat, chords, scroll, mouse hit-test, the 30 ms key / pad de-duplication), and the layout as a
// list of draw ops (background placement, rects, text runs) for a window size. No Vulkan, no window, no clock, no
// lock: screen.c owns those, tests/core/t_core_screen.c drives this part alone.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_screen.h"

#define SCR_COLS_MAX 60          // a row's characters (the HUD's text box takes 64)
#define SCR_FULL_ROWS 26         // the FULL box
#define SCR_PANEL_COLS 54        // the PANEL's target width
#define SCR_ARENA (64 * 1024)    // the page's copied text
#define SCR_OPS_MAX 160

// ---- the page, copied (strings point into the arena)
typedef struct {
    uint32_t kind, icon, flags;
    int32_t id;
    const char *label, *value, *help;
    int32_t image;               // the caller's image id (GfxhostScreenView.images; 0: none)
    int image_slot;              // screen.c, each frame: the kept image's slot + 1 (0: none kept: the icon is drawn)
} ScrItem;
typedef struct {
    bool on;
    int32_t permille;
    uint32_t phase, n_phases;
    const char *phase_label, *count, *eta;
    uint64_t elapsed_ms;
} ScrProgress;
typedef struct {
    uint32_t layout, page, flags;
    const char *title, *path, *footer;
    bool footer_set;             // footer given ("" included): no library hint
    const char *body[GFXHOST_SCREEN_MAX_LINES];
    uint32_t n_body;
    const char *tail[GFXHOST_SCREEN_MAX_LINES];
    uint32_t n_tail;
    ScrItem items[GFXHOST_SCREEN_MAX_ITEMS];
    uint32_t n_items;
    int32_t cursor;
    ScrProgress progress;
    char arena[SCR_ARENA];
    uint32_t used;
    bool cut;                    // the arena ran out: some text dropped
} ScrPage;
// Copy a caller's view into p (strings into its arena). false: the view itself is bad (NULL, size, layout)
bool scr_page_copy(ScrPage *p, const GfxhostScreenView *v);

// ---- the background's geometry (no pixels here)
typedef struct {
    uint32_t w, h;
    GfxhostScreenRect safe;
    int32_t crop0, crop1;
} ScrBgGeom;
// the video background (gfxhost_screen_bg_stream): one w x h RGBA frame, tightly packed; gen changes with the pixels
typedef struct ScrStream { const uint8_t *px; uint32_t w, h; uint64_t gen; } ScrStream;
// the row images (gfxhost_screen_image), by slot: w x h RGBA tightly packed (px NULL: the slot is free); gen changes
// with the pixels (never 0 for a kept image)
typedef struct ScrImage { const uint8_t *px; uint32_t w, h; uint64_t gen; } ScrImage;
typedef struct {
    int scale;                   // art pixels -> window pixels
    int src_x, src_y, src_w, src_h;   // the art's visible part (native pixels)
    int dst_w, dst_h;            // what it covers in the window, from (0, 0) (>= the window: the blit clips to it)
    GfxhostScreenRect safe_win;  // the safe rect in window pixels (clipped to the window)
} ScrBgPlace;
// Cover the window: the smallest integer scale, centred on the crop range, moved to keep the safe rect in the window
void scr_bg_place(const ScrBgGeom *g, int win_w, int win_h, ScrBgPlace *out);

// ---- the layout: draw ops in window pixels
// IMAGE: the row image of slot `image` - 1 fitted into the square x, y, w (= h); drawn after every RECT and TEXT op
// (a blit, outside the rendering: the cursor's bar is under it, no text is over it)
enum { SCR_OP_RECT = 1, SCR_OP_TEXT = 2, SCR_OP_IMAGE = 3 };
typedef struct {
    int kind;
    int x, y, w, h;              // RECT: the rect; TEXT: x, y the first cell's top-left, w the cells, h the row's pixels
    uint32_t color;              // RECT: ABGR (the HUD's: the low byte is red); TEXT: the text colour
    uint32_t bg;                 // TEXT: the cells' background (0: none)
    int s2;                      // TEXT: the text scale in half steps (2 = 1x: 8 x 9 pixels a cell)
    int image;                   // IMAGE: the slot + 1 (ScrItem.image_slot)
    char text[SCR_COLS_MAX + 5];
} ScrOp;
// A selectable row's place on screen, for the mouse
typedef struct { int index; int x, y, w, h; } ScrHit;
typedef struct {
    int win_w, win_h;
    bool have_bg, scrim;         // scrim: a FULL page
    uint32_t scrim_abgr;
    ScrBgPlace bg;
    int layout;                  // the layout drawn (a PANEL that did not fit is FULL)
    int s2, cols, rows;          // the text scale (half steps), the box's columns and rows
    GfxhostScreenRect box;       // the text box in window pixels
    int list_rows;               // list rows visible
    ScrOp ops[SCR_OPS_MAX];
    int nops;
    ScrHit hits[64];
    int nhits;
    char log[SCR_FULL_ROWS + 4][SCR_COLS_MAX + 4];   // the page as text rows (logs and tests): what the box shows
    int nlog;
} ScrLayout;

// ---- navigation state
typedef struct {
    uint32_t page;               // the page the cursor belongs to
    bool have_page;
    int cursor;                  // index into items, -1: none
    int scroll;                  // the first list row shown
    uint32_t prev_buttons, prev_mouse;
    int32_t prev_mx, prev_my;
    int rep_dir;                 // the direction repeating (1 up, 2 down, 3 left, 4 right, 0 none)
    uint64_t rep_t;              // when it repeats next
    int pad_dir_ev;              // the last pad direction / accept / back edge (for the key de-duplication)
    uint64_t pad_ev_t;
    int last_click_index;        // double-click
    uint64_t last_click_t;
    uint32_t flags;              // GFXHOST_SCREEN_F_*
} ScrNav;
void scr_nav_reset(ScrNav *n, uint32_t flags);
// A new page shown: the cursor from it when it is a new page (or V_CURSOR), else kept (clamped, moved off rows
// that stopped being selectable)
void scr_nav_page(ScrNav *n, const ScrPage *p);
// One poll: fills out (size kept). lay: the last frame's layout (hit rows, list rows; NULL: no mouse, a page = 8)
void scr_nav_input(ScrNav *n, const ScrPage *p, const ScrLayout *lay, const GfxhostPadState *pad, uint32_t keys,
                   const GfxhostScreenPointer *mouse, uint64_t now_ns, GfxhostScreenOut *out);
bool scr_selectable(const ScrPage *p, int i);

// The layout of the page for a window (bg: NULL = no art), with the cursor and scroll of n (scroll is fixed up so the
// cursor stays visible). frame_ms elapsed for nothing here: the art frame is picked by the caller.
void scr_layout(const ScrPage *p, ScrNav *n, const ScrBgGeom *bg, uint32_t scrim_permille, int win_w, int win_h, ScrLayout *out);

// The footer the library writes when the page has none
void scr_default_footer(const ScrPage *p, uint32_t flags, char *out, int n);
// Word-wrap s into lines of at most width; returns the count (<= max)
int scr_wrap(const char *s, int width, char out[][SCR_COLS_MAX + 1], int max);
// "3:10" / "1:02:03"
void scr_elapsed(uint64_t ms, char *out, int n);

#define SCR_REPEAT_FIRST_NS 400000000ull
#define SCR_REPEAT_NEXT_NS  110000000ull
#define SCR_DEDUP_NS         30000000ull
#define SCR_DOUBLE_CLICK_NS 400000000ull
#define SCR_STICK 16000
