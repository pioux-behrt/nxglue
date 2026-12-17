// gfx-host internal: the in-game menu's text as the present path draws it (src/nvn/menu.c builds it on the thread
// that feeds the pad; vulkan/hud.c gfxhost__menu_draw copies it on the render thread). No Vulkan here.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MENU_TEXT_ROWS 40
#define MENU_TEXT_COLS 56   // (the dump's width: the goldens, NXGLUE_DEBUG_LOG=menu_text_log)

// The menu as text (menu v2 P0: a dump of the view model below, one line a tab strip / row / note; the goldens and
// NXGLUE_DEBUG_LOG=menu_text_log read it). The window draws the view, not this text.
typedef struct {
    int nrows, ncols, highlight;    // highlight: the cursor's row, -1 none
    char rows[MENU_TEXT_ROWS][MENU_TEXT_COLS + 1];
} MenuText;

// ---- the view model (menu v2 P0, CONTRACTS §1.17 r67): what menu.c decides, with no pixels in it. vulkan/hud.c lays it
// out with gfxhost__menu_layout (menu_layout.c, CPU only) and draws it; tests read the dump.
#define MENU_VIEW_TABS 24
#define MENU_VIEW_ROWS 72
#define MENU_VIEW_NOTES 8
enum { MV_VALUE = 0, MV_TOGGLE = 1, MV_RANGE = 2, MV_ACTION = 3, MV_LINK = 4, MV_HEADER = 5, MV_INFO = 6 };   // row kinds (LINK: "Advanced >";
                                     // HEADER: a section's title (menu redesign stage 1): drawn, never selected;
                                     // INFO: a read-only state line, the Display tab's Now block: label and value, dim, never stepped)
#define MV_F_LOCKED   1u   // shown, not changeable (READONLY, locked, a type the menu cannot edit)
#define MV_F_PENDING  2u   // a changed value waits for A ("< value >")
#define MV_F_ARMED    4u   // a confirm row took its first A ("Press again to confirm")
#define MV_F_CHANGED  8u   // a settings item whose value is not its default (the copy taken at gfxhost_menu_add_settings)
typedef struct {
    uint8_t kind, mark, flags, pad;   // mark: ' ' live, '*' restart, '#' rebuild (r45)
    int16_t frac;                     // MV_RANGE: the value's place, 0..1000; -1 none
    int16_t on;                       // MV_TOGGLE: 0 / 1
    char label[48];
    char value[64];
    char value_short[64];             // the value's short form in the active language (flag s in strings/), "" none
} MenuViewRow;
typedef struct {
    int ntabs, tab;                    // the tab strip (one tab a page with a shown row) and the active tab
    char tabs[MENU_VIEW_TABS][48];
    int sub;                           // 1: the active page's "Advanced" sub-list
    int nrows, sel, top;               // every row of the list, the cursor's row and the first row shown
    MenuViewRow rows[MENU_VIEW_ROWS];
    int nnotes;                        // lines about the cursor row and the page (Vsync, lock reason, split, full value)
    char notes[MENU_VIEW_NOTES][96];
    char help[256];                    // the cursor row's help text (SetdescItem.help), "" none
    char cost[96];                     // the cursor row's cost hint (settings format 1.1: "gpu:N,cpu:N,vram:N[;note]"), "" not measured
    char sel_title[48];                // the cursor row's label (the description panel's title), "" none
    char applies[64];                  // the cursor row's apply class in words ("Applies at once", "Applies after a restart")
    char status[96];                   // the footer's status line ("1 change needs a restart"), "" none
    int theme;                         // MENU_THEME_* (the Menu theme row)
    char legend[64];                   // what the page's gutter marks mean, "" none
    char pending[160];                 // "Restart to apply: *Fullscreen" ("" none)
    char hints[128];                   // the footer's button words
    int prompt;                        // 1: the keep-or-revert prompt is up (q11)
    int prompt_s;                      // its seconds left
    char prompt_text[96];              // "Keep Resolution: 1440p?"
    int peek;                          // 1: hidden while WEST is held (the game shows)
    // the HDR calibration screen (stage 2, src/nvn/hdr_cal.h) in place of the tabs: 1 black and peak (rows 0 and 1 the two
    // cards' sliders, sel the chosen card), 2 paper white (row 0); 0 not up
    int cal;
    char cal_title[64];                // "HDR calibration (1/2)"
    char cal_display[96];              // the monitor (its displays.ini section)
    int cal_nlines;
    char cal_lines[4][192];            // what to do, the known limit, an override note
} MenuView;
// The view as last built (a copy under the view lock). false: the menu is closed.
bool gfxhost__menu_view(MenuView *out);

// ---- the size rule (menu v2 3.1): a logical canvas of cells drawn at a whole multiple k (nearest neighbour). The
// Text size row (menu redesign stage 1; the [video] key stays menu_size, so old ini files keep their choice): Default (was
// Auto), Large, Small, Extra large
#define MENU_SIZE_AUTO   0
#define MENU_SIZE_LARGE  1
#define MENU_SIZE_SMALL  2
#define MENU_SIZE_XLARGE 3
// The Menu theme row (owner 11-28): Pixel (the default: pixel faces, frames and cursor) or AAA (Barlow, clean panels)
#define MENU_THEME_PIXEL 0
#define MENU_THEME_AAA   1
int gfxhost__menu_theme_now(void);
extern _Atomic int gfxhost__menu_theme;   // -1: not read yet
#define MENU_CANVAS_MIN_W 352
#define MENU_CANVAS_MIN_H 240
typedef struct { int k, cw, ch; } MenuScale;   // k pixels a cell; the canvas in cells
// k_auto = max(1, floor(H / 360)), lowered until the canvas is at least 352 x 240 cells; Large = k_auto + 1 (if the
// canvas still fits), Extra large = k_auto + 2 (or + 1, whatever fits), Small = k_auto - 1 (at least 1). Default on a
// window at most 480 lines high picks Large (q4).
MenuScale gfxhost__menu_scale(int win_w, int win_h, int pref);
typedef struct { int x, y, w, h; } MenuRect;   // cells, on the canvas
#define MENU_ROW_H 18                  // a row, a section header too (Pixel Operator's 13-cell line and a 5-cell gap; 54 px at 1080p)
// The full-screen layout (menu redesign stage 1, design 2): the canvas is the whole window (content capped at 16:9 and
// centred on wider windows), 5 % side margins; a header band (title, the tab strip), the row list (58 % of the content
// width) and the description panel at its right, the footer band at the bottom. Narrow or small canvases (under 4:3, at
// most 240 cells high, or Text size Large and up) fold the panel into a strip under the list (`strip`).
typedef struct {
    MenuScale s;
    int ox, oy;                        // the canvas's top-left in window pixels (centred)
    MenuRect panel;                    // the content area (the whole canvas less the margins; the backdrop plate)
    MenuRect head, tabs, list, help, footer, prompt;   // help: the description panel (or the strip)
    int strip;                         // 1: the panel is a strip under the list
    int vis;                           // rows that fit in the list
    int tab_first, tab_last;           // the tabs shown (the strip scrolls to keep the active one in view)
    MenuRect tab[MENU_VIEW_TABS], lchip, rchip;
    int more_left, more_right;         // tabs cut off on that side
    int label_x, value_x, value_w;     // the row's columns (cells from the list's left)
    int num_w;                         // a slider row's number column (0: the default 48; the HDR calibration rows widen it)
    int help_lines;                    // small text lines the help box holds
} MenuLayout;
// Lay the view out for a window (pure: no Vulkan; the drawer and the tests read the same rectangles)
void gfxhost__menu_layout(const MenuView *v, int win_w, int win_h, int pref, MenuLayout *L);
// the rows the list shows for a window (menu.c's scrolling)
int gfxhost__menu_vis_rows(int win_w, int win_h, int pref);
// The width of s in cells. `face` is a ui_font.h face, or MENU_FACE(face, k) for a smooth face drawn at k pixels a
// cell (AAA theme: the width is measured at the drawn size and rounded up to cells); a pixel face is the same at any k.
#define MENU_FACE(face, k) ((face) | (k) << 8)
int gfxhost__menu_tw(int mface, const char *s);
// The faces a theme draws its body (small 0) and small text (small 1) with, for k pixels a cell
int gfxhost__menu_face(int theme, int small, int k);
// the smooth faces' drawn scale (ui_font s2 half steps) for k pixels a cell: a row as tall as Pixel Operator's 13 cells;
// and a MENU_FACE's (its small flag: m5x7's 11-cell row)
int gfxhost__menu_s2(int face, int k);
int gfxhost__menu_face_s2(int mface);
// Text fitting in a face (cells, gfxhost__menu_tw): the widest prefix of s that fits max_w cells, ".." added when cut
void gfxhost__menu_fit(int face, const char *s, int max_w, char *out, size_t n);
// Word-wrap s into lines of at most max_w cells; returns the lines written (at most nl)
int gfxhost__menu_wrap(int face, const char *s, int max_w, char (*out)[128], int nl);
// The overflow ladder of a choice row's value (UI i18n M1 step 8, plan 4; proposal: grow, marquee, short form): the value
// text sits between "<" and ">" in a column of L->value_w cells at L->value_x. Too wide:
//   1. grow: the column starts further left into the label column's spare (the label's own width + a 4-cell gap + the
//      room of the changed mark or the "locked" word kept; only this row moves);
//   2. the selected row scrolls the full text (marquee: MENU_MARQUEE_PAUSE_MS still, then 1 cell a MENU_MARQUEE_CELL_MS,
//      still again at the end, then from the start), clipped to the text room;
//   3. an unselected row shows the short form (when it fits the grown column), else the full text cut with "..".
#define MENU_VALUE_ARROWS 24          // the cells the arrows and their gaps take of the column
#define MENU_VALUE_GAP 4              // kept between the label and a grown column
#define MENU_MARQUEE_PAUSE_MS 600
#define MENU_MARQUEE_CELL_MS 67       // (4 frames at 60 Hz; by the clock, so a 30 fps game scrolls at the same speed)
enum { MENU_FIT_FULL = 0, MENU_FIT_GROWN = 1, MENU_FIT_MARQUEE = 2, MENU_FIT_SHORT = 3, MENU_FIT_CUT = 4 };
typedef struct {
    int mode;                          // MENU_FIT_*
    int x, w;                          // the column (cells from the list's left): the arrows sit at x and x + w - 6
    int tx, tw;                        // the text room in it (cells): text is centred there, a marquee is clipped to it
    int scroll;                        // MENU_FIT_MARQUEE: cells the text is moved left by
    char text[160];                    // what to draw
} MenuValueFit;
// label_w: the label's drawn width; mark_room: cells left of the column its marks need (changed mark, "locked");
// ms: time since this row was selected with this value (marquee only)
void gfxhost__menu_value_fit(int face, const MenuLayout *L, int label_w, int mark_room, const char *value, const char *value_short, bool selected, uint32_t ms, MenuValueFit *out);
// the marquee's offset in cells for a text `over` cells wider than its room, `ms` after it started (0 .. over, looping)
int gfxhost__menu_marquee(int over, uint32_t ms);
// The window size the menu was last drawn at (vulkan/hud.c writes it each draw; 0: not drawn yet, 1280 x 720 assumed)
extern _Atomic int gfxhost__menu_win_w, gfxhost__menu_win_h;
// The Menu size row (MENU_SIZE_*; the [video] list's menu_size, or the legacy Display row); -1: not read yet
extern _Atomic int gfxhost__menu_size;
int gfxhost__menu_size_now(void);

// 1 while the menu is up: device.c's one branch per present
extern _Atomic int gfxhost__menu_visible;
// The text as last built (a copy under the text lock: the render thread never waits for the rows' callbacks).
// false: the menu is closed (out untouched).
bool gfxhost__menu_text(MenuText *out);
// The Vsync row (GFXHOST_MENU_ITEM_VSYNC) and the swapchain (vulkan/device.c), as VkPresentModeKHR numbers
// (0 IMMEDIATE, 1 MAILBOX, 2 FIFO, 3 FIFO_RELAXED; 4 Auto, the row only); no Vulkan header here. menu.c writes want (the row's value: at a
// bind, at each store; -1 nothing yet), device.c writes offered (bit n: the surface offers mode n; 0 not known yet: the
// row shows every mode) and cur (the swapchain's mode now, -1 none) each time it makes a swapchain, and makes a new one
// at the next frame when want changes.
extern _Atomic int gfxhost__present_want;
extern _Atomic unsigned gfxhost__present_offered;
extern _Atomic int gfxhost__present_cur;
extern _Atomic unsigned gfxhost__present_bad;   // device.c: the modes Auto skips here (the known-bad table)
// Auto's pick among offered (bit n: mode n) without bad: MAILBOX, FIFO_RELAXED, FIFO; with every one of those bad or
// missing: MAILBOX if offered, else IMMEDIATE if offered, else FIFO. A wish 0..3 that is offered stays (an explicit
// choice wins, known bad or not); any other wish (Auto, unknown, not offered) is Auto's pick.
int gfxhost__present_resolve(int want, unsigned offered, unsigned bad);
// "auto", "fifo" / "on", "fifo_relaxed" / "fifo-relaxed" / "adaptive", "mailbox" / "fast", "immediate" / "off" (or 0..4) -> the
// mode; -1 for NULL / empty / anything else
int gfxhost__present_parse(const char *s);
// the mode's ini / log name ("fifo", "fifo_relaxed", "mailbox", "immediate", "auto"; "?" otherwise) and its menu name
const char *gfxhost__present_name(int mode);
const char *gfxhost__present_menu_name(int mode);
// The GPU row (GFXHOST_MENU_ITEM_GPU) and the device choice (vulkan/device.c pick_device): the port's saved choice
// ("" none), and after the pick the device names (n of them, full names), the row's value (0 Auto, k = device k - 1)
// and whether NXGLUE_GPU fixes it (the row is then locked).
const char *gfxhost__menu_gpu_saved_sel(void);
void gfxhost__menu_gpu_devices(int n, const char *const *names, int32_t value, bool locked);
// a device name as the row shows it (vendor words and a driver suffix dropped: "RTX 2060", "UHD Graphics 770")
void gfxhost__gpu_short_name(const char *full, char *out, size_t n);
// The combo (r40): GFXHOST_MENU_COMBO's text (both, back_start, l3_r3, start_hold, l3_r3_hold, external, all, or
// 0..6; NULL / empty / unknown: l3_r3_hold, the same chords as both) -> GFXHOST_MENU_COMBO_*, and the chords a value turns on (outside 0..6: both)
int gfxhost__menu_parse_combo(const char *s);
void gfxhost__menu_combo_chords(int combo, bool *back_start, bool *l3_r3, bool *start_hold);
// Tests (tests/core/t_core_menu.c): forget every page, binding and state, as before the first call
void gfxhost__menu_test_reset(void);
// The [video] settings list's core side (settings_video.c, CONTRACTS §1.20): the device pick's list (picked: k, 0 Auto),
// the gpu item's stored name for the pick (NULL: the port did not set it through the list), the frame rate cap's wait
// (the present, before the window image), and a test reset
void gfxhost__sv_gpu_devices(int n, const char *const *names, int32_t picked);
const char *gfxhost__sv_gpu_sel(void);
void gfxhost__fps_cap_wait(void);
// the frame rate cap in effect (0 off) and the render_skip item (0 off, 1 safe, 2 fast): read by the frame skip at
// each present (vulkan/frameskip_exec.h)
int gfxhost__sv_fps_cap(void);
int gfxhost__sv_render_skip(void);
// 3D display output (VR V1 S1, settings_video.c): {mode, format, separation, convergence, swap} (stereo_pack.h StereoCfg)
void gfxhost__sv_stereo(int32_t v[5]);
void gfxhost__sv_aspect(int32_t v[3]);   // (settings_video.c) the Aspect row: mode, zoom %, set by hand
// the scale_filter item (SCALE_FILTER_*, screen_filter.h): the present pass filter when it scales (exec_present.c)
int gfxhost__sv_scale_filter(void);
// the render skip ratio n for a frame rate cap: floor(60 / cap), so the presented rate is never below the cap
// (30 -> 2, 20 -> 3, 15 -> 4, at most 4); 0 = nothing skipped (no cap, or a cap above 30 fps: n would be 1)
static inline int gfxhost__render_skip_ratio(int cap) {
    int n = cap > 0 ? 60 / cap : 0;
    return n < 2 ? 0 : n > 4 ? 4 : n;
}
int32_t gfxhost__sv_fps_target(void);   // (settings_video.c: the [video] list's fps_target, fps_target.h values)
void gfxhost__sv_test_reset(void);
