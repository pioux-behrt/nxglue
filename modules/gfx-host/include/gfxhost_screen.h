// gfx-host: the screen view (CONTRACTS §1.27, HOST_ABI 22: a minor step, new calls only; the video background
// gfxhost_screen_bg_stream: HOST_ABI 32, §1.39; row images, gfxhost_screen_image and GfxhostScreenView.images:
// HOST_ABI 49) and the prepare call.
// A declarative screen for everything a port shows before the game runs (first-launch setup: welcome, folder picker,
// options, progress, problem pages, "Starting..."): the caller (sys-host's setup engine through the port's binder)
// says WHAT is on the page as plain data; the library draws it in the port's window with the HUD font over an
// optional background image, and turns the pad, the keyboard and the mouse into navigation events the same way on
// every page and in every port (edges, repeat, list scroll, left / right on option rows, mouse hit-test, wheel).
// Nothing here knows about dumps, builds or files: the library has no setup text of its own beyond the footer hint.
// Ready path: a port whose game can start never calls these, so no window is touched and no frame drawn.
// (gfxhost_setup.h, r39, stays one release for ports not yet converted.)
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "gfxhost_menu.h"   // (GfxhostPadState, GFXHOST_PAD_*, GFXHOST_SO_EXPORT)

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// ---- the background slot: any native size, idle frames, the safe area
typedef struct GfxhostScreenRect { int32_t x, y, w, h; } GfxhostScreenRect;
#define GFXHOST_SCREEN_BG_MAX_FRAMES 32u   // (16 before 11-20; a raise, no version step: 16-frame callers are unchanged)
#define GFXHOST_SCREEN_BG_MAX_SIDE   4096u
typedef struct GfxhostScreenBg {
    uint32_t size;                 // sizeof(GfxhostScreenBg)
    uint32_t w, h;                 // native pixels, 1..GFXHOST_SCREEN_BG_MAX_SIDE each
    uint32_t n_frames;             // 1..GFXHOST_SCREEN_BG_MAX_FRAMES
    uint32_t frame_ms;             // the idle loop: each frame shown this long (0: frame 0 only)
    uint32_t scrim_permille;       // FULL pages: black over the art at this strength, 1..1000 (0: 700)
    const uint8_t *const *frames;  // n_frames pointers to w * h * 4 bytes RGBA8 (sRGB-encoded, rows top-down, no padding);
                                   // copied by gfxhost_screen_begin (the caller may free them after it returns)
    GfxhostScreenRect safe;        // the UI area in native pixels: PANEL text goes inside it, the placement keeps it
                                   // in the window (w or h 0: the whole image)
    int32_t crop43_x0, crop43_x1;  // the x range in native pixels a narrow (4:3) window keeps centred
                                   // (x1 <= x0: the image's centre)
} GfxhostScreenBg;
// Placement: drawn nearest-neighbour at the smallest integer scale that covers the window (so 480x270 art is 4x at
// 1920x1080, 3x at 1280x720 and 8x at 3840x2160), centred on the crop range, then moved (by whole art pixels) as
// little as needed to keep the safe rect inside the window. The art is never stretched unevenly and never letterboxed.

#define GFXHOST_SCREEN_F_BACK_START_QUITS 1u   // Back + Start = GFXHOST_SCREEN_EV_QUIT (desktop builds; on Batocera /
                                               // ROCKNIX the OS owns that chord and ends the process)
typedef struct GfxhostScreenCfg {
    uint32_t size;                 // sizeof(GfxhostScreenCfg)
    uint32_t flags;                // GFXHOST_SCREEN_F_*
    const GfxhostScreenBg *bg;     // NULL: a plain dark background (PANEL text then sits in a centred box)
} GfxhostScreenCfg;

// ---- the page
#define GFXHOST_SCREEN_PANEL 0u    // text inside the art's safe rect (welcome, found, review, progress, resume, starting)
#define GFXHOST_SCREEN_FULL  1u    // a scrim over the art and a 60-column box (picker, options, problem pages, details)
// (a PANEL page whose text does not fit the safe rect at text scale 2 or more is drawn as FULL)

#define GFXHOST_SCREEN_ITEM_ACTION 0u   // a button row: A / Enter / a click runs it (EV_ACTIVATE)
#define GFXHOST_SCREEN_ITEM_OPTION 1u   // label and value: Left / Right (EV_CHANGE -1 / +1); A, Enter, a click: +1;
                                        // right click: -1
#define GFXHOST_SCREEN_ITEM_ENTRY  2u   // a list entry (a folder, a root): A / Enter / double-click opens it
                                        // (EV_ACTIVATE); one click only puts the cursor on it
#define GFXHOST_SCREEN_ITEM_TEXT   3u   // a line in the list that the cursor skips (a heading, a phase line)

#define GFXHOST_SCREEN_ICON_NONE   0u
#define GFXHOST_SCREEN_ICON_FOLDER 1u
#define GFXHOST_SCREEN_ICON_UP     2u   // ".." (the parent folder)
#define GFXHOST_SCREEN_ICON_DRIVE  3u   // a mount, a root
#define GFXHOST_SCREEN_ICON_USB    4u   // removable storage
#define GFXHOST_SCREEN_ICON_GAME   5u   // the badge: the game's files are here
#define GFXHOST_SCREEN_ICON_DONE   6u   // a phase that is done
#define GFXHOST_SCREEN_ICON_RUN    7u   // a phase that runs now
#define GFXHOST_SCREEN_ICON_TODO   8u   // a phase still to come
#define GFXHOST_SCREEN_ICON_WARN   9u
#define GFXHOST_SCREEN_ICON_ERROR  10u
#define GFXHOST_SCREEN_ICON_COUNT  11u

#define GFXHOST_SCREEN_IF_DISABLED 1u   // drawn dim; the cursor skips it
#define GFXHOST_SCREEN_IF_REBUILD  2u   // the menu's '#' mark (changing it rebuilds a phase)
#define GFXHOST_SCREEN_IF_RESTART  4u   // the menu's '*' mark

typedef struct GfxhostScreenItem {
    uint32_t kind;                 // GFXHOST_SCREEN_ITEM_*
    uint32_t icon;                 // GFXHOST_SCREEN_ICON_*
    uint32_t flags;                // GFXHOST_SCREEN_IF_*
    int32_t id;                    // the caller's: returned in GfxhostScreenOut.item
    const char *label;             // printable ASCII; cut with "..." where the row is too narrow
    const char *value;             // OPTION: the value now; other kinds: a note right-aligned ("USB", "3.1 GB"); NULL: none
    const char *help;              // one line under the list while the cursor is on this row (NULL: none)
} GfxhostScreenItem;

typedef struct GfxhostScreenProgress {
    int32_t permille;              // the bar, 0..1000 (< 0: no bar)
    uint32_t phase, n_phases;      // "Step phase of n_phases: phase_label" (n_phases 0: the label alone)
    const char *phase_label;       // "Recompiling the game code" (NULL: none)
    const char *count;             // the caller's words for the work: "40 of 312 parts" (NULL: none)
    const char *eta;               // "about 12 min left" (NULL: none)
    uint64_t elapsed_ms;           // shown as "elapsed 3:10" (0: not shown)
} GfxhostScreenProgress;

#define GFXHOST_SCREEN_V_ERROR  1u      // the title in the error colour (problem pages, FAILED)
#define GFXHOST_SCREEN_V_CURSOR 2u      // take `cursor` now even though the page id is the same
#define GFXHOST_SCREEN_MAX_ITEMS 256u
#define GFXHOST_SCREEN_MAX_LINES 16u    // body and tail lines each (more are dropped)
typedef struct GfxhostScreenView {
    uint32_t size;                 // sizeof(GfxhostScreenView)
    uint32_t layout;               // GFXHOST_SCREEN_PANEL / _FULL
    uint32_t page;                 // the caller's page id: a new value is a new page (cursor from `cursor`, list
                                   // scrolled to it); the same value keeps the library's cursor and scroll
    uint32_t flags;                // GFXHOST_SCREEN_V_*
    const char *title;             // the top line (NULL: none)
    const char *path;              // a line under the title, cut from the left when too long (the picker's folder)
    const char *const *body;       // paragraph lines, word-wrapped by the library (n_body of them)
    uint32_t n_body;
    const GfxhostScreenItem *items;   // the list (n_items rows; scrolls when longer than the page)
    uint32_t n_items;
    int32_t cursor;                // a new page's cursor: an index into items (< 0 or not selectable: the first that is)
    const GfxhostScreenProgress *progress;   // NULL: no progress block
    const char *const *tail;       // lines drawn as they are under the list, cut not wrapped (log lines; n_tail)
    uint32_t n_tail;
    const char *footer;            // the hint line (NULL: the library's, from what the page has; "": none)
    // (HOST_ABI 49; a view of the earlier size, GFXHOST_SCREEN_VIEW_SIZE_V22, ends above: no images)
    const int32_t *images;         // n_items image ids, one per item (NULL: none): 0 none, else an id given to
                                   // gfxhost_screen_image; that row's icon column shows the image in place of the
                                   // item's icon (an id with no image kept shows the item's icon)
} GfxhostScreenView;
#define GFXHOST_SCREEN_VIEW_SIZE_V22 offsetof(GfxhostScreenView, images)   // the size before HOST_ABI 49

// ---- input
#define GFXHOST_SCREEN_KEY_UP      0x0001u   // pressed since the last call (the caller's key-down events, ORed)
#define GFXHOST_SCREEN_KEY_DOWN    0x0002u
#define GFXHOST_SCREEN_KEY_LEFT    0x0004u
#define GFXHOST_SCREEN_KEY_RIGHT   0x0008u
#define GFXHOST_SCREEN_KEY_ENTER   0x0010u   // Enter / keypad Enter / Space
#define GFXHOST_SCREEN_KEY_BACK    0x0020u   // Backspace / Esc
#define GFXHOST_SCREEN_KEY_HOME    0x0040u
#define GFXHOST_SCREEN_KEY_END     0x0080u
#define GFXHOST_SCREEN_KEY_PGUP    0x0100u
#define GFXHOST_SCREEN_KEY_PGDN    0x0200u
#define GFXHOST_SCREEN_KEY_DETAILS 0x0400u   // Tab / F1 (the pad's L3 + R3)
#define GFXHOST_SCREEN_KEY_X       0x0800u   // the caller's key for the pad's X (suggested: Insert / F2)
#define GFXHOST_SCREEN_KEY_Y       0x1000u   // the caller's key for the pad's Y (suggested: F3)
#define GFXHOST_SCREEN_KEY_HIDDEN  0x4000u   // the caller's key for the pad's Select (suggested: H / F4)
#define GFXHOST_SCREEN_KEY_QUIT    0x2000u   // Ctrl+Q / the window's close button
typedef struct GfxhostScreenPointer {
    uint32_t size;                 // sizeof(GfxhostScreenPointer)
    uint32_t buttons;              // held now: 1 left, 2 right
    int32_t x, y;                  // window pixels (the swapchain's, not points: scale SDL's by the pixel density); < 0: outside
    int32_t wheel;                 // notches since the last call, + = up
    const char *text;              // a path pasted (Ctrl+V) or dropped on the window since the last call (NULL: none)
} GfxhostScreenPointer;

#define GFXHOST_SCREEN_EV_NONE     0u
#define GFXHOST_SCREEN_EV_ACTIVATE 1u   // an ACTION / ENTRY row: item, index
#define GFXHOST_SCREEN_EV_CHANGE   2u   // an OPTION row: item, index, delta -1 / +1
#define GFXHOST_SCREEN_EV_BACK     3u   // B / Backspace / Esc
#define GFXHOST_SCREEN_EV_DETAILS  4u   // L3 + R3, Guide, Tab / F1
#define GFXHOST_SCREEN_EV_X        5u   // the pad's X (Switch layout: the top face button) / KEY_X ("Use this folder")
#define GFXHOST_SCREEN_EV_Y        6u   // the pad's Y (the left face button) / KEY_Y ("Roots")
#define GFXHOST_SCREEN_EV_QUIT     7u   // KEY_QUIT; Back + Start with GFXHOST_SCREEN_F_BACK_START_QUITS
#define GFXHOST_SCREEN_EV_TEXT     8u   // pointer->text arrived: copied to out->text
#define GFXHOST_SCREEN_EV_HIDDEN  10u   // the pad's Select (Back) alone / KEY_HIDDEN: the picker's "show hidden folders" toggle
#define GFXHOST_SCREEN_EV_MOVE     9u   // only the cursor moved (index; for lazy per-row work such as the picker's badge)
typedef struct GfxhostScreenOut {
    uint32_t size;                 // sizeof(GfxhostScreenOut)
    uint32_t event;                // GFXHOST_SCREEN_EV_*: one per call (the first of: QUIT, DETAILS, TEXT, BACK, X, Y, HIDDEN,
                                   // ACTIVATE / CHANGE, MOVE)
    int32_t item;                  // the row's id (-1: no row)
    int32_t index;                 // the row's index in the view's items (-1: none)
    int32_t delta;                 // EV_CHANGE: -1 / +1
    int32_t cursor;                // the cursor now (index; -1: no selectable row)
    char text[1024];               // EV_TEXT
} GfxhostScreenOut;
// Pad (any pad: the caller ORs every connected one, the keyboard stays live): D-pad or left stick move (400 ms, then
// every 110 ms, as the menu), L / R shoulder a page; EAST (Switch A) accepts, SOUTH (Switch B) goes back, NORTH = X,
// WEST = Y; L3 + R3 or Guide = details. Start alone and the Start hold do nothing. A key that mirrors a pad edge
// within 30 ms (a pad-to-key mapper such as gptokeyb) is dropped, so one press never moves twice.

// ---- calls. Main thread for begin / input / frame / end; show from any thread.
// Start (or restart) the screen: the background is copied, the cursor and scroll are reset. GFXHOST_OK,
// GFXHOST_E_INVALID (sizes, a background of a wrong size or frame count). No window is needed yet.
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_begin(struct GfxhostInstance *inst, const GfxhostScreenCfg *cfg);
// The page to draw from now on, copied (strings and items): any thread. GFXHOST_OK, GFXHOST_E_INVALID (NULL, size,
// layout), GFXHOST_E_BUSY (no begin), GFXHOST_E_NO_MEMORY (more than 64 KB of text: cut, still shown).
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_show(struct GfxhostInstance *inst, const GfxhostScreenView *view);
// This poll's input: pad may be NULL (no pad), mouse NULL (no pointer). Fills out (one event). GFXHOST_OK,
// GFXHOST_E_INVALID (out NULL or a size too small), GFXHOST_E_BUSY (no begin).
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_input(struct GfxhostInstance *inst, const GfxhostPadState *pad, uint32_t keys,
                                                const GfxhostScreenPointer *mouse, GfxhostScreenOut *out);
// One window frame of the page (main thread, about 30 times a second; the caller paces it). shot_path: also that
// frame as a PNG. GFXHOST_OK (drawn), GFXHOST_E_DEVICE (nothing drawn: no window or device yet, or a minimised
// window), GFXHOST_E_BUSY (no begin).
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_frame(struct GfxhostInstance *inst, const char *shot_path);
// Stop: the background's copies are freed. The window keeps the last frame until the game presents.
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_end(struct GfxhostInstance *inst);

// ---- a video background (HOST_ABI 32, CONTRACTS §1.39; the AAA theme's loading loop)
// Hand the screen this begin's newest video frame: RGBA8 (sRGB-encoded, rows top-down), w x h (1..GFXHOST_SCREEN_BG_MAX_SIDE
// each), stride bytes per row (>= w * 4); seq = the frame's number (the same seq as the last call: nothing is copied).
// From the next gfxhost_screen_frame on it is drawn in place of the GfxhostScreenBg art: cover-scaled to the whole
// window (bilinear where the device can filter the blit, else nearest), centred; the layout (the art's safe rect and
// placement, FULL pages' scrim) is the art's, as before. The pixels are copied before the call returns into a buffer
// the screen keeps (made at the first call, re-made only when w x h grows: none per frame); the window image is
// uploaded once per new seq. rgba NULL: back to the GfxhostScreenBg art (or the plain background). Main thread, between
// begin and end; gfxhost_screen_end (and a new begin) drop the stream. GFXHOST_OK, GFXHOST_E_INVALID (sizes, stride),
// GFXHOST_E_BUSY (no begin), GFXHOST_E_NO_MEMORY.
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_bg_stream(struct GfxhostInstance *inst, const uint8_t *rgba, uint32_t w, uint32_t h,
                                                    uint32_t stride, uint64_t seq);
// ---- row images (HOST_ABI 49, CONTRACTS §1.27; first user: the app's game list, each game's own icon)
#define GFXHOST_SCREEN_IMAGE_MAX_SIDE 512u
#define GFXHOST_SCREEN_IMAGE_MAX      64u    // ids kept at once
// Keep an image for the rows that name `id` (GfxhostScreenView.images): RGBA8 (sRGB-encoded, rows top-down), w x h
// (1..GFXHOST_SCREEN_IMAGE_MAX_SIDE each), stride bytes per row (>= w * 4). The pixels are copied before the call
// returns; the same id again replaces its image; rgba NULL frees it (an id not kept: GFXHOST_OK). Drawn opaque (alpha is
// not blended) in the row's icon column, fitted into a square of the row's height (aspect kept, centred), over the
// cursor's bar: nearest-neighbour in the Pixel theme, filtered from a mip chain in the AAA theme (where the device
// filters RGBA8 blits). Uploaded at the first frame that shows it, never per frame. Images belong to one begin:
// gfxhost_screen_end and a new begin free them all. Any thread, between begin and end. GFXHOST_OK, GFXHOST_E_INVALID
// (id <= 0, sizes, stride), GFXHOST_E_BUSY (no begin), GFXHOST_E_NO_MEMORY (GFXHOST_SCREEN_IMAGE_MAX ids kept already,
// or no memory).
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_image(struct GfxhostInstance *inst, int32_t id, const uint8_t *rgba, uint32_t w,
                                                uint32_t h, uint32_t stride);

// The user's theme for the library's screens (HOST_ABI 32, §1.39): the [video] menu_theme setting the in-game menu draws
// with (its stored value once the port's aggregator set the list, else NXGLUE_MENU_THEME, else Pixel). No port list is
// read: the theme is the library's setting alone. Any thread, any time (inst may be NULL).
#define GFXHOST_SCREEN_THEME_PIXEL 0u   // the default
#define GFXHOST_SCREEN_THEME_AAA   1u
GFXHOST_SO_EXPORT uint32_t gfxhost_screen_theme(struct GfxhostInstance *inst);

// ---- prepare work before the game starts, with real counts (the setup's NEEDS_DEVICE phases; design S6)
#define GFXHOST_PREPARE_SHADERS   1u   // the shipped variant list and the player's own list: translated, compiled and
                                       // built into pipelines (the same work as the start-up preparation)
#define GFXHOST_PREPARE_PIPELINES 2u   // reserved: pipelines alone (today part of SHADERS): GFXHOST_E_UNSUPPORTED
#define GFXHOST_PREPARE_TEXTURES  3u   // reserved for texture preparation (not landed): GFXHOST_E_UNSUPPORTED
// GfxhostPrepareReq.flags
#define GFXHOST_PREPARE_F_INSTALL 1u   // the install step (§1.36, owner 12-11 "we build the game code on the playing box,
                                       // why not have vulkan compile the shaders too"): every builder but one core (or
                                       // .builders), resumable, and recorded in the prepared state (cache/
                                       // pipelines_prepared.txt: the GPU and driver, the list, how far) so that the game's
                                       // launch does not prepare them again; needs the appended fields (size)
// The install step's status (GFXHOST_PREPARE_F_INSTALL), handed to req->status on the calling thread about 4 times a second
typedef struct GfxhostPrepareStatus {
    uint32_t size;          // sizeof(GfxhostPrepareStatus)
    uint32_t done, total;   // records (pipelines, compute programs) built / in this run (total 0: the game files are indexed)
    uint32_t missing;       // records whose shader is in neither the game files nor the player's code store (skipped)
    uint32_t failed;        // records the translator or the driver refused (the game builds them itself, as before)
    uint32_t builders;      // build threads
    uint64_t cache_bytes;   // the pipeline cache's size now
    const char *archive;    // the game file the current shader comes from (base name; "" none); valid during the call
} GfxhostPrepareStatus;
typedef struct GfxhostPrepareReq {
    uint32_t size;                 // sizeof(GfxhostPrepareReq) (the first six fields alone: no install step)
    uint32_t kind;                 // GFXHOST_PREPARE_*
    const char *romfs;             // the extracted romfs folder of the player's dump
    void *ctx;                     // progress's, status's and cancelled's
    uint32_t flags;                // GFXHOST_PREPARE_F_*
    uint32_t reserved;             // 0
    // appended (the install step; read when size covers them)
    uint32_t builders;             // 0: cpu_count - 1
    uint32_t reserved2;            // 0
    void (*status)(void *ctx, const GfxhostPrepareStatus *st);   // optional
    int (*cancelled)(void *ctx);   // optional, polled every 50 ms on the calling thread: non-zero stops, as *cancel
} GfxhostPrepareReq;
// progress: done of total units (total 0: still counting), done only goes up; any thread of the library's.
typedef void (*GfxhostPrepareProgress)(void *ctx, uint64_t done, uint64_t total);
// Blocks until the work is done or *cancel (any thread) is set; needs the window's device (gfxhost_window_open).
// One run at a time. GFXHOST_OK (done, nothing to do, or stopped by cancel: builds already started finish in the
// background; an install step stopped early is finished by the game's launch, in the background),
// GFXHOST_E_INVALID, GFXHOST_E_UNSUPPORTED (a reserved kind), GFXHOST_E_DEVICE (could not start: no device, no list),
// GFXHOST_E_BUSY (another run).
GFXHOST_SO_EXPORT uint32_t gfxhost_prepare_run(struct GfxhostInstance *inst, const GfxhostPrepareReq *req,
                                               GfxhostPrepareProgress progress, const volatile int *cancel);
// Whether an install step has work (any thread after the window opened; cheap: reads the prepared state): 1 = this
// GPU and driver lack prepared pipelines for the port's shipped list or the player's own list (none prepared yet,
// another GPU or driver, an unfinished or skipped run); 0 = prepared, or no list (a port without one and a player who
// has not played yet); GFXHOST_E_DEVICE before the device exists.
GFXHOST_SO_EXPORT uint32_t gfxhost_prepare_needed(struct GfxhostInstance *inst);

#ifdef __cplusplus
}
#endif
