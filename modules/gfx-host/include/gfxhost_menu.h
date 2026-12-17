// gfx-host: the shared in-game menu (CONTRACTS §1.17, r26, HOST_ABI 9; the GPU row r30, HOST_ABI 10; settings lists
// and COMBO_EXTERNAL r36, HOST_ABI 12; set_choices r37, HOST_ABI 13; confirm rows and Restore defaults r66, no HOST_ABI step;
// menu v2 r67: tabs across the top (L / R), the size rule, the Pixel look, keep-or-revert, no HOST_ABI step). Rows drawn by
// the library over the window image, one panel with a tab a page, opened by a controller chord the library detects. The port feeds its pad
// state; the library says whether the menu is up and hands back the pad state the game should get. The port adds its
// own pages through the same row API as the library's; ports never draw. No game pause.
// Includable next to either gfxhost.h (stage A) or gfxhost_next.h (forward declarations only). Built into the
// stage-A core (libgfxhost.a) today; the calls are part of HOST_ABI 9 (a minor step: new calls only), the GPU row's
// two calls of HOST_ABI 10 (the same kind of step).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
// libgfxhost.so.0 is built with hidden visibility: these calls are exported like the stage-A ones.
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_SO_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_SO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// ---- pad state in. Any controller layer can feed it (SDL in the ports today, a separate controller library later):
// buttons by position, bit n = SDL3's SDL_GamepadButton n for 0..14 (Xbox names: SOUTH is Xbox A / Switch B), the
// analog triggers as two buttons. In the menu, EAST (the Switch's A position) applies and SOUTH (Switch B) goes back.
#define GFXHOST_PAD_SOUTH       (1u << 0)
#define GFXHOST_PAD_EAST        (1u << 1)
#define GFXHOST_PAD_WEST        (1u << 2)
#define GFXHOST_PAD_NORTH       (1u << 3)
#define GFXHOST_PAD_BACK        (1u << 4)    // Back / Select / Minus
#define GFXHOST_PAD_GUIDE       (1u << 5)    // Guide / Home: always opens and closes the menu
#define GFXHOST_PAD_START       (1u << 6)    // Start / Plus
#define GFXHOST_PAD_LSTICK      (1u << 7)    // L3
#define GFXHOST_PAD_RSTICK      (1u << 8)    // R3
#define GFXHOST_PAD_LSHOULDER   (1u << 9)
#define GFXHOST_PAD_RSHOULDER   (1u << 10)
#define GFXHOST_PAD_DPAD_UP     (1u << 11)
#define GFXHOST_PAD_DPAD_DOWN   (1u << 12)
#define GFXHOST_PAD_DPAD_LEFT   (1u << 13)
#define GFXHOST_PAD_DPAD_RIGHT  (1u << 14)
#define GFXHOST_PAD_LTRIGGER    (1u << 16)
#define GFXHOST_PAD_RTRIGGER    (1u << 17)

typedef struct GfxhostPadState {
    uint32_t size;                // sizeof(GfxhostPadState)
    uint32_t buttons;             // GFXHOST_PAD_* held now
    int32_t lx, ly, rx, ry;       // sticks, -32767..32767, y up
    uint64_t t_ns;                // when it was sampled, on the host clock (GfxhostHost.now_ns); 0: the library reads it
} GfxhostPadState;

typedef struct GfxhostMenuOut {
    uint32_t size;                // sizeof(GfxhostMenuOut)
    uint32_t open;                // 1: the menu is up
    uint32_t mask_game;           // 1: the game gets no input now (the menu is up, or buttons pressed in it are still held)
    uint32_t events;              // GFXHOST_MENU_EV_* since the previous call
    GfxhostPadState game;         // what the game gets: all zero while mask_game; Start held back / replayed (start_hold)
} GfxhostMenuOut;
#define GFXHOST_MENU_EV_OPENED   1u
#define GFXHOST_MENU_EV_CLOSED   2u
#define GFXHOST_MENU_EV_CHANGED  4u   // a row's value was applied (the row's apply callback ran)
#define GFXHOST_MENU_EV_QUIT     8u   // Quit was confirmed: the port ends the game through its own quit path

// Feed the pad: at least once per presented frame (a Start hold and the replayed tap are timed from these calls), and
// as often as the port likes in between (on each controller event). Runs the combo detection and the menu's
// navigation, and the rows' callbacks (on this thread). Any thread, one at a time per instance (the library locks).
// Returns 0 (GFXHOST_OK) or GFXHOST_E_INVALID (0x100: in / out NULL or a size too small). With GFXHOST_MENU=0 the
// menu never opens and out->game is *in.
GFXHOST_SO_EXPORT uint32_t gfxhost_menu_pad(struct GfxhostInstance *inst, const GfxhostPadState *in, GfxhostMenuOut *out);

// Which chord opens the menu (the library row "Menu button", GFXHOST_MENU_COMBO; Guide always does). r40
// (11-15): BOTH (the default) is L3 + R3 and the Start hold, the same as L3R3_HOLD; Back + Start (the Batocera /
// ROCKNIX exit chord) is opt-in (BACK_START, or ALL for the r38 "all three"). The numbers are unchanged; ALL is new.
// Owner 11-21: with GFXHOST_MENU_COMBO unset the library uses L3R3_HOLD (the name every port ships; chords unchanged).
#define GFXHOST_MENU_COMBO_BOTH        0   // the library's standard: L3 + R3 and the Start hold (r38: all three)
#define GFXHOST_MENU_COMBO_BACK_START  1   // Back + Start
#define GFXHOST_MENU_COMBO_L3_R3       2   // L3 + R3
#define GFXHOST_MENU_COMBO_START_HOLD  3   // hold Start for menu_hold_ms: Start never reaches the game as pressed;
                                           // released sooner it is replayed as a 50 ms tap
#define GFXHOST_MENU_COMBO_L3R3_HOLD   4   // L3 + R3 and the Start hold (no Back + Start): since r40 the same as BOTH
#define GFXHOST_MENU_COMBO_EXTERNAL    5   // HOST_ABI 12: the port's controller layer detects the chord and sets GUIDE
                                           // for one feed. The library detects nothing (Guide only), hides its three
                                           // Controls rows and applies no deadzone ("external"; CONTRACTS §1.17 r36)
#define GFXHOST_MENU_COMBO_ALL         6   // r40: Back + Start, L3 + R3 and the Start hold ("all": the r38 BOTH). An
                                           // older library reads 6 as its BOTH, which was all three: the same chords

// ---- rows and pages
#define GFXHOST_MENU_TOGGLE   1u   // 0 / 1 ("Off" / "On", or choices[0..1])
#define GFXHOST_MENU_CHOICE   2u   // one of choice_count names (values: choice_values, or 0..n-1)
#define GFXHOST_MENU_RANGE    3u   // min..max in steps of step, shown with unit
#define GFXHOST_MENU_ACTION   4u   // A runs apply(ctx, id, 0)
// flags
#define GFXHOST_MENU_RESTART   1u  // the value takes effect at the next start: '*' in the row's gutter (r45, always)
#define GFXHOST_MENU_READONLY  2u  // shown, never changed (a value the environment fixes)
#define GFXHOST_MENU_HIDDEN    4u  // not shown (gfxhost_menu_bind: hide a library row)
#define GFXHOST_MENU_REBUILD   8u  // r45: the value takes effect at the next start after the port rebuilds (re-lifts) its
                                   // game code (the setup screen's stale check, §1.21): '#' in the gutter. Set it WITH
                                   // GFXHOST_MENU_RESTART: a library before r45 ignores this bit and still marks restart
#define GFXHOST_MENU_CONFIRM  16u  // r66: a destructive ACTION row (reset bindings, delete a save) that needs A twice. The
                                   // first A shows "Press again to confirm" in the row for GFXHOST_MENU_CONFIRM_MS; a
                                   // second A in that time runs apply; any other button or direction, the timeout, or
                                   // closing the menu cancels it. Ignored on other row types. A library before r66
                                   // ignores the bit: there one A runs the action (no new call, no HOST_ABI step)
#define GFXHOST_MENU_CONFIRM_MS 3000
// r45 apply marks: every row of a page has a one-character gutter left of its label: '*' (RESTART), '#' (REBUILD) or
// ' ' (live), so labels stay aligned and the class shows before any change. A page with marked rows gets a legend line;
// once a marked row's value differs from the one in effect, every list gets "Restart to apply: <labels>". A port
// drawing its own (structured) menu reads the same class from these flags (settings lists: SETDESC_F_RESTART /
// SETDESC_F_REBUILD); GFXHOST_MENU_APPLY_CLASS gives 0 live, 1 restart, 2 rebuild.
#define GFXHOST_MENU_APPLY_LIVE     0
#define GFXHOST_MENU_APPLY_RESTART  1
#define GFXHOST_MENU_APPLY_REBUILD  2
#define GFXHOST_MENU_APPLY_CLASS(flags) (((flags) & GFXHOST_MENU_REBUILD) ? GFXHOST_MENU_APPLY_REBUILD : \
                                         ((flags) & GFXHOST_MENU_RESTART) ? GFXHOST_MENU_APPLY_RESTART : GFXHOST_MENU_APPLY_LIVE)

typedef struct GfxhostMenuRow {
    uint32_t size;                // sizeof(GfxhostMenuRow)
    uint32_t type;                // GFXHOST_MENU_TOGGLE..ACTION
    uint32_t flags;               // GFXHOST_MENU_RESTART | READONLY | HIDDEN | REBUILD (r45) | CONFIRM (r66)
    int32_t id;                   // the port's own number for the row, handed to the callbacks
    const char *label;            // at most 26 characters shown, printable ASCII
    const char *const *choices;   // CHOICE: choice_count names (at most 16 characters shown); TOGGLE: NULL or two
    const int32_t *choice_values; // CHOICE: each name's value; NULL: 0..choice_count-1
    uint32_t choice_count;
    int32_t min, max, step;       // RANGE (step 0: 1)
    const char *unit;             // RANGE: written after the number ("%", " ms"); NULL: none
    int32_t *value;               // where the value lives (read whenever the menu is drawn); NULL: get / set
    int32_t (*get)(void *ctx, int32_t id);
    void (*set)(void *ctx, int32_t id, int32_t v);
    void (*apply)(void *ctx, int32_t id, int32_t v);   // after A stored a changed value (persist it here), or ACTION
    void *ctx;
} GfxhostMenuRow;


// The library's rows. A port binds a row to its own value (value or get / set) and apply (to persist it), or hides
// it. Unbound: HUD, MENU_COMBO, MENU_HOLD_MS and STICK_DEADZONE keep the library's value (from the GFXHOST_ settings of
// the same name, not saved); GAME_DRS, RES_MODE and UPSCALER are hidden (their values are the port's).
#define GFXHOST_MENU_ITEM_HUD            1u  // Debug: HUD off / fps / frame time / full (live: NXGLUE_HUD)
#define GFXHOST_MENU_ITEM_GAME_DRS       2u  // Performance: the game's own dynamic resolution (toggle, restart)
#define GFXHOST_MENU_ITEM_RES_MODE       3u  // Display: render scale (the GFXHOST_OPT_RES_MODE values, live)
#define GFXHOST_MENU_ITEM_UPSCALER       4u  // Display: Bilinear / FSR 1 (GFXHOST_OPT_UPSCALER values, live)
#define GFXHOST_MENU_ITEM_MENU_COMBO     5u  // Controls: GFXHOST_MENU_COMBO_* (live)
#define GFXHOST_MENU_ITEM_MENU_HOLD_MS   6u  // Controls: the Start hold, 200..5000 ms (live)
#define GFXHOST_MENU_ITEM_STICK_DEADZONE 7u  // Controls: 0..40 %. r40: input-host's stick_deadzone owns the value; a
                                             // port binds this row to it (get / set onto input-host) or leaves it
                                             // unbound: then hidden, value 0 (the gfx-host row was
                                             // deleted in lib-rename F6)
#define GFXHOST_MENU_ITEM_QUIT           8u  // "Quit game" (A twice; r67: the System tab's last row): GFXHOST_MENU_EV_QUIT, then apply
#define GFXHOST_MENU_ITEM_VSYNC          9u  // Display: Vsync (live: a new swapchain at the next frame). Values are the
                                             // GFXHOST_VSYNC_* (VkPresentModeKHR numbers); the row offers only the modes
                                             // the window surface reports (Auto always). NXGLUE_PRESENT in the
                                             // environment fixes it (shown locked). Unbound: default Auto, not saved
                                             // (CONTRACTS §1.17, r29)
#define GFXHOST_VSYNC_OFF                0   // IMMEDIATE: no wait, tearing
#define GFXHOST_VSYNC_FAST               1   // MAILBOX: no tearing, the newest frame shown at each refresh
#define GFXHOST_VSYNC_ON                 2   // FIFO (the default)
#define GFXHOST_VSYNC_ADAPTIVE           3   // FIFO_RELAXED: FIFO, a late frame shown at once (may tear)
#define GFXHOST_VSYNC_AUTO               4   // the default: MAILBOX, else FIFO_RELAXED, else FIFO, skipping the modes
                                             // known bad on this system (then IMMEDIATE if nothing else is offered)
#define GFXHOST_MENU_ITEM_GPU           10u  // Display: "GPU", restart only (HOST_ABI 10, CONTRACTS
                                             // r30). Values: 0 Auto (discrete first), k = the k-th Vulkan device of this
                                             // start (1-based); the names are the devices'. Hidden unbound and when the
                                             // machine has one device; locked when NXGLUE_GPU is set (it wins). The port
                                             // saves a name, not the number (gfxhost_menu_gpu_name), and hands it back
                                             // at the next start (gfxhost_menu_gpu_saved). (9: the Vsync row, r29)
// The binding's value, get, set, apply, ctx and flags replace the library's; its choices / choice_values (when set)
// replace the row's names; type, label and range stay the library's. Before the first gfxhost_menu_pad. Returns 0 or
// GFXHOST_E_INVALID (an unknown item, a binding of a wrong size). Binding VSYNC hands the bound value to the
// swapchain at once (the port's saved choice applies from the first frame it can).
GFXHOST_SO_EXPORT uint32_t gfxhost_menu_bind(struct GfxhostInstance *inst, uint32_t item, const GfxhostMenuRow *binding);

// ---- the GPU row (GFXHOST_MENU_ITEM_GPU; HOST_ABI 10, a minor step: two new calls)
// The port's saved GPU choice (its ini value: a device name or any NXGLUE_GPU form; NULL, "" or "auto": Auto), before
// the Vulkan device is made (before gfxhost_window_open). NXGLUE_GPU in the environment wins. A saved
// choice that matches no usable device is logged and Auto is used. Copied; returns 0, or GFXHOST_E_INVALID (longer
// than 255 bytes).
GFXHOST_SO_EXPORT uint32_t gfxhost_menu_gpu_saved(struct GfxhostInstance *inst, const char *sel);
// What a port saves for GPU row value v: "auto" for 0 (or a value past the device list), else that device's full
// name (VkPhysicalDeviceProperties.deviceName), which selects it again however the devices are numbered next time.
// The string stays valid until the process ends.
GFXHOST_SO_EXPORT const char *gfxhost_menu_gpu_name(struct GfxhostInstance *inst, int32_t v);

// ---- settings lists (HOST_ABI 12, CONTRACTS §1.17 r36 and §1.20; settings_desc.h v1)
// The port hands the menu the settings lists it aggregates (its own wrapped copies of each library's lists, the port's
// own list), and the order of the pages. Rows are made from the items by item.page and item.order, read through the
// list's callbacks at every draw: values, state (available 0: hidden; locked: greyed with " lock" and a footer naming
// the variable when origin is ENV; r45: SETDESC_F_RESTART / SETDESC_F_REBUILD give the gutter '*' / '#', and with
// pending the footer "Restart to apply: <labels>") and dynamic choices. A change is the list's set(id, v, SETDESC_ORIGIN_MENU), on the thread of gfxhost_menu_pad under the
// menu's lock (lock order: menu, then the port's config, then the library). A page scrolls past 24 rows.
// Adding the library's own [video] list (owner "gfxhost", section "video") retires its legacy Display rows (render
// scale, upscaler, Vsync, GPU) and Debug rows (HUD, overlay size); the bound rows API keeps working for the others.
struct SetdescList;
typedef struct GfxhostMenuPageSpec {
    uint32_t size;                // sizeof(GfxhostMenuPageSpec)
    uint32_t max_audience;        // rows of this audience or lower are on the page (0: SETDESC_AUD_PLAYER)
    const char *page;             // the page id items name: "display" (lower_snake, < 32 characters)
    const char *title;            // shown: "Display" (< 48 characters)
    uint32_t advanced_audience;   // rows above max_audience up to this one go to the page's "Advanced >" sub-list
                                  // (0: SETDESC_AUD_ADVANCED; SETDESC_AUD_DEBUG: debug rows too); above it: hidden
    union {                       // r66: was uint32_t reserved (0); a library before r66 ignores the bits
        uint32_t flags;           // GFXHOST_MENU_PAGE_*
        uint32_t reserved;
    };
} GfxhostMenuPageSpec;
// r66: the page ends with a "Restore defaults" row (confirm twice, as GFXHOST_MENU_CONFIRM). It sets every item of this
// page and its Advanced list back to the default the library copied when the list was added (SetdescItem.def, or
// def_text for a DYNENUM), through the list's set / set_text with SETDESC_ORIGIN_MENU, like any menu change. Skipped:
// actions, STRING items (paths, the game path), NO_PERSIST items, locked items, rows hidden (available 0) and the
// legacy bound rows folded into the page. Only this page: game saves are never settings items, and bindings are reset
// only from the page that holds them. Afterwards the page says how many changed and which restart / rebuild rows did
// ("Restart needed: *Language"). The port saves the ini as for any other menu change.
#define GFXHOST_MENU_PAGE_RESTORE 1u
// The settings pages' order and audiences (n <= 32). Copied. An item whose page is not listed gets a page titled from
// its id ("hud_extra" -> "Hud extra"), after the listed ones. In the top list the settings pages come after the
// pages of gfxhost_menu_add_page and before the library's own. Returns 0, GFXHOST_E_INVALID (pages NULL with n > 0, a
// spec of a wrong size, a bad page id, no title, an audience above 3) or GFXHOST_E_LIMIT. Any time; may be called again.
GFXHOST_SO_EXPORT uint32_t gfxhost_menu_set_pages(struct GfxhostInstance *inst, const GfxhostMenuPageSpec *pages, uint32_t n);
// One list's rows (at most 16 lists). The list is kept by pointer: it and its items stay valid until the process
// ends (static storage, as settings_desc.h's strings). Returns 0, GFXHOST_E_INVALID (NULL, a size below v1, a version
// other than NXGLUE_ABI, a callback missing, an item of a wrong size, a DYNENUM without choices, a bad page id, the same
// list twice) or GFXHOST_E_LIMIT (lists or pages).
GFXHOST_SO_EXPORT uint32_t gfxhost_menu_add_settings(struct GfxhostInstance *inst, const struct SetdescList *wrapped);
// (Drawing, r67: the value column fits the value in the menu's pixel face and cuts it with ".."; the text dump
// (NXGLUE_DEBUG_LOG=menu_text_log) still adds the r37 line with the whole value, up to 50 characters.)

#ifdef __cplusplus
}
#endif
