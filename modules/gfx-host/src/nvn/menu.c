// The shared in-game menu (include/gfxhost_menu.h, CONTRACTS §1.17, r26; menu v2 r67): combo detection, pages of rows,
// navigation and the view the present path draws. No Vulkan and no window: the port feeds its pad state
// (gfxhost_menu_pad), this file decides what the game gets and builds the view model (menu.h MenuView) and its text
// dump; menu_layout.c lays the view out and vulkan/hud.c draws it. r67: tabs across the top (L / R switch, wrapping),
// no page list (B closes from a tab), Quit game on the System tab, ZL / ZR jump, NORTH restore, WEST peek, and the
// keep-or-revert prompt on live Resolution / Fullscreen rows.
// tests/core/t_core_menu.c drives it with made-up pads and times.
//
// Combos (GFXHOST_MENU_COMBO / the "Menu button" row): Guide always toggles the menu; Back + Start and L3 + R3 open it
// when both are down and one was just pressed (r40: both = L3 + R3 and the Start hold, Back + Start only with back_start
// or all, since it is the Batocera / ROCKNIX exit chord); with the Start hold on (both, start_hold, l3_r3_hold, all) the real Start
// never reaches the game: held menu_hold_ms it opens the menu, released sooner it is replayed as a 50 ms tap (the
// logic was the first port's runtime/hle/input.c, start-hold 4510465; moved here). While the menu is up the game gets a
// zero pad, and after it closes it stays zero until every button is up (B or Start, used to close it, never reaches the
// game). Navigation: d-pad or left stick up / down picks a row, left / right changes the value (pending, shown < >), A
// (east) stores it and runs the row's apply, B (south) drops a pending change, then leaves Advanced, then closes. Held
// directions repeat (400 ms, then every 110 ms). No pause: the game runs on under the menu.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "gfxhost_menu.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "settings_desc.h"
#include "hud_text.h"
#include "ext_screens.h"
#include "menu.h"
#include "output_scale.h"
#include "fps_target.h"
#include "adaptive.h"
#include "game_size.h"
#include "gfxhost_settings.h"
#include "utf8.h"
#include "i18n.h"
#include "gfxhost_text.h"
#include "text.h"
#include "picker.h"
#include "hdr_cal.h"
#include "display_line.h"
#include "temporal.h"
bool gfxhost__ext_enabled(void);   // (vulkan/ext_present.c, HOST_ABI 44) an outside renderer was enabled

#define OK_ 0u
#define E_INVALID_ 0x100u
#define E_LIMIT_ 0x113u

#define MAX_PORT_PAGES 12
#define MAX_ROWS 24
#define N_LIB_PAGES 5                   // Display, Performance, Controls, Debug, System (v2: Quit game moved there)
#define ITEM_HUD_SIZE 11u               // (library-only: no public id, a port cannot bind it)
#define ITEM_HUD_CORNER 12u             // (library-only too)
#define ITEM_MENU_SIZE 13u              // (library-only: the v2 Menu size row, Display)
#define ITEM_HDR_CAL 14u                // (library-only: "Calibrate HDR...", Display, shown while the output is HDR; hdr_cal.h)
#define N_ITEMS 15                      // GFXHOST_MENU_ITEM_* 1..10, ITEM_HUD_SIZE, ITEM_HUD_CORNER, ITEM_MENU_SIZE, ITEM_HDR_CAL
#define KNOWN_ITEMS 0x7FEu              // the items bind takes: 1..10 (bit n: item n)
#define TAP_NS 50000000ull              // a short Start press, replayed
#define REPEAT_FIRST_NS 400000000ull
#define REPEAT_NS 110000000ull
#define STICK_NAV 16000                 // a stick past half way counts as the d-pad
#define LABEL_W 26
#define VALUE_W 16
#define MAX_LISTS 16                    // settings lists on the menu (gfxhost_menu_add_settings)
#define MAX_SPAGES 32                   // settings pages
#define MAX_SROWS 64                    // rows of one settings page, or of its Advanced sub-list
#define JUMP_ROWS 8                     // ZL / ZR move the cursor this far
#define REVERT_MS 15000                 // q11: the keep-or-revert prompt's time

extern int gfxhost__hud_mode;           // hud_text.c (-1: not read yet)
extern int gfxhost__hud_size;           // hud_text.c (-1: not read yet)
extern int gfxhost__hud_corner;         // hud_text.c (-1: not read yet)

typedef struct {
    GfxhostMenuRow r;                   // label / choices / choice_values point at the copies below
    char *label;
    char **names;
    int32_t *vals;
    uint32_t item;                      // GFXHOST_MENU_ITEM_* for a library row, 0 for a port's
    int32_t start_value;                // for the restart / rebuild marks: the value in effect
    bool start_known;
} Row;
typedef struct {
    char *title;
    Row rows[MAX_ROWS];
    uint32_t n;
} Page;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;     // pages, bindings, state; the rows' callbacks run under it
static pthread_mutex_t text_mu = PTHREAD_MUTEX_INITIALIZER; // the view and its text dump only
_Atomic int gfxhost__menu_visible;
_Thread_local int gfxhost__menu_pad_depth;   // (text.h)
_Atomic int gfxhost__present_want = -1;
int gfxhost__sv_owned(void);   // (settings_video.c: the port fetched the settings lists)
_Atomic unsigned gfxhost__present_offered;
_Atomic int gfxhost__present_cur = -1;
_Atomic unsigned gfxhost__present_bad;

static Page port_pages[MAX_PORT_PAGES], lib_pages[N_LIB_PAGES];
static uint32_t n_port;
static bool lib_built;
static Row *lib_row[N_ITEMS];
static GfxhostHdrCalState cal;          // the HDR calibration screen (hdr_cal.h; screen 0: not up)
static GfxhostMenuRow binding[N_ITEMS];
static bool bound[N_ITEMS];
static char **bind_names[N_ITEMS];
static int32_t *bind_vals[N_ITEMS];
static int32_t lib_val[N_ITEMS];        // the unbound library rows' values
#define GPU_MAX 8                       // devices the GPU row lists
static char gpu_saved[256];             // the port's saved choice (gfxhost_menu_gpu_saved; "" none)
static char gpu_full[GPU_MAX][256];     // the devices' names (gfxhost__menu_gpu_devices)
static int gpu_n = -1;                  // their count (-1: no device made yet)
static bool gpu_locked;                 // NXGLUE_GPU set: the row shows its choice, locked

static int enabled = -1;
static bool is_open, latch, pending, peek;
static bool confirm_armed;              // r66: a CONFIRM row (or Restore defaults) at the cursor took its first A
static uint64_t confirm_until, feed_t;  // until when the second A counts; the current feed's time
static int level = 1, cur2, page_sel;   // v2: no page list. level 1: the tab page_sel (an index into the shown pages);
                                       // 2: that page's Advanced sub-list. Each tab keeps its own cursor (tab_cur)
static int32_t pend;
static uint32_t prev_buttons, prev_nav, rep_bit;
static uint64_t rep_t;
static int sh;                          // Start hold: 0 idle, 1 down and deciding, 2 spent (opened the menu)
static uint64_t sh_t0, tap_until;
static MenuText text;
static MenuView view, view_b;           // the view as last built (text_mu) and the builder's scratch (mu)
_Atomic int gfxhost__menu_size = -1;

// ---- copies
static char *dup_s(const char *s) { return s ? strdup(s) : NULL; }
static void copy_choices(const GfxhostMenuRow *src, char ***names, int32_t **vals) {
    *names = NULL, *vals = NULL;
    if (!src->choices || !src->choice_count) return;
    *names = calloc(src->choice_count, sizeof **names);
    *vals = calloc(src->choice_count, sizeof **vals);
    for (uint32_t i = 0; i < src->choice_count; i++) {
        (*names)[i] = dup_s(src->choices[i] ? src->choices[i] : "?");
        (*vals)[i] = src->choice_values ? src->choice_values[i] : (int32_t)i;
    }
}
static void row_from(Row *w, const GfxhostMenuRow *src, uint32_t item) {
    memset(w, 0, sizeof *w);
    w->r = *src;
    w->r.size = sizeof w->r;
    w->label = dup_s(src->label ? src->label : "");
    w->r.label = w->label;
    copy_choices(src, &w->names, &w->vals);
    w->r.choices = (const char *const *)w->names;
    w->r.choice_values = w->vals;
    w->r.unit = dup_s(src->unit);
    w->item = item;
}
static void row_free(Row *w) {
    free(w->label);
    for (uint32_t i = 0; w->names && i < w->r.choice_count; i++) free(w->names[i]);
    free(w->names), free(w->vals), free((char *)w->r.unit);
    memset(w, 0, sizeof *w);
}

// ---- present modes (the Vsync row; vulkan/device.c makes the swapchain)
int gfxhost__present_parse(const char *s) {
    if (!s || !*s) return -1;
    static const struct { const char *n; int m; } names[] = {
        {"immediate", 0}, {"off", 0}, {"mailbox", 1}, {"fast", 1}, {"fifo", 2}, {"on", 2},
        {"fifo_relaxed", 3}, {"fifo-relaxed", 3}, {"relaxed", 3}, {"adaptive", 3}, {"auto", 4}};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcmp(s, names[i].n)) return names[i].m;
    if (s[0] >= '0' && s[0] <= '4' && !s[1]) return s[0] - '0';
    return -1;
}
int gfxhost__present_resolve(int want, unsigned offered, unsigned bad) {
    if (!offered) offered = 1u << 2;   // (FIFO is always offered)
    if (want >= 0 && want <= 3 && ((offered >> want) & 1u)) return want;
    static const int order[] = {1, 3, 2};   // MAILBOX, FIFO_RELAXED, FIFO
    for (int i = 0; i < 3; i++) if (((offered & ~bad) >> order[i]) & 1u) return order[i];
    if ((offered >> 1) & 1u) return 1;
    if ((offered >> 0) & 1u) return 0;
    return 2;
}
const char *gfxhost__present_name(int m) {
    static const char *const n[] = {"immediate", "mailbox", "fifo", "fifo_relaxed", "auto"};
    return m >= 0 && m < 5 ? n[m] : "?";
}
const char *gfxhost__present_menu_name(int m) {
    static const char *const n[] = {"Off", "Fast", "On", "Adaptive", "Auto"};
    return m >= 0 && m < 5 ? n[m] : "?";
}
static bool present_offered(int32_t m) {  // (nothing known yet, before the first swapchain: every mode; Auto always)
    unsigned o = gfxhost__present_offered;
    if (m == GFXHOST_VSYNC_AUTO) return true;
    return !o || (m >= 0 && m < 32 && (o >> m) & 1u);
}

// ---- values
// The Text size row (v2 3.1 Menu size; menu redesign stage 1): NXGLUE_MENU_SIZE (auto / default, large, small, xlarge
// or 0..3) until the row or the [video] list sets it
int gfxhost__menu_size_now(void) {
    int z = gfxhost__menu_size;
    if (z >= 0 && z <= MENU_SIZE_XLARGE) return z;
    const char *e = gfxhost__getenv("NXGLUE_MENU_SIZE");
    z = !e || !*e || !strcmp(e, "auto") || !strcmp(e, "default") || !strcmp(e, "0") ? MENU_SIZE_AUTO : !strcmp(e, "large") || !strcmp(e, "1") ? MENU_SIZE_LARGE
      : !strcmp(e, "small") || !strcmp(e, "2") ? MENU_SIZE_SMALL : !strcmp(e, "xlarge") || !strcmp(e, "3") ? MENU_SIZE_XLARGE : MENU_SIZE_AUTO;
    gfxhost__menu_size = z;
    return z;
}
// The Menu theme row (owner 11-28): NXGLUE_MENU_THEME (pixel, aaa or 0..1) until the [video] list's menu_theme sets it
_Atomic int gfxhost__menu_theme = -1;
int gfxhost__menu_theme_now(void) {
    int t = gfxhost__menu_theme;
    if (t == MENU_THEME_PIXEL || t == MENU_THEME_AAA) return t;
    const char *e = gfxhost__getenv("NXGLUE_MENU_THEME");
    t = e && (!strcmp(e, "aaa") || !strcmp(e, "1")) ? MENU_THEME_AAA : MENU_THEME_PIXEL;
    gfxhost__menu_theme = t;
    return t;
}
static int32_t lib_get(uint32_t item) {
    if (item == GFXHOST_MENU_ITEM_HUD) {
        if (gfxhost__hud_mode < 0) {  // (not drawn yet: what the first present will read)
            int m = gfxhost__hud_parse(gfxhost__getenv("NXGLUE_HUD"));
            return m > 0 ? m : 0;
        }
        return gfxhost__hud_mode;
    }
    if (item == ITEM_HUD_SIZE) {
        if (gfxhost__hud_size < 0) {
            int z = gfxhost__hud_size_parse(gfxhost__getenv("NXGLUE_HUD_SIZE"));
            return z > 0 ? z : 0;
        }
        return gfxhost__hud_size;
    }
    if (item == ITEM_HUD_CORNER) {
        if (gfxhost__hud_corner < 0) {
            int c = gfxhost__hud_corner_parse(gfxhost__getenv("NXGLUE_HUD_CORNER"));
            return c > 0 ? c : 0;
        }
        return gfxhost__hud_corner;
    }
    if (item == ITEM_MENU_SIZE) return gfxhost__menu_size_now();
    return item < N_ITEMS ? lib_val[item] : 0;
}
static void lib_set(uint32_t item, int32_t v) {
    if (item == GFXHOST_MENU_ITEM_HUD) gfxhost__hud_mode = v;  // (live: the next present draws it, or stops)
    else if (item == ITEM_HUD_SIZE) gfxhost__hud_size = v;     // (live)
    else if (item == ITEM_HUD_CORNER) gfxhost__hud_corner = v; // (live)
    else if (item == ITEM_MENU_SIZE) gfxhost__menu_size = v;    // (live: the next build and draw)
    else if (item < N_ITEMS) lib_val[item] = v;
}
static int32_t row_get(const Row *w) {
    if (w->r.value) return *w->r.value;
    if (w->r.get) return w->r.get(w->r.ctx, w->r.id);
    return w->item ? lib_get(w->item) : 0;
}
static void row_set(Row *w, int32_t v) {
    if (w->r.value) *w->r.value = v;
    else if (w->r.set) w->r.set(w->r.ctx, w->r.id, v);
    else if (w->item) lib_set(w->item, v);
}
static bool row_shown(const Row *w);

static int choice_index(const Row *w, int32_t v) {
    for (uint32_t i = 0; i < w->r.choice_count; i++) if (w->vals[i] == v) return (int)i;
    return -1;
}
// Resolution (the Display page's row, CONTRACTS §1.29): every choice shows the scene lines it gives now (E), "Console
// (900p)", "Match display (1440p)", "2160p -> 1080p (memory)"; Dynamic and everything before the first present (no
// window size yet) keep their plain names.
static void res_lines_text(int32_t v, const char *base, char *out, size_t n) { gfxhost__res_label(v, base, out, (int)n); }
// a v0.2.x value a port's bound row may still hold (1..8 = N x 1080 lines): its choice now (4320p at most)
static int32_t res_norm(int32_t v) { return v >= 1 && v <= 8 ? GFXHOST_RES_LINES_BASE + (v > 4 ? 4 : v) * 1080 : v; }
static void value_text(const Row *w, int32_t v, char *out, size_t n) {
    switch (w->r.type) {
    case GFXHOST_MENU_TOGGLE:
        snprintf(out, n, "%s", gfxhost__tr(w->names && w->r.choice_count >= 2 ? w->names[v != 0] : v ? "On" : "Off"));
        break;
    case GFXHOST_MENU_CHOICE: {
        if (w->item == GFXHOST_MENU_ITEM_RES_MODE) v = res_norm(v);
        int i = choice_index(w, v);
        int cur = gfxhost__present_cur;
        if (w->item == GFXHOST_MENU_ITEM_VSYNC && v == GFXHOST_VSYNC_AUTO && cur >= 0 && cur < 4)
            gfxhost__trf(out, n, "Auto (%1$s)", (GfxhostArg[]){TR_S(gfxhost__tr(gfxhost__present_menu_name(cur)))}, 1);   // (what Auto picked)
        else if (i >= 0 && w->item == GFXHOST_MENU_ITEM_RES_MODE) res_lines_text(v, gfxhost__tr(w->names[i]), out, n);
        else if (i >= 0) snprintf(out, n, "%s", w->item == GFXHOST_MENU_ITEM_GPU && i > 0 ? w->names[i] : gfxhost__tr(w->names[i]));   // (GPU: device names as the driver gives them)
        else snprintf(out, n, "%d", (int)v);
        break;
    }
    case GFXHOST_MENU_RANGE: snprintf(out, n, "%d%s", (int)v, w->r.unit ? w->r.unit : ""); break;
    default: out[0] = 0;
    }
}
static void short_text(const char *key, char *out, size_t n) {   // (a value's short form, step 8: "" when the language has none)
    const char *s = gfxhost__tr_short(key);
    snprintf(out, n, "%s", s ? s : "");
}
// the short form of value_text's text, for the plain words only (composed texts and device names have none)
static void value_short(const Row *w, int32_t v, char *out, size_t n) {
    out[0] = 0;
    if (w->r.type == GFXHOST_MENU_TOGGLE) short_text(w->names && w->r.choice_count >= 2 ? w->names[v != 0] : v ? "On" : "Off", out, n);
    if (w->r.type != GFXHOST_MENU_CHOICE || w->item == GFXHOST_MENU_ITEM_RES_MODE || w->item == GFXHOST_MENU_ITEM_GPU) return;
    if (w->item == GFXHOST_MENU_ITEM_VSYNC && v == GFXHOST_VSYNC_AUTO) return;
    int i = choice_index(w, v);
    if (i >= 0) short_text(w->names[i], out, n);
}
static int32_t step_value(const Row *w, int32_t v, int dir) {
    switch (w->r.type) {
    case GFXHOST_MENU_TOGGLE: return v ? 0 : 1;
    case GFXHOST_MENU_CHOICE: {
        if (w->item == GFXHOST_MENU_ITEM_RES_MODE) v = res_norm(v);
        int n = (int)w->r.choice_count, i = choice_index(w, v);
        i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
        // Vsync: past the modes this surface does not offer (the current value stays if it is the only one)
        for (int k = 0; w->item == GFXHOST_MENU_ITEM_VSYNC && k < n && !present_offered(w->vals[i]); k++) i = (i + dir + n) % n;
        for (int k = 0; w->item == GFXHOST_MENU_ITEM_RES_MODE && k < n && !gfxhost__res_offered(w->vals[i], v); k++) i = (i + dir + n) % n;
        if (w->item == GFXHOST_MENU_ITEM_VSYNC && !present_offered(w->vals[i])) return v;
        return w->vals[i];
    }
    case GFXHOST_MENU_RANGE: {
        int64_t s = w->r.step > 0 ? w->r.step : 1, x = (int64_t)v + dir * s;
        return (int32_t)(x < w->r.min ? w->r.min : x > w->r.max ? w->r.max : x);
    }
    default: return v;
    }
}

// ---- the library's pages
// (the Resolution row's choices: the [video] resolution item's, settings.tsv; res_from_list at the first build)
#define RES_MAX_CHOICES 16
static const char *res_names[RES_MAX_CHOICES];
static int32_t res_vals[RES_MAX_CHOICES];
static uint32_t res_from_list(void) {
    uint32_t lc = 0, n = 0;
    const SetdescList *l = gfxhost_settings_static(&lc);
    for (uint32_t i = 0; l && i < l->count; i++) {
        const SetdescItem *it = (const SetdescItem *)((const char *)l->items + (size_t)i * l->item_stride);
        if (!it->key || strcmp(it->key, "resolution")) continue;
        for (uint32_t k = 0; k < it->choice_count && n < RES_MAX_CHOICES; k++)
            res_names[n] = it->choices[k].label, res_vals[n] = it->choices[k].value, n++;
    }
    return n;
}
static const char *const ups_names[] = {"Bilinear", "FSR 1", "GSR 1"};
static const int32_t ups_vals[] = {0, 2, 3};                         // (GFXHOST_UPSCALE_FSR1, _GSR1)
// (r40: 0 both is the library's standard, L3 + R3 and the Start hold; 4 is the same chords by name; 6 all = r38's both)
static const char *const combo_names[] = {"Standard", "Back + Start", "L3 + R3", "Hold Start", "L3 + R3, Hold Start", "All three"};
static const int32_t combo_vals[] = {GFXHOST_MENU_COMBO_BOTH, GFXHOST_MENU_COMBO_BACK_START, GFXHOST_MENU_COMBO_L3_R3,
                                     GFXHOST_MENU_COMBO_START_HOLD, GFXHOST_MENU_COMBO_L3R3_HOLD, GFXHOST_MENU_COMBO_ALL};
static const char *const hud_names[] = {"Off", "FPS", "Frame time", "Full"};
static const char *const hud_size_names[] = {"Small", "Medium", "Large"};
static const char *const hud_corner_names[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
static const char *const menu_size_names[] = {"Small", "Default", "Large", "Extra large"};   // (the Text size row, in step order)
static const int32_t menu_size_vals[] = {MENU_SIZE_SMALL, MENU_SIZE_AUTO, MENU_SIZE_LARGE, MENU_SIZE_XLARGE};
static const char *const vsync_names[] = {"Auto", "On", "Adaptive", "Fast", "Off"};
static const int32_t vsync_vals[] = {GFXHOST_VSYNC_AUTO, GFXHOST_VSYNC_ON, GFXHOST_VSYNC_ADAPTIVE, GFXHOST_VSYNC_FAST,
                                     GFXHOST_VSYNC_OFF};
static bool vsync_env;                  // NXGLUE_PRESENT is set: the environment wins, the row is locked

int gfxhost__menu_parse_combo(const char *s) {   // (menu.h; t_core_menu)
    if (!s || !*s) return GFXHOST_MENU_COMBO_L3R3_HOLD;   // (owner 11-21: the default is named l3_r3_hold; same chords as both)
    static const char *const ini[] = {"both", "back_start", "l3_r3", "start_hold", "l3_r3_hold", "external", "all"};
    for (int i = 0; i < 7; i++) if (!strcmp(s, ini[i])) return i;
    if (s[0] >= '0' && s[0] <= '6' && !s[1]) return s[0] - '0';
    LOG("[menu] GFXHOST_MENU_COMBO=%s is not both, back_start, l3_r3, start_hold, l3_r3_hold, all or external: l3_r3_hold\n", s);
    return GFXHOST_MENU_COMBO_L3R3_HOLD;
}
// Which detectors a combo value turns on (r40). Values outside 0..6 act as both.
void gfxhost__menu_combo_chords(int combo, bool *back_start, bool *l3_r3, bool *start_hold) {
    if (combo < 0 || combo > GFXHOST_MENU_COMBO_ALL) combo = GFXHOST_MENU_COMBO_BOTH;
    bool ext = combo == GFXHOST_MENU_COMBO_EXTERNAL, all = combo == GFXHOST_MENU_COMBO_ALL;
    bool std = combo == GFXHOST_MENU_COMBO_BOTH || combo == GFXHOST_MENU_COMBO_L3R3_HOLD;
    *back_start = !ext && (all || combo == GFXHOST_MENU_COMBO_BACK_START);
    *l3_r3 = !ext && (all || std || combo == GFXHOST_MENU_COMBO_L3_R3);
    *start_hold = !ext && (all || std || combo == GFXHOST_MENU_COMBO_START_HOLD);
}
static int setting_int(const char *s, int def, int lo, int hi) {
    // (the value of a setting: its name stays literal at the call, for make settings-check)
    if (!s || !*s) return def;
    int v = atoi(s);
    return v < lo ? lo : v > hi ? hi : v;
}

static void apply_binding(uint32_t item) {
    Row *w = lib_row[item];
    if (!w || !bound[item]) return;
    const GfxhostMenuRow *b = &binding[item];
    uint32_t keep = w->r.flags & ~GFXHOST_MENU_HIDDEN;
    w->r.value = b->value, w->r.get = b->get, w->r.set = b->set, w->r.apply = b->apply, w->r.ctx = b->ctx, w->r.id = b->id;
    w->r.flags = keep | b->flags;
    if (item == GFXHOST_MENU_ITEM_GPU && gpu_n < 2) w->r.flags |= GFXHOST_MENU_HIDDEN;  // (one device, or none known yet)
    if (item == GFXHOST_MENU_ITEM_GPU && gpu_locked) w->r.flags |= GFXHOST_MENU_READONLY;
    if (bind_names[item] && item != GFXHOST_MENU_ITEM_GPU) {  // (the GPU row's names are the devices')
        for (uint32_t i = 0; w->names && i < w->r.choice_count; i++) free(w->names[i]);
        free(w->names), free(w->vals);
        uint32_t n = b->choice_count;
        w->names = calloc(n, sizeof *w->names), w->vals = calloc(n, sizeof *w->vals);
        for (uint32_t i = 0; i < n; i++) w->names[i] = strdup(bind_names[item][i]), w->vals[i] = bind_vals[item][i];
        w->r.choice_count = n;
        w->r.choices = (const char *const *)w->names, w->r.choice_values = w->vals;
    }
}

static void lib_add(Page *p, uint32_t item, uint32_t type, uint32_t flags, const char *label, const char *const *names,
                    const int32_t *vals, uint32_t nnames, int32_t lo, int32_t hi, int32_t step, const char *unit) {
    GfxhostMenuRow r = {.size = sizeof r, .type = type, .flags = flags, .id = (int32_t)item, .label = label, .choices = names,
                        .choice_values = vals, .choice_count = nnames, .min = lo, .max = hi, .step = step, .unit = unit};
    Row *w = &p->rows[p->n++];
    row_from(w, &r, item);
    lib_row[item] = w;
}

static void lib_init(void) {
    if (lib_built) return;
    lib_built = true;
    const char *e = gfxhost__getenv("GFXHOST_MENU");
    enabled = !(e && (!strcmp(e, "0") || !strcmp(e, "off")));
    if (!enabled) LOG("[menu] GFXHOST_MENU=%s: the in-game menu is off\n", e);
    lib_val[GFXHOST_MENU_ITEM_MENU_COMBO] = gfxhost__menu_parse_combo(gfxhost__getenv("GFXHOST_MENU_COMBO"));
    lib_val[GFXHOST_MENU_ITEM_MENU_HOLD_MS] = setting_int(gfxhost__getenv("NXGLUE_DEBUG_TUNE:menu_hold_ms"), 800, 200, 5000);
    lib_val[GFXHOST_MENU_ITEM_STICK_DEADZONE] = 0;   // (r40: input-host's stick_deadzone owns it; lib-rename F6 deleted the gfx-host row)
    int pm = gfxhost__present_parse(gfxhost__getenv("NXGLUE_PRESENT"));
    vsync_env = pm >= 0;
    lib_val[GFXHOST_MENU_ITEM_VSYNC] = vsync_env ? pm : GFXHOST_VSYNC_AUTO;
    Page *p = &lib_pages[0];
    p->title = strdup("Display");
    uint32_t nres = res_from_list();
    lib_add(p, GFXHOST_MENU_ITEM_RES_MODE, GFXHOST_MENU_CHOICE, GFXHOST_MENU_HIDDEN, "Resolution", (const char *const *)res_names, res_vals,
            nres, 0, 0, 0, NULL);
    lib_add(p, GFXHOST_MENU_ITEM_UPSCALER, GFXHOST_MENU_CHOICE, GFXHOST_MENU_HIDDEN, "Upscaler", ups_names, ups_vals, 3, 0, 0, 0, NULL);
    lib_add(p, GFXHOST_MENU_ITEM_VSYNC, GFXHOST_MENU_CHOICE, vsync_env ? GFXHOST_MENU_READONLY : 0, "Vsync", vsync_names, vsync_vals, 5,
            0, 0, 0, NULL);
    static const char *const gpu_auto[] = {"Auto"};  // (the devices are added by gfxhost__menu_gpu_devices)
    lib_add(p, GFXHOST_MENU_ITEM_GPU, GFXHOST_MENU_CHOICE, GFXHOST_MENU_HIDDEN | GFXHOST_MENU_RESTART, "GPU",
            gpu_auto, NULL, 1, 0, 0, 0, NULL);
    // the Text size row (was Menu size; live; the [video] list's menu_size replaces it for a port on the list, as the rows
    // above; shown on Accessibility)
    lib_add(p, ITEM_MENU_SIZE, GFXHOST_MENU_CHOICE, 0, "Text size", menu_size_names, menu_size_vals, 4, 0, 0, 0, NULL);
    // HDR stage 2: the calibration screen's entry (under the HDR rows; row_shown hides it while the output is SDR)
    lib_add(p, ITEM_HDR_CAL, GFXHOST_MENU_ACTION, 0, "Calibrate HDR...", NULL, NULL, 0, 0, 0, 0, NULL);
    p = &lib_pages[1];
    p->title = strdup("Performance");
    lib_add(p, GFXHOST_MENU_ITEM_GAME_DRS, GFXHOST_MENU_TOGGLE, GFXHOST_MENU_HIDDEN | GFXHOST_MENU_RESTART,
            "Game's dynamic resolution", NULL, NULL, 0, 0, 0, 0, NULL);
    p = &lib_pages[2];
    p->title = strdup("Controls");
    lib_add(p, GFXHOST_MENU_ITEM_MENU_COMBO, GFXHOST_MENU_CHOICE, 0, "Menu button", combo_names, combo_vals, 6, 0, 0, 0, NULL);
    lib_add(p, GFXHOST_MENU_ITEM_MENU_HOLD_MS, GFXHOST_MENU_RANGE, 0, "Start hold time", NULL, NULL, 0, 200, 5000, 100, " ms");
    // (r40: hidden unless bound: the port's binding onto input-host's value)
    lib_add(p, GFXHOST_MENU_ITEM_STICK_DEADZONE, GFXHOST_MENU_RANGE, GFXHOST_MENU_HIDDEN, "Stick deadzone", NULL, NULL,
            0, 0, 40, 5, "%");
    p = &lib_pages[3];
    p->title = strdup("Debug");
    lib_add(p, GFXHOST_MENU_ITEM_HUD, GFXHOST_MENU_CHOICE, 0, "Performance overlay (HUD)", hud_names, NULL, 4, 0, 0, 0, NULL);
    lib_add(p, ITEM_HUD_SIZE, GFXHOST_MENU_CHOICE, 0, "Overlay size", hud_size_names, NULL, 3, 0, 0, 0, NULL);
    lib_add(p, ITEM_HUD_CORNER, GFXHOST_MENU_CHOICE, 0, "HUD corner", hud_corner_names, NULL, 4, 0, 0, 0, NULL);
    // v2 (q5): no top list; "Quit game" (confirm: A twice) is the last row of the System page
    p = &lib_pages[4];
    p->title = strdup("System");
    lib_add(p, GFXHOST_MENU_ITEM_QUIT, GFXHOST_MENU_ACTION, GFXHOST_MENU_CONFIRM, "Quit game", NULL, NULL, 0, 0, 0, 0, NULL);
    for (uint32_t i = 1; i < N_ITEMS; i++) apply_binding(i);
    // the environment shows (locked) over a bound value; else the row's value is the swapchain's wish
    Row *vs = lib_row[GFXHOST_MENU_ITEM_VSYNC];
    if (vsync_env) vs->r.value = NULL, vs->r.get = NULL, vs->r.set = NULL, vs->r.flags |= GFXHOST_MENU_READONLY;
    else if (!gfxhost__sv_owned()) gfxhost__present_want = row_get(vs);   // (a port on the [video] list: its stored
    // present_mode is already the wish, set before the first pad feed; the legacy row must not reset it to Auto)
}

// ---- settings lists (gfxhost_menu_add_settings / gfxhost_menu_set_pages, HOST_ABI 12, CONTRACTS §1.20): rows made
// from SetdescList items, read through the list's callbacks at every draw (values, state, dynamic choices), so a list
// that changes while the menu is up shows the change at the next feed
typedef struct { char id[32], title[48]; uint32_t max_aud, adv_aud, flags; bool listed; } SPage;   // flags: GFXHOST_MENU_PAGE_*
static const SetdescList *slists[MAX_LISTS];
typedef struct { int32_t def; char *text; } Snap;   // r66: an item's default, copied when its list was added
static Snap *snaps[MAX_LISTS];                     // (per list, by item index; text: DYNENUM def_text)
static int restore_sp = -1;                        // the tab (T_*) whose Restore defaults ran last (its lines shown)
static char restore_msg[2][128];
static uint32_t n_slists;
static SPage spages[MAX_SPAGES];
static uint32_t n_spages;
static bool video_by_list;  // the library's own [video] list is on the menu: its legacy Display / Debug rows step aside

// a legacy row, a settings item, the tab's "Advanced >" entry, r66 "Restore defaults", a section header (stage 1)
// V_INFO: a read-only line of the Display tab's Now block (order = its index in now_info)
enum { V_ROW, V_ITEM, V_ADV, V_RESTORE, V_HDR, V_INFO };
// sec: the row's section title (an item's section id, or the title of the page it came from when the tab is not that
// page's own; NULL none); src, order: its sort keys (the page it came from, its order there)
typedef struct { int kind; Row *w; const SetdescList *l; const SetdescItem *it; const char *sec; int src, order; } VRow;
// The tabs (menu redesign stage 1, owner 11-28 q1): fixed, in this order; a tab with no shown row has none. Every page
// id lands on one: the standard ids on their own, the old ones re-homed (performance -> Graphics, system -> About,
// debug -> About's Debug section, cheats / mods -> Gameplay sections), a page id the library does not know becomes a
// section of Gameplay titled with the page's title, so a port that was not changed still shows every row.
enum { T_DISPLAY, T_GRAPHICS, T_AUDIO, T_CONTROLS, T_GAMEPLAY, T_ACCESS, T_ABOUT, N_TABS };
static const char *const tab_title[N_TABS] = {"Display", "Graphics", "Audio", "Controls", "Gameplay", "Accessibility", "About"};
typedef struct { int tab; } TopEnt;            // a shown tab (T_*)
#define MAX_TOP N_TABS

static bool lib_video_item(uint32_t item) {  // (the [video] list's items in their legacy form)
    return item == GFXHOST_MENU_ITEM_RES_MODE || item == GFXHOST_MENU_ITEM_UPSCALER || item == GFXHOST_MENU_ITEM_VSYNC ||
           item == GFXHOST_MENU_ITEM_GPU || item == GFXHOST_MENU_ITEM_HUD || item == ITEM_HUD_SIZE || item == ITEM_HUD_CORNER ||
           item == ITEM_MENU_SIZE;
}
static bool combo_external(void) {
    Row *w = lib_row[GFXHOST_MENU_ITEM_MENU_COMBO];
    return w && row_get(w) == GFXHOST_MENU_COMBO_EXTERNAL;
}
static bool row_shown(const Row *w) {
    if (w->r.flags & GFXHOST_MENU_HIDDEN) return false;
    if (video_by_list && w->item && lib_video_item(w->item)) return false;
    if (w->item == GFXHOST_MENU_ITEM_RES_MODE && gfxhost__ext_enabled()) return false;   // (HOST_ABI 44: as ext_hidden)
    if (w->item == ITEM_HDR_CAL && atomic_load_explicit(&gfxhost__hdr_out_kind, memory_order_relaxed) == GFXHOST_HDR_OUT_SDR)
        return false;   // (the calibration screen needs a HDR swapchain: hidden on SDR, every board included)
    if ((w->item == GFXHOST_MENU_ITEM_MENU_COMBO || w->item == GFXHOST_MENU_ITEM_MENU_HOLD_MS ||
         w->item == GFXHOST_MENU_ITEM_STICK_DEADZONE) && combo_external())
        return false;   // (COMBO_EXTERNAL: the port's controller layer owns the chord, the hold and the deadzone)
    return true;
}

static void item_state(const VRow *v, SetdescState *s) {
    memset(s, 0, sizeof *s);
    s->size = sizeof *s, s->available = 1;
    if (v->l->state(v->l->ctx, v->it->id, s) != SETDESC_OK) memset(s, 0, sizeof *s), s->available = 1;
}
// the temporal upscaler's row (temporal.h, owner 11-29 mvs3-asr-menu)
static bool item_is_temporal(const VRow *v) {
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "upscaler_temporal");
}
// ... holding a value whose cell in the availability table (temporal.h, F3) is UNAVAILABLE on this GPU (Arm ASR Quality /
// Balanced on Mali / Adreno, every Arm ASR value on other non-desktop GPUs; FSR 3.1 without the device fact fsr3_desktop):
// shown as "Unavailable on this GPU", the reason in the help text; the row still changes (the offered values and off; the
// choices not offered are skipped). A HIDDEN value (Arm ASR Performance / Ultra on Mali / Adreno: ini only) is skipped
// too, but when it is saved (set from the ini) the row shows it by its name: it is in effect.
// ... and the render-size row next to it (upscaler_temporal_ratio)
// the 3D rows the output-mode filter applies to (stereo_out.c): 1 the 3D mode, 2 the output size; 0 neither
bool gfxhost__stereo_value_offered(bool format, int32_t v);
int gfxhost__stereo_value_hint(bool format, int32_t v);
static int item_stereo(const VRow *v) {
    if (!v->l->owner || strcmp(v->l->owner, "gfxhost") || !v->it->key) return 0;
    return !strcmp(v->it->key, "stereo") ? 1 : !strcmp(v->it->key, "stereo_format") ? 2 : 0;
}
static bool item_is_temporal_ratio(const VRow *v) {
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "upscaler_temporal_ratio");
}
// the label of an enum row's choice value x (in the active language), NULL: none
static const char *item_choice_label(const VRow *v, int32_t x) {
    for (uint32_t k = 0; v->it->choices && k < v->it->choice_count; k++)
        if (v->it->choices[k].value == x) return gfxhost__tr(v->it->choices[k].label);
    return NULL;
}
static bool item_unavail_v(const VRow *v, int32_t val) {
    return item_is_temporal(v) && gfxhost__temporal_value_avail(val, NULL) == GFXHOST__AVAIL_UNAVAILABLE;
}
// a STRING item the player types (SETDESC_F_TEXT_EDIT, 12-06 Player name): A opens the on-screen keyboard (text.c)
static bool item_text_edit(const SetdescList *l, const SetdescItem *it) {
    return it->type == SETDESC_STRING && (it->flags & SETDESC_F_TEXT_EDIT) && l->set_text;
}
static bool item_fixed(const VRow *v, const SetdescState *s) {
    uint32_t t = v->it->type;
    return s->locked || (t == SETDESC_STRING && !item_text_edit(v->l, v->it)) || t < SETDESC_BOOL || t > SETDESC_TYPE_LAST_V1;
}
static bool item_is_vsync(const VRow *v) {
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "present_mode");
}
static bool item_is_lang(const VRow *v) {   // (UI i18n M1 step 7: the names are shown in their own language)
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "menu_language");
}
static bool item_is_res(const VRow *v) {
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "resolution");
}
static bool item_is_adaptive(const VRow *v) {   // (Adaptive performance: "Favor frame rate (scale only)", adaptive.c)
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "adaptive");
}
static bool item_is_fps(const VRow *v) {   // (Frame rate: "Auto (72 of 144 Hz)", "Native (30)", fps_target.c)
    return v->l->owner && !strcmp(v->l->owner, "gfxhost") && v->it->key && !strcmp(v->it->key, "fps_target");
}
static int32_t item_get(const VRow *v) {
    int32_t x = 0;
    if (v->it->type == SETDESC_ACTION || v->it->type == SETDESC_STRING || v->l->get(v->l->ctx, v->it->id, &x) != SETDESC_OK) return 0;
    return x;
}
#define MAX_DYN 16
static uint32_t item_dyn(const VRow *v, SetdescDynChoice *dc) {  // the current choices (at most MAX_DYN)
    uint32_t n = 0;
    if (!v->l->choices || v->l->choices(v->l->ctx, v->it->id, dc, MAX_DYN, &n) != SETDESC_OK) return 0;
    return n < MAX_DYN ? n : MAX_DYN;
}
static void int_text(int32_t x, int32_t scale, char *out, size_t n) {   // the fixed-point form (CONTRACTS §1.20)
    if (scale <= 1) { snprintf(out, n, "%d", (int)x); return; }
    int k = 0;
    for (int32_t s = scale; s > 1; s /= 10) k++;
    int64_t a = x < 0 ? -(int64_t)x : x;
    snprintf(out, n, "%s%lld.%0*lld", x < 0 ? "-" : "", (long long)(a / scale), k, (long long)(a % scale));
}
static void item_value_text(const VRow *v, int32_t x, char *out, size_t n) {
    const SetdescItem *it = v->it;
    out[0] = 0;
    switch (it->type) {
    case SETDESC_BOOL: snprintf(out, n, "%s", gfxhost__tr(x ? "On" : "Off")); return;
    case SETDESC_INT: {
        char num[32];
        int_text(x, it->scale, num, sizeof num);
        snprintf(out, n, "%s%s", num, it->unit ? it->unit : "");
        return;
    }
    case SETDESC_ENUM: {
        int cur = gfxhost__present_cur;
        if (item_is_vsync(v) && x == GFXHOST_VSYNC_AUTO && cur >= 0 && cur < 4) {
            gfxhost__trf(out, n, "Auto (%1$s)", (GfxhostArg[]){TR_S(gfxhost__tr(gfxhost__present_menu_name(cur)))}, 1);
            return;
        }
        // (Auto (SGSR2 Quality): what the temporal upscaler's auto stands for on this GPU, owner 11-30 sgsr2-1129-fu1)
        bool tu_auto = item_is_temporal(v) && x == GFXHOST__TEMPORAL_AUTO, tr_auto = item_is_temporal_ratio(v) && x == GFXHOST__TEMPORAL_RATIO_AUTO;
        if (tu_auto || tr_auto) {
            int cls = gfxhost__temporal_class();
            const char *l = item_choice_label(v, tu_auto ? gfxhost__temporal_resolve_cls(x, cls) : gfxhost__temporal_ratio_resolve_cls(x, cls));
            if (l) { gfxhost__trf(out, n, "Auto (%1$s)", (GfxhostArg[]){TR_S(l)}, 1); return; }
        }
        if (item_is_lang(v)) {   // (Auto (Deutsch): the language the OS locale picks; a code: its own name)
            for (uint32_t k = 0; it->choices && k < it->choice_count; k++)
                if (it->choices[k].value == x) {
                    if (strcmp(it->choices[k].text, "auto")) snprintf(out, n, "%s", gfxhost__i18n_name(it->choices[k].text));
                    else gfxhost__trf(out, n, "Auto (%1$s)", (GfxhostArg[]){TR_S(gfxhost__i18n_name(gfxhost__i18n_detect()))}, 1);
                    return;
                }
        }
        const int sth = item_stereo(v) ? gfxhost__stereo_value_hint(item_stereo(v) == 2, x) : 0;
        const char *stl = sth ? item_choice_label(v, x) : NULL;
        if (stl && sth > 0) { gfxhost__trf(out, n, "%1$s (supported by your display)", (GfxhostArg[]){TR_S(stl)}, 1); return; }
        if (stl) { gfxhost__trf(out, n, "%1$s (set the display's 3D mode by hand)", (GfxhostArg[]){TR_S(stl)}, 1); return; }
        for (uint32_t k = 0; it->choices && k < it->choice_count; k++)
            if (it->choices[k].value == x) {
                const char *cl = gfxhost__tr(it->choices[k].label);   // (the choice's label in the active language)
                if (item_is_res(v)) res_lines_text(x, cl, out, n);
                else if (item_is_fps(v)) gfxhost__fr_label(x, cl, out, n);
                else if (item_is_adaptive(v)) adaptive_label(x, cl, out, n);
                else snprintf(out, n, "%s", cl);
                return;
            }
        if (v->l->owner && !strcmp(v->l->owner, "gfxhost") && it->key && !strcmp(it->key, "quality_preset")) {
            snprintf(out, n, "%s", gfxhost__tr("Custom"));   // (stage 1: a member row differs from every preset)
            return;
        }
        snprintf(out, n, "%d", (int)x);
        return;
    }
    case SETDESC_DYNENUM: {
        SetdescDynChoice dc[MAX_DYN];
        uint32_t nc = item_dyn(v, dc);
        for (uint32_t k = 0; k < nc; k++)
            if (dc[k].value == x) { snprintf(out, n, "%s", dc[k].label); return; }   // (a device name as the OS gives it: not translated)
        snprintf(out, n, "%s", gfxhost__tr("(not here)"));   // (the stored name matches no current choice: a missing device; footer)
        return;
    }
    case SETDESC_ACTION: return;
    default: break;
    }
    char t[SETDESC_DYN_TEXT_SIZE];
    if (v->l->get_text(v->l->ctx, it->id, t, sizeof t) < 0) t[0] = 0;
    snprintf(out, n, "%s", t[0] ? t : "-");
}
// the short form of item_value_text's text: the plain words of a bool or a choice only (step 8)
static void item_value_short(const VRow *v, int32_t x, char *out, size_t n) {
    const SetdescItem *it = v->it;
    out[0] = 0;
    if (it->type == SETDESC_BOOL) { short_text(x ? "On" : "Off", out, n); return; }
    if (it->type != SETDESC_ENUM || item_is_lang(v) || item_is_res(v) || item_is_fps(v) || item_is_adaptive(v)) return;
    if (item_is_vsync(v) && x == GFXHOST_VSYNC_AUTO) return;
    if ((item_is_temporal(v) && x == GFXHOST__TEMPORAL_AUTO) || (item_is_temporal_ratio(v) && x == GFXHOST__TEMPORAL_RATIO_AUTO)) return;
    for (uint32_t k = 0; it->choices && k < it->choice_count; k++)
        if (it->choices[k].value == x) { short_text(it->choices[k].label, out, n); return; }
}
static int32_t item_step(const VRow *v, int32_t x, int dir) {
    const SetdescItem *it = v->it;
    switch (it->type) {
    case SETDESC_BOOL: return x ? 0 : 1;
    case SETDESC_INT: {
        int64_t s = it->step > 0 ? it->step : 1, y = (int64_t)x + dir * s;
        return (int32_t)(y < it->min ? it->min : y > it->max ? it->max : y);
    }
    case SETDESC_ENUM: {
        int n = (int)it->choice_count, i = -1;
        if (!n) return x;
        for (int k = 0; k < n; k++) if (it->choices[k].value == x) i = k;
        i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
        bool vs = item_is_vsync(v);   // (Vsync: past the modes this surface does not offer, as the legacy row)
        for (int k = 0; vs && k < n && !present_offered(it->choices[i].value); k++) i = (i + dir + n) % n;
        if (vs && !present_offered(it->choices[i].value)) return x;
        bool fr = item_is_fps(v);   // (Frame rate: past the fixed rates above the display's refresh)
        for (int k = 0; fr && k < n && !gfxhost__fr_offered(it->choices[i].value); k++) i = (i + dir + n) % n;
        bool tu = item_is_temporal(v);   // (Temporal upscaler: past the choices this GPU does not offer, hidden or unavailable: the F3 table, temporal.h)
        for (int k = 0; tu && k < n && !gfxhost__temporal_value_offered(it->choices[i].value); k++) i = (i + dir + n) % n;
        int st = item_stereo(v);   // (3D mode / size: past the ones a fixed output mode does not offer, stereo_out.c)
        if (st == 1 && x == 0 && dir > 0)   // (3D switched on: the mode the display's EDID lists first, when it lists one)
            for (int k = 0; k < n; k++)
                if (gfxhost__stereo_value_hint(false, it->choices[k].value) > 0 && gfxhost__stereo_value_offered(false, it->choices[k].value))
                    return it->choices[k].value;
        for (int k = 0; st && k < n && !gfxhost__stereo_value_offered(st == 2, it->choices[i].value); k++) i = (i + dir + n) % n;
        if (st && !gfxhost__stereo_value_offered(st == 2, it->choices[i].value)) return x;
        bool rs = item_is_res(v);   // (Resolution: past the choices the device / window do not offer, game_size.c)
        for (int k = 0; rs && k < n && !gfxhost__res_offered(it->choices[i].value, x); k++) i = (i + dir + n) % n;
        return it->choices[i].value;
    }
    case SETDESC_DYNENUM: {
        SetdescDynChoice dc[MAX_DYN];
        int n = (int)item_dyn(v, dc), i = -1;
        if (!n) return x;
        for (int k = 0; k < n; k++) if (dc[k].value == x) i = k;
        i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
        return dc[i].value;
    }
    default: return x;
    }
}

static int spage_find(const char *id) {
    for (uint32_t i = 0; i < n_spages; i++) if (!strcmp(spages[i].id, id)) return (int)i;
    return -1;
}
// ---- the shown pages and rows
static int legacy_rows(Page *p, Row **out) {
    int n = 0;
    for (uint32_t r = 0; r < p->n; r++) if (row_shown(&p->rows[r])) out[n++] = &p->rows[r];
    return n;
}
// The tab of a page id (and the section title the page's rows get there; NULL: none, the tab is the page's own)
static int tab_of_page(const char *id, const char *title, const char **sec) {
    static const struct { const char *id; int tab; const char *sec; } map[] = {
        {"display", T_DISPLAY, NULL}, {"graphics", T_GRAPHICS, NULL}, {"performance", T_GRAPHICS, NULL}, {"audio", T_AUDIO, NULL},
        {"controls", T_CONTROLS, NULL}, {"gameplay", T_GAMEPLAY, NULL}, {"cheats", T_GAMEPLAY, "Cheats"}, {"mods", T_GAMEPLAY, "Mods"},
        {"access", T_ACCESS, NULL}, {"about", T_ABOUT, NULL}, {"system", T_ABOUT, NULL}, {"debug", T_ABOUT, "Debug"}};
    for (size_t i = 0; id && i < sizeof map / sizeof map[0]; i++)
        if (!strcmp(id, map[i].id)) return *sec = map[i].sec, map[i].tab;
    *sec = title;
    return T_GAMEPLAY;
}
// An item's tab: its page's, with the library's own re-homes by key (the Graphics rows are the [video] list's
// resolution and image sections of the display page; the menu's own rows go to Accessibility)
static int item_tab(const SetdescList *l, const SetdescItem *it, const SPage *pg, const char **sec) {
    int t = tab_of_page(pg->id, pg->title, sec);
    const char *k = it->key ? it->key : "", *is = SETDESC_HAS(it, section) && it->section ? it->section : NULL;
    bool lib = l->owner && !strcmp(l->owner, "gfxhost");
    if (lib && (!strcmp(k, "menu_size") || !strcmp(k, "menu_theme") || !strcmp(k, "menu_language"))) t = T_ACCESS, *sec = NULL;
    else if (lib && !strcmp(k, "quality_preset")) t = T_GRAPHICS, *sec = NULL;
    else if (lib && t == T_DISPLAY && is && (!strcmp(is, "resolution") || !strcmp(is, "image"))) t = T_GRAPHICS;
    else if (!strcmp(pg->id, "system") && !strcmp(k, "button_prompts")) t = T_ACCESS, *sec = NULL;
    else if (!strcmp(pg->id, "system") && (!strcmp(k, "game_language") || !strcmp(k, "region"))) t = T_GAMEPLAY, *sec = NULL;
    if (is && *is && !*sec) *sec = is;   // (the item's own section, unless its page already names one: Debug, Cheats, a port page)
    return t;
}
// the library pages' tabs (a legacy library row; the Text size row goes to Accessibility)
static const char *const lib_page_id[N_LIB_PAGES] = {"display", "performance", "controls", "debug", "system"};
static int lib_row_tab(int page, const Row *w, const char **sec) {
    if (w->item == ITEM_MENU_SIZE) return *sec = NULL, T_ACCESS;
    if (w->item == ITEM_HDR_CAL) return *sec = "screen", T_DISPLAY;   // (the HDR rows' section, after them)
    return tab_of_page(lib_page_id[page], lib_pages[page].title, sec);
}

// The rows of tab t (lv 1) or its Advanced list (lv 2): the settings items of every page on the tab (audience as
// their page says), the port's legacy pages (Gameplay) and the library's legacy rows; grouped by section (the groups
// by the page they came from, then the lowest order in them), then by order; a header before each titled group.
// *has_adv: the tab has Advanced rows; *restore: a page on it asked for Restore defaults (GFXHOST_MENU_PAGE_RESTORE).
// (HOST_ABI 44, CONTRACTS §1.47) the library's [video] rows that do nothing for an outside renderer's frames (the
// translator's render scale, the game render size, NVN samplers, shadow targets, NVN passes, BC textures, the temporal
// upscalers): not shown once a port enabled one (gfxhost_vk_external_enable). Their ini values stay.
static bool ext_hidden(const SetdescList *l, const SetdescItem *it) {
    static const char *const keys[] = {"resolution", "render_skip", "scene_drop", "shadow_scale", "aniso", "lod_bias",
                                       "bc_decode", "upscaler_temporal", "upscaler_temporal_ratio",
                                       "upscaler_temporal_migrated"};
    if (!gfxhost__ext_enabled() || !l->owner || strcmp(l->owner, "gfxhost") || !it->key) return false;
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) if (!strcmp(it->key, keys[i])) return true;
    return false;
}
static int tab_collect(int t, bool adv, VRow *out, int cap, bool *has_adv, bool *restore, Row **quit) {
    int n = 0;
    *has_adv = false, *restore = false;
    if (quit) *quit = NULL;
    for (uint32_t sp = 0; sp < n_spages; sp++) {
        const SPage *pg = &spages[sp];
        for (uint32_t li = 0; li < n_slists; li++) {
            const SetdescList *l = slists[li];
            for (uint32_t i = 0; i < l->count; i++) {
                const SetdescItem *it = SETDESC_ITEM_AT(l, i);
                const char *sec = NULL;
                if (!it->page || strcmp(it->page, pg->id) || item_tab(l, it, pg, &sec) != t) continue;
                VRow v = {.kind = V_ITEM, .l = l, .it = it, .sec = sec, .src = (int)sp, .order = it->order};
                SetdescState s;
                item_state(&v, &s);
                if (!s.available || ext_hidden(l, it)) continue;
                uint32_t a = it->audience ? it->audience : SETDESC_AUD_PLAYER;
                bool here = a <= pg->max_aud, sub = !here && a <= pg->adv_aud;
                if (sub) *has_adv = true;
                if ((here || sub) && (pg->flags & GFXHOST_MENU_PAGE_RESTORE)) *restore = true;
                if ((adv ? sub : here) && n < cap) out[n++] = v;
            }
        }
    }
    if (!adv) {
        Row *rw[MAX_ROWS];
        if (t == T_GAMEPLAY)
            for (uint32_t i = 0; i < n_port; i++) {
                if (!port_pages[i].title) continue;
                int k = legacy_rows(&port_pages[i], rw);
                for (int r = 0; r < k && n < cap; r++)
                    out[n++] = (VRow){.kind = V_ROW, .w = rw[r], .sec = port_pages[i].title, .src = 100 + (int)i, .order = r};
            }
        for (int pgi = 0; pgi < N_LIB_PAGES; pgi++) {
            if (!lib_pages[pgi].title) continue;
            int k = legacy_rows(&lib_pages[pgi], rw);
            for (int r = 0; r < k; r++) {
                const char *sec = NULL;
                if (lib_row_tab(pgi, rw[r], &sec) != t) continue;
                if (rw[r]->item == GFXHOST_MENU_ITEM_QUIT) { if (quit) *quit = rw[r]; continue; }
                if (n < cap) out[n++] = (VRow){.kind = V_ROW, .w = rw[r], .sec = sec, .src = 200 + pgi, .order = 1000 + r};
            }
        }
    }
    // group: a section's key is (the first page it came from, its lowest order); stable insertion by (group, order)
    int gsrc[MAX_SROWS + 8], gord[MAX_SROWS + 8];
    for (int i = 0; i < n; i++) {
        gsrc[i] = out[i].src, gord[i] = out[i].order;
        for (int j = 0; j < n; j++) {
            bool same = (out[j].sec == NULL) == (out[i].sec == NULL) && (!out[i].sec || !strcmp(out[i].sec, out[j].sec));
            if (!same) continue;
            if (out[j].src < gsrc[i] || (out[j].src == gsrc[i] && out[j].order < gord[i])) gsrc[i] = out[j].src, gord[i] = out[j].order;
        }
    }
    for (int i = 1; i < n; i++) {
        VRow v = out[i];
        int s0 = gsrc[i], o0 = gord[i], k = i;
        while (k > 0 && (gsrc[k - 1] > s0 || (gsrc[k - 1] == s0 && (gord[k - 1] > o0 || (gord[k - 1] == o0 && out[k - 1].src == v.src && out[k - 1].order > v.order))))) {
            out[k] = out[k - 1], gsrc[k] = gsrc[k - 1], gord[k] = gord[k - 1], k--;
        }
        out[k] = v, gsrc[k] = s0, gord[k] = o0;
    }
    return n;
}
static bool tab_shown(int t) {
    VRow tmp[MAX_SROWS + 8];
    bool adv, rs;
    Row *quit;
    return tab_collect(t, false, tmp, MAX_SROWS, &adv, &rs, &quit) || adv || quit;
}
static int top_entries(TopEnt *out) {  // the tabs with a shown row, in the fixed order
    int n = 0;
    for (int t = 0; t < N_TABS; t++) if (tab_shown(t)) out[n++] = (TopEnt){t};
    return n;
}
static const char *top_title(const TopEnt *e) { return gfxhost__tr(tab_title[e->tab]); }   // (in the active language)
// ---- the Display tab's Now block (owner 12-07 HDR playtest): what the game is drawn on right now, read only: the
// output, its mode, the swapchain, the render size, scale and upscaler, the present mode, VRR, and the HDR state with
// its three values and where each came from. Rebuilt at every view from what device.c measured last
// (gfxhost__display_now_get, gfxhost__hdr_now_get); shown once a swapchain was made.
#define NOW_MAX 10
static struct { const char *label; char value[64]; } now_info[NOW_MAX];
static int now_n;
static const char *hdr_src_name(const char *s) {   // (a value's source as the Now block names it)
    if (!s) return gfxhost__tr("default");
    if (!strcmp(s, "edid")) return "EDID";
    if (!strcmp(s, "cal") || !strcmp(s, "calibration")) return gfxhost__tr("calibration");
    if (!strcmp(s, "set")) return gfxhost__tr("this game's setting");
    if (!strcmp(s, "os")) return gfxhost__tr("the system");
    return gfxhost__tr("default");
}
static void now_add(const char *label, const char *value) {
    if (now_n >= NOW_MAX) return;
    now_info[now_n].label = label;
    snprintf(now_info[now_n].value, sizeof now_info[0].value, "%s", value);
    now_n++;
}
static int now_lines(void) {
    now_n = 0;
    GfxhostDisplay d;
    if (!gfxhost__display_now_get(&d)) return 0;
    char v[64], a[32], b[32];
    if (d.monitor[0]) now_add(gfxhost__tr("Output"), d.monitor);
    else now_add(gfxhost__tr("Output"), gfxhost__tr(d.target && !strcmp(d.target, "headless") ? "none (headless)" : "a window (output not known)"));
    if (d.mode_w > 0 && d.mode_hz > 1) {
        gfxhost__trf(v, sizeof v, "%1$dx%2$d at %3$.0f Hz", (GfxhostArg[]){TR_D(d.mode_w), TR_D(d.mode_h), TR_F(d.mode_hz)}, 3);
        now_add(gfxhost__tr("Mode"), v);
    } else if (d.mode_hz > 1) {
        gfxhost__trf(v, sizeof v, "%1$.0f Hz", (GfxhostArg[]){TR_F(d.mode_hz)}, 1);
        now_add(gfxhost__tr("Mode"), v);
    }
    if (d.sc_w > 0) snprintf(v, sizeof v, "%dx%d", d.sc_w, d.sc_h), now_add(gfxhost__tr("Swapchain"), v);
    if (d.render_w > 0 && d.scale > 0) {
        const char *u = d.upscaler && !strcmp(d.upscaler, "fsr1") ? "FSR 1" : gfxhost__tr("bilinear");
        gfxhost__trf(v, sizeof v, "%1$dx%2$d x%3$.2f %4$s", (GfxhostArg[]){TR_D(d.render_w), TR_D(d.render_h), TR_F(d.scale), TR_S(u)}, 4);
        now_add(gfxhost__tr("Render"), v);
    }
    int pc = gfxhost__present_cur;
    if (pc >= 0) now_add(gfxhost__tr("Vsync now"), gfxhost__tr(gfxhost__present_menu_name(pc)));
    if (!gfxhost__fr_vrr_text(v, sizeof v)) snprintf(v, sizeof v, "%s", gfxhost__tr("not known"));
    now_add("VRR", v);
    GfxhostHdrNow h;
    gfxhost__hdr_now_get(&h);
    if (h.kind == GFXHOST_HDR_OUT_SDR || !h.vals.src) {
        now_add("HDR", gfxhost__tr("off"));
    } else {   // (each value with its source: this game's setting, the calibration, the EDID, or the default)
        now_add("HDR", h.kind == GFXHOST_HDR_OUT_SCRGB ? "scRGB" : "HDR10");
        snprintf(a, sizeof a, "%.0f", h.vals.peak);
        gfxhost__trf(v, sizeof v, "%1$s nits (%2$s)", (GfxhostArg[]){TR_S(a), TR_S(hdr_src_name(h.vals.src_peak))}, 2);
        now_add(gfxhost__tr("HDR peak"), v);
        snprintf(a, sizeof a, "%.3f", h.vals.black);
        gfxhost__trf(v, sizeof v, "%1$s nits (%2$s)", (GfxhostArg[]){TR_S(a), TR_S(hdr_src_name(h.vals.src_black))}, 2);
        now_add(gfxhost__tr("HDR black"), v);
        snprintf(b, sizeof b, "%.0f", h.vals.paper);
        gfxhost__trf(v, sizeof v, "%1$s nits (%2$s)", (GfxhostArg[]){TR_S(b), TR_S(hdr_src_name(h.vals.src_paper))}, 2);
        now_add(gfxhost__tr("HDR paper white"), v);
    }
    return now_n;
}
static int view_rows(const TopEnt *e, int lv, VRow *out) {   // the rows of a tab (lv 1) or its Advanced list (lv 2), headers in
    VRow rw[MAX_SROWS + 8];
    bool adv, rs;
    Row *quit;
    int nr = tab_collect(e->tab, lv == 2, rw, MAX_SROWS, &adv, &rs, &quit), n = 0;
    const char *last = NULL;
    for (int i = 0; i < nr && n < MAX_SROWS; i++) {
        const char *sec = rw[i].sec;
        if (sec && *sec && (!last || strcmp(sec, last)) && n + 1 < MAX_SROWS) out[n++] = (VRow){.kind = V_HDR, .sec = sec};
        if (sec && *sec) last = sec;
        out[n++] = rw[i];
    }
    if (lv == 1 && e->tab == T_DISPLAY) {   // (the Now block, last on the tab before its Advanced entry)
        int k = now_lines();
        if (k && n < MAX_SROWS + 1) out[n++] = (VRow){.kind = V_HDR, .sec = "Now"};
        for (int i = 0; i < k && n < MAX_SROWS + 1 + NOW_MAX; i++) out[n++] = (VRow){.kind = V_INFO, .order = i};
    }
    if (lv == 1 && adv) out[n++] = (VRow){.kind = V_ADV};
    if (lv == 1 && rs) out[n++] = (VRow){.kind = V_RESTORE};
    if (quit) out[n++] = (VRow){.kind = V_HDR, .sec = "Session"};   // (Quit game under its own header, last, on About: v2 q5)
    if (quit) out[n++] = (VRow){.kind = V_ROW, .w = quit};
    return n;
}
static void put_row(MenuText *t, const char *s);
static void note(const char *s);
// ---- r45 apply marks: the gutter left of every row's label ('*' restart, '#' rebuild, ' ' live), the page's legend
// and the "Restart to apply" footer while a marked row's value is not the one in effect
static const char gutter_ch[3] = {' ', '*', '#'};   // (GFXHOST_MENU_APPLY_*)
static int vrow_class(const VRow *v) {
    if (v->kind == V_ROW) return GFXHOST_MENU_APPLY_CLASS(v->w->r.flags);
    if (v->kind == V_ITEM) return (v->it->flags & SETDESC_F_REBUILD) ? GFXHOST_MENU_APPLY_REBUILD
                                  : (v->it->flags & SETDESC_F_RESTART) ? GFXHOST_MENU_APPLY_RESTART : GFXHOST_MENU_APPLY_LIVE;
    return GFXHOST_MENU_APPLY_LIVE;
}
// a section id as its header shows it ("resolution" -> "Resolution"; a page title is its own); the English text is the
// i18n key
static const char *sec_title(const char *sec) {
    static const char *const ids[][2] = {{"screen", "Screen"}, {"device", "Device"}, {"resolution", "Resolution"}, {"image", "Image"},
                                         {"overlay", "Overlay"}, {"language", "Language"}, {"text", "Text"}, {"hdr", "HDR"},
                                         {"stereo", "3D"}, {"screens", "Screens"},
                                         {"aids", "Play aids"}};
    for (size_t i = 0; sec && i < sizeof ids / sizeof ids[0]; i++) if (!strcmp(sec, ids[i][0])) return ids[i][1];
    return sec ? sec : "";
}
static const char *vrow_label(const VRow *v) {   // (in the active language, UI i18n step 5: the English text is the key)
    if (v->kind == V_HDR) return gfxhost__tr(sec_title(v->sec));
    if (v->kind == V_INFO) return v->order >= 0 && v->order < now_n ? now_info[v->order].label : "";
    return gfxhost__tr(v->kind == V_ROW ? v->w->label : v->kind == V_ITEM ? (v->it->label ? v->it->label : v->it->key)
                       : v->kind == V_RESTORE ? "Restore defaults" : "Advanced");
}
static bool vrow_waiting(const VRow *v) {   // a restart / rebuild row whose value is not the one in effect
    if (!vrow_class(v)) return false;
    if (v->kind == V_ROW) {
        Row *w = v->w;
        if (w->r.type == GFXHOST_MENU_ACTION) return false;
        int32_t x = row_get(w);
        if (!w->start_known) w->start_value = x, w->start_known = true;   // (the value when the menu first drew)
        return x != w->start_value;
    }
    if (v->kind != V_ITEM || v->it->type == SETDESC_ACTION) return false;
    // (an unavailable row never waits: a restart does not apply it either, the saved value stays off on this GPU)
    if (item_unavail_v(v, item_get(v))) return false;
    SetdescState s;
    item_state(v, &s);
    return s.pending != 0;
}
// every shown row of every list (pages and their Advanced lists) that waits for a restart: "*Label, #Label" in names
static int waiting_rows(char *names, size_t cap) {
    TopEnt te[MAX_TOP];
    VRow rw[MAX_SROWS + 16];
    int np = top_entries(te), n = 0;
    size_t len = 0;
    names[0] = 0;
    for (int e = 0; e < np; e++)
        for (int lv = 1; lv <= 2; lv++) {
            int nr = view_rows(&te[e], lv, rw);
            for (int i = 0; i < nr; i++) {
                if (rw[i].kind == V_ADV || rw[i].kind == V_HDR || !vrow_waiting(&rw[i])) continue;
                if (len < cap) len += (size_t)snprintf(names + len, cap - len, "%s%c%s", n ? ", " : "", gutter_ch[vrow_class(&rw[i])], vrow_label(&rw[i]));
                n++;
            }
        }
    return n;
}
static void waiting_note(void) {   // the footer's "Restart to apply: *Fullscreen, #Lifter"
    char names[512];
    if (!waiting_rows(names, sizeof names)) return;
    gfxhost__trf(view_b.pending, sizeof view_b.pending, "Restart to apply: %1$s", (GfxhostArg[]){TR_S(names)}, 1);
}
static void legend_set(bool restart, bool rebuild) {   // the page's marks, shown before any change
    snprintf(view_b.legend, sizeof view_b.legend, "%s", gfxhost__tr(restart && rebuild ? "* applies after a restart  # also rebuilds game code"
             : restart ? "* applies after a restart" : rebuild ? "# applies after a restart that rebuilds the game code" : ""));
}

static int scroll(int *top, int cur, int n, int vis) {   // keep the cursor in view; the first row shown
    if (n <= vis) return *top = 0;
    if (cur < *top) *top = cur;
    if (cur >= *top + vis) *top = cur - vis + 1;
    if (*top > n - vis) *top = n - vis;
    if (*top < 0) *top = 0;
    return *top;
}

// ---- notes: lines about the cursor row and the page (the drawn help box, the dump's lines under the rows)
static void note(const char *s) {
    if (view_b.nnotes >= MENU_VIEW_NOTES) return;
    char *d = view_b.notes[view_b.nnotes++];
    while (*s == ' ') s++;
    snprintf(d, sizeof view_b.notes[0], "%s", s);
}
static void vsync_lines(int want) {
    // what this display offers, and what the swapchain uses when the choice is not offered (the UHD 630: no Fast)
    char line[128], have[64] = "", miss[64] = "";
    for (int k = 1; k < 5; k++) {   // (Auto: always there)
        char *d = present_offered(vsync_vals[k]) ? have : miss;
        snprintf(d + strlen(d), 64 - strlen(d), "%s%s", *d ? ", " : "", gfxhost__tr(vsync_names[k]));
    }
    if (*miss) gfxhost__trf(line, sizeof line, "Vsync here: %1$s (no %2$s)", (GfxhostArg[]){TR_S(have), TR_S(miss)}, 2);
    else gfxhost__trf(line, sizeof line, "Vsync here: %1$s", (GfxhostArg[]){TR_S(have)}, 1);
    note(line);
    int cur = gfxhost__present_cur;
    unsigned bad = gfxhost__present_bad & gfxhost__present_offered;
    if (want == GFXHOST_VSYNC_AUTO && cur >= 0) {
        char skip[64] = "";
        for (int k = 1; k < 5; k++)
            if ((bad >> vsync_vals[k]) & 1u) snprintf(skip + strlen(skip), 64 - strlen(skip), "%s%s", *skip ? ", " : "", gfxhost__tr(vsync_names[k]));
        const char *pick = gfxhost__tr(gfxhost__present_menu_name(cur));
        if (*skip) gfxhost__trf(line, sizeof line, "Auto: %1$s (skips %2$s: known bad here)", (GfxhostArg[]){TR_S(pick), TR_S(skip)}, 2);
        else gfxhost__trf(line, sizeof line, "Auto: %1$s", (GfxhostArg[]){TR_S(pick)}, 1);
        note(line);
    } else if (want >= 0 && want < 4 && ((bad >> want) & 1u)) {
        gfxhost__trf(line, sizeof line, "Vsync %1$s is known bad here (Auto avoids it)", (GfxhostArg[]){TR_S(gfxhost__tr(gfxhost__present_menu_name(want)))}, 1);
        note(line);
    }
    if (cur >= 0 && want != GFXHOST_VSYNC_AUTO && want != cur && !present_offered(want)) {
        gfxhost__trf(line, sizeof line, "Vsync %1$s is not offered: %2$s in use",
                     (GfxhostArg[]){TR_S(gfxhost__tr(gfxhost__present_menu_name(want))), TR_S(gfxhost__tr(gfxhost__present_menu_name(cur)))}, 2);
        note(line);
    }
}
static void lock_note(const VRow *v, const SetdescState *s) {   // the highlighted locked item: why
    char line[128], env[64] = "";
    if (s->origin == SETDESC_ORIGIN_ENV && v->it->env) {
        const char *o = v->l->owner && strcmp(v->l->owner, "port") ? v->l->owner : "<PORT>";
        size_t k = 0;
        for (; o[k] && k < 24; k++) env[k] = (char)(o[k] >= 'a' && o[k] <= 'z' ? o[k] - 32 : o[k]);
        snprintf(env + k, sizeof env - k, "_%s", v->it->env);
        gfxhost__trf(line, sizeof line, "Locked: set by %1$s", (GfxhostArg[]){TR_S(env)}, 1);
    } else if (s->origin == SETDESC_ORIGIN_CLI) snprintf(line, sizeof line, "%s", gfxhost__tr("Locked: set on the command line"));
    else {
        const char *h = gfxhost__tr(v->it->help && *v->it->help ? v->it->help : "fixed for now");
        char hc[128];
        snprintf(hc, sizeof hc, "%.*s", gfxhost__utf8_prefix(h, 46), h);   // (46 codepoints of the reason)
        gfxhost__trf(line, sizeof line, "Locked: %1$s", (GfxhostArg[]){TR_S(hc)}, 1);
    }
    note(line);
}

// ---- q11 keep-or-revert (owner 11-22): a live change on the Resolution row or a live Fullscreen row asks "Keep this
// setting?" for REVERT_MS; A keeps it, B (or Start, Guide, closing the menu, the timeout) sets the old value back
// through the same path as any menu change (the row's set + apply, or the list's set with ORIGIN_MENU)
static bool rv_on;
static uint64_t rv_until;
static VRow rv_row;
static int32_t rv_old;
static char rv_label[48];
static bool vrow_revertable(const VRow *v);
static void commit(Row *w, int32_t v);
static void commit_item(const VRow *v, int32_t x);
static void rv_start(const VRow *v, int32_t old, int32_t now) {
    if (old == now || !vrow_revertable(v)) return;
    rv_on = true, rv_until = feed_t + (uint64_t)REVERT_MS * 1000000ull, rv_row = *v, rv_old = old;
    snprintf(rv_label, sizeof rv_label, "%s", vrow_label(v));
    LOG("[menu] %s: keep or revert (%d s)\n", rv_label, REVERT_MS / 1000);
}
static void rv_end(bool keep, const char *why) {
    if (!rv_on) return;
    rv_on = false;
    if (keep) { LOG("[menu] %s: kept\n", rv_label); return; }
    LOG("[menu] %s: reverted (%s)\n", rv_label, why);
    if (rv_row.kind == V_ROW) commit(rv_row.w, rv_old);
    else commit_item(&rv_row, rv_old);
    pending = false;
}

// ---- the view (v2 P0): every decision of the menu, no pixels; then its text dump
static int tab_cur[MAX_TOP], tab_top[MAX_TOP], top2;   // each tab's cursor and first row shown; the Advanced list's
static int cur_index(const VRow *v, int nr, int kind) { for (int i = 0; i < nr; i++) if (v[i].kind == kind) return i; return -1; }
// the cursor off a section header: the next row in dir (wrapping); a list of headers only keeps it where it is
static int skip_hdr(const VRow *v, int nr, int cur, int dir) {
    for (int k = 0; k < nr && v[cur].kind == V_HDR; k++) cur = (cur + dir + nr) % nr;
    return cur;
}
// the cursor's next section (LT / RT, design 4): the first row after the next (dir 1) or this / the previous (dir -1)
// header; no header that way: the list's end
static int section_jump(const VRow *v, int nr, int cur, int dir) {
    int i = cur;
    if (dir > 0) {
        for (i = cur + 1; i < nr && v[i].kind != V_HDR; i++) {}
        if (i >= nr) return skip_hdr(v, nr, nr - 1, -1);
        return skip_hdr(v, nr, i, 1);
    }
    for (i = cur - 1; i >= 0 && v[i].kind != V_HDR; i--) {}   // (this section's header)
    if (i > 0 && i == cur - 1) for (i = i - 1; i >= 0 && v[i].kind != V_HDR; i--) {}   // (at its first row: the previous one)
    return skip_hdr(v, nr, i < 0 ? 0 : i, 1);
}
static bool vrow_revertable(const VRow *v) {
    if (v->kind == V_ROW) return v->w->item == GFXHOST_MENU_ITEM_RES_MODE && !vrow_class(v);
    if (v->kind != V_ITEM || vrow_class(v)) return false;
    return item_is_res(v) || (v->it->key && !strcmp(v->it->key, "fullscreen"));
}
static int snap_def(const VRow *v, int32_t *def) {   // a settings item's default (r66 copy); 0: none
    for (uint32_t li = 0; li < n_slists; li++) {
        if (slists[li] != v->l || !snaps[li]) continue;
        size_t i = (size_t)((const char *)v->it - (const char *)v->l->items) / v->l->item_stride;
        if (i >= v->l->count) return 0;
        *def = snaps[li][i].def;
        return 1;
    }
    return 0;
}
// A library table's description reads "Label (Display page; live; ...): what it does"; the help box shows what it does
// (the developer notes in the parentheses stay in docs/SETTINGS.md). Other lists' help is shown as written.
static const char *lib_help_body(const VRow *v) {
    const char *h = v->it->help ? v->it->help : "";
    if (!v->l->owner || strcmp(v->l->owner, "gfxhost")) return h;
    const char *open = strchr(h, '('), *close = open ? strstr(open, "): ") : NULL, *dot = strstr(h, ". ");
    if (!open || !close || (dot && dot < open)) return h;
    return close + 3;
}
// settings format 1.1: the row's player_help (when the producer's item is long enough to hold it) wins over the developer text
static const char *item_player_help(const SetdescItem *it) {
    return SETDESC_HAS(it, player_help) && it->player_help && *it->player_help ? it->player_help : NULL;
}
// its cost hint ("gpu:N,cpu:N,vram:N[;note]"), NULL: not measured
static const char *item_cost(const SetdescItem *it) {
    return SETDESC_HAS(it, cost) && it->cost && *it->cost ? it->cost : NULL;
}
static const char *vrow_help(const VRow *v) {
    if (v->kind == V_ITEM && item_unavail_v(v, item_get(v))) {
        if (gfxhost__temporal_backend(item_get(v)) == GFXHOST__TEMPORAL_BACKEND_ASR)
            return gfxhost__tr("Unavailable on this GPU: Arm ASR costs more GPU time than a whole game frame on Mali and Adreno GPUs (15 to 22 ms at 1080p). It is offered on desktop GPUs; SGSR2 is offered here.");
        return gfxhost__tr("Unavailable on this GPU: FSR 3.1 is offered on desktop-class GPUs (AMD RDNA2 and later, NVIDIA Turing and later, Intel Arc) that have every feature its shaders need. This run is off.");
    }
    if (v->kind == V_ITEM && item_player_help(v->it)) return gfxhost__tr(item_player_help(v->it));
    if (v->kind == V_ITEM) return gfxhost__tr(lib_help_body(v));   // (in the active language)
    if (v->kind == V_ADV) return gfxhost__tr("More settings for this page.");
    if (v->kind == V_INFO) return gfxhost__tr("What the game is shown on right now. Read only: the rows above change it.");
    if (v->kind == V_RESTORE) return gfxhost__tr("Sets this tab's settings back to their defaults. Press A twice.");
    if (v->kind == V_ROW && v->w->item == GFXHOST_MENU_ITEM_QUIT) return gfxhost__tr("Ends the game. Press A twice.");
    if (v->kind == V_ROW && v->w->item == ITEM_MENU_SIZE) return gfxhost__tr("The menu's text size: Default follows the window; Large and up fold the description into a strip.");
    if (v->kind == V_ROW && v->w->item == ITEM_HDR_CAL) return gfxhost__tr("Sets this monitor's black level, peak brightness and paper white with two faint logos. Saved for this monitor in every game.");
    return "";
}
static void view_row(const VRow *v, bool here, MenuViewRow *o) {
    memset(o, 0, sizeof *o);
    o->frac = -1;
    o->mark = (uint8_t)gutter_ch[vrow_class(v)];
    snprintf(o->label, sizeof o->label, "%s", vrow_label(v));
    if (v->kind == V_HDR) { o->kind = MV_HEADER, o->mark = ' '; return; }
    bool pend_here = here && pending;
    if (pend_here) o->flags |= MV_F_PENDING;
    if (v->kind == V_ADV) { o->kind = MV_LINK; return; }
    if (v->kind == V_INFO) {
        o->kind = MV_INFO, o->mark = ' ';
        if (v->order >= 0 && v->order < now_n) {
            snprintf(o->value, sizeof o->value, "%s", now_info[v->order].value);
        }
        return;
    }
    if (v->kind == V_RESTORE) { o->kind = MV_ACTION; if (here && confirm_armed) o->flags |= MV_F_ARMED; return; }
    if (v->kind == V_ROW) {
        Row *w = v->w;
        if (w->r.type == GFXHOST_MENU_ACTION) {
            o->kind = MV_ACTION;
            if (here && confirm_armed) o->flags |= MV_F_ARMED;
            return;
        }
        int32_t x = row_get(w), y = pend_here ? pend : x;
        if (!w->start_known) w->start_value = x, w->start_known = true;
        value_text(w, y, o->value, sizeof o->value);
        value_short(w, y, o->value_short, sizeof o->value_short);
        o->kind = w->r.type == GFXHOST_MENU_TOGGLE ? MV_TOGGLE : w->r.type == GFXHOST_MENU_RANGE ? MV_RANGE : MV_VALUE;
        o->on = (int16_t)(y != 0);
        if (w->r.type == GFXHOST_MENU_RANGE && w->r.max > w->r.min)
            o->frac = (int16_t)(((int64_t)y - w->r.min) * 1000 / ((int64_t)w->r.max - w->r.min));
        if (w->r.flags & GFXHOST_MENU_READONLY) o->flags |= MV_F_LOCKED;
        return;
    }
    SetdescState s;
    item_state(v, &s);
    if (v->it->type == SETDESC_ACTION) { o->kind = MV_ACTION; return; }
    int32_t x = item_get(v), y = pend_here ? pend : x, def;
    item_value_text(v, y, o->value, sizeof o->value);
    item_value_short(v, y, o->value_short, sizeof o->value_short);
    if (item_unavail_v(v, y)) {   // (a value this GPU does not offer: off for this run)
        snprintf(o->value, sizeof o->value, "%s", gfxhost__tr("Unavailable on this GPU"));
        snprintf(o->value_short, sizeof o->value_short, "%s", gfxhost__tr("Unavailable"));
    }
    o->kind = v->it->type == SETDESC_BOOL ? MV_TOGGLE : v->it->type == SETDESC_INT && v->it->max > v->it->min ? MV_RANGE : MV_VALUE;
    o->on = (int16_t)(y != 0);
    if (o->kind == MV_RANGE) o->frac = (int16_t)(((int64_t)y - v->it->min) * 1000 / ((int64_t)v->it->max - v->it->min));
    if (item_fixed(v, &s)) o->flags |= MV_F_LOCKED;
    if (v->it->type >= SETDESC_BOOL && v->it->type <= SETDESC_ENUM && snap_def(v, &def) && x != def) o->flags |= MV_F_CHANGED;
}
static void dump_view(const MenuView *v, MenuText *t, int vw_cut[MENU_VIEW_ROWS]);
static void log_text(const MenuText *t);
static void cal_view(MenuView *v);
static void dump_cal(const MenuView *v, MenuText *t);
static void build_view(void) {
    MenuView *v = &view_b;
    memset(v, 0, sizeof *v);
    if (cal.screen) {   // (the HDR calibration screen in place of the tabs)
        cal_view(v);
        v->theme = gfxhost__menu_theme_now();
        MenuText t;
        dump_cal(v, &t);
        log_text(&t);
        pthread_mutex_lock(&text_mu);
        view = *v;
        text = t;
        pthread_mutex_unlock(&text_mu);
        return;
    }
    TopEnt te[MAX_TOP];
    int np = top_entries(te);
    if (page_sel >= np) page_sel = 0, level = 1;
    v->ntabs = np < MENU_VIEW_TABS ? np : MENU_VIEW_TABS;
    for (int i = 0; i < v->ntabs; i++) snprintf(v->tabs[i], sizeof v->tabs[i], "%s", top_title(&te[i]));
    v->tab = page_sel;
    v->sub = level == 2;
    v->peek = peek && !rv_on;
    int vw_cut[MENU_VIEW_ROWS] = {0};   // (the dump's value width per row: 16, or 22 for the long values)
    if (np) {
        VRow rw[MAX_SROWS + 16];
        int nr = view_rows(&te[page_sel], level, rw), *cur = level == 2 ? &cur2 : &tab_cur[page_sel];
        int *tp = level == 2 ? &top2 : &tab_top[page_sel];
        if (*cur >= nr) *cur = nr - 1;
        if (*cur < 0) *cur = 0;
        if (nr) *cur = skip_hdr(rw, nr, *cur, 1);
        int vis = gfxhost__menu_vis_rows(gfxhost__menu_win_w, gfxhost__menu_win_h, gfxhost__menu_size_now());
        v->top = scroll(tp, *cur, nr, vis);
        v->sel = nr ? *cur : -1;
        v->nrows = nr < MENU_VIEW_ROWS ? nr : MENU_VIEW_ROWS;
        bool has_mark[3] = {false, false, false};
        for (int i = 0; i < nr; i++) has_mark[vrow_class(&rw[i])] = true;   // (the whole page, not only the rows in view)
        for (int i = 0; i < v->nrows; i++) {
            view_row(&rw[i], i == *cur, &v->rows[i]);
            VRow *r = &rw[i];
            vw_cut[i] = (r->kind == V_ROW && r->w->item == GFXHOST_MENU_ITEM_RES_MODE) ||
                        (r->kind == V_ITEM && (item_is_res(r) || item_is_fps(r) || item_is_adaptive(r))) ? 22 : VALUE_W;
        }
        if (level == 1 && te[page_sel].tab == restore_sp)   // (r66: what the last Restore defaults did)
            for (int k = 0; k < 2; k++) if (restore_msg[k][0]) note(restore_msg[k]);
        if (*cur >= 0 && *cur < nr) {   // (Resolution: the split under its row, "game 1920x1080, host x1.33, UI 1440p")
            VRow *c = &rw[*cur];
            bool res_row = (c->kind == V_ROW && c->w->item == GFXHOST_MENU_ITEM_RES_MODE) || (c->kind == V_ITEM && item_is_res(c));
            char sl[96];
            int32_t x = !res_row ? 0 : pending ? pend : c->kind == V_ROW ? row_get(c->w) : item_get(c);
            if (res_row && gfxhost__res_cursor_line(x, sl, sizeof sl)) note(sl);
            const char *h = vrow_help(c);
            snprintf(v->help, sizeof v->help, "%s", h);
            if (v->help[0] >= 'a' && v->help[0] <= 'z') v->help[0] = (char)(v->help[0] - 32);
            const char *co = c->kind == V_ITEM ? item_cost(c->it) : NULL;   // (the description panel's cost block; "" = not measured)
            snprintf(v->cost, sizeof v->cost, "%s", co ? co : "");
            if (c->kind != V_HDR) snprintf(v->sel_title, sizeof v->sel_title, "%s", vrow_label(c));
            static const char *const applies[3] = {"Applies at once", "Applies after a restart", "Applies after a restart that rebuilds the game code"};
            if (c->kind == V_ITEM || (c->kind == V_ROW && c->w->r.type != GFXHOST_MENU_ACTION))
                snprintf(v->applies, sizeof v->applies, "%s", gfxhost__tr(applies[vrow_class(c)]));
        }
        for (int i = 0; i < nr; i++) {   // (the Vsync lines: the legacy row or the [video] item, wherever it is)
            if (!gfxhost__present_offered) break;
            if (rw[i].kind == V_ROW && rw[i].w->item == GFXHOST_MENU_ITEM_VSYNC) vsync_lines(row_get(rw[i].w));
            if (rw[i].kind == V_ITEM && item_is_vsync(&rw[i])) vsync_lines(item_get(&rw[i]));
        }
        if (*cur >= 0 && *cur < nr && rw[*cur].kind == V_ITEM) {
            SetdescState s;
            item_state(&rw[*cur], &s);
            if (s.locked) lock_note(&rw[*cur], &s);
            if (item_is_fps(&rw[*cur])) {   // (the Frame rate row: what VRR detection found, vrr.c)
                char vl[64];
                if (gfxhost__fr_vrr_text(vl, sizeof vl)) note(vl);
            }
            if (rw[*cur].it->type == SETDESC_DYNENUM && item_get(&rw[*cur]) < 0) {   // (the saved device is gone)
                char name[SETDESC_DYN_TEXT_SIZE], line[96];
                if (rw[*cur].l->get_text(rw[*cur].l->ctx, rw[*cur].it->id, name, sizeof name) < 0) name[0] = 0;
                char nc[SETDESC_DYN_TEXT_SIZE];
                snprintf(nc, sizeof nc, "%.*s", gfxhost__utf8_prefix(name, 33), name);   // (33 codepoints of the device name)
                gfxhost__trf(line, sizeof line, "Saved: %1$s (not here)", (GfxhostArg[]){TR_S(nc)}, 1);
                note(line);
            }
        }
        legend_set(has_mark[GFXHOST_MENU_APPLY_RESTART], has_mark[GFXHOST_MENU_APPLY_REBUILD]);
    }
    waiting_note();
    v->theme = gfxhost__menu_theme_now();
    {   // the footer's status line: the changes that wait for a restart
        char names[512];
        int nw = waiting_rows(names, sizeof names);
        if (nw) gfxhost__trf(v->status, sizeof v->status, nw == 1 ? "one|%1$d change needs a restart" : "other|%1$d changes need a restart", (GfxhostArg[]){TR_D(nw)}, 1);
    }
    snprintf(v->hints, sizeof v->hints, "%s", gfxhost__tr(level == 2 ? "L/R tabs  A apply  B back  hold Y peek" : "L/R tabs  A apply  B close  hold Y peek"));
    if (rv_on) {
        uint64_t left = rv_until > feed_t ? rv_until - feed_t : 0;
        v->prompt = 1, v->prompt_s = (int)((left + 999999999ull) / 1000000000ull);
        char val[64] = "";
        if (rv_row.kind == V_ROW) value_text(rv_row.w, row_get(rv_row.w), val, sizeof val);
        else item_value_text(&rv_row, item_get(&rv_row), val, sizeof val);
        char lc[128], vc[64];
        snprintf(lc, sizeof lc, "%.*s", gfxhost__utf8_prefix(rv_label, 30), rv_label);   // (30 / 40 codepoints)
        snprintf(vc, sizeof vc, "%.*s", gfxhost__utf8_prefix(val, 40), val);
        gfxhost__trf(v->prompt_text, sizeof v->prompt_text, "Keep %1$s: %2$s?", (GfxhostArg[]){TR_S(lc), TR_S(vc)}, 2);
    }
    MenuText t;
    dump_view(v, &t, vw_cut);
    log_text(&t);
    pthread_mutex_lock(&text_mu);
    view = *v;
    text = t;
    pthread_mutex_unlock(&text_mu);
}

// The dump (P0's goldens and NXGLUE_DEBUG_LOG=menu_text_log): the tab strip, the rows in view as the v1 text grid had them
// (gutter, label, value), then the notes, legend, pending line, help, hints and the prompt
static void dump_view(const MenuView *v, MenuText *t, int vw_cut[MENU_VIEW_ROWS]) {
    memset(t, 0, sizeof *t);
    t->ncols = MENU_TEXT_COLS, t->highlight = -1;
    char line[160], sep[MENU_TEXT_COLS + 1];
    memset(sep, '-', MENU_TEXT_COLS - 2);
    sep[MENU_TEXT_COLS - 2] = 0;
    put_row(t, "");
    size_t len = 0;   // the tabs, wrapped at the dump's width: " [Display]  Audio  Controls"
    line[0] = 0;
    for (int i = 0; i < v->ntabs; i++) {
        char tb[64];
        snprintf(tb, sizeof tb, i == v->tab ? "[%s]" : "%s", v->tabs[i]);
        if (len && len + 2 + (size_t)gfxhost__utf8_len(tb) > MENU_TEXT_COLS) put_row(t, line), len = 0;
        len += (size_t)snprintf(line + len, sizeof line - len, "%s%s", len ? "  " : " ", tb);
    }
    if (v->sub) len += (size_t)snprintf(line + len, sizeof line - len, " %s", gfxhost__tr("> Advanced"));
    if (len) put_row(t, line);
    snprintf(line, sizeof line, " %s", sep), put_row(t, line);
    int vis = gfxhost__menu_vis_rows(gfxhost__menu_win_w, gfxhost__menu_win_h, gfxhost__menu_size_now());
    int end = v->nrows < v->top + vis ? v->nrows : v->top + vis;
    if (v->nrows > vis) {
        char pos[64];
        gfxhost__trf(pos, sizeof pos, "(%1$d-%2$d of %3$d)", (GfxhostArg[]){TR_D(v->top + 1), TR_D(end), TR_D(v->nrows)}, 3);
        snprintf(line, sizeof line, " %s", pos), put_row(t, line);
    }
    char full_v[96] = "";
    for (int i = v->top; i < end; i++) {
        const MenuViewRow *r = &v->rows[i];
        bool here = i == v->sel, pend_here = (r->flags & MV_F_PENDING) != 0;
        int vw = vw_cut[i] ? vw_cut[i] : VALUE_W;
        char val[96] = "";
        char lk[32];
        snprintf(lk, sizeof lk, " %s", gfxhost__tr(" lock" + 1));   // (the key is "lock"; written " lock" so tools/i18n_scan.sh sees a shown text)
        const char *suffix = pend_here ? " [A]" : (r->flags & MV_F_LOCKED) ? lk : "";
        if (r->kind == MV_HEADER) snprintf(line, sizeof line, " -- %s", r->label);
        else if (r->kind == MV_INFO) snprintf(line, sizeof line, "   %-*s   %s", gfxhost__utf8_pad(r->label, LABEL_W), r->label, r->value);
        else if (r->kind == MV_LINK) snprintf(line, sizeof line, "   %s >", r->label);
        else if (r->kind == MV_ACTION && !r->value[0]) {
            bool armed = (r->flags & MV_F_ARMED) != 0;
            snprintf(line, sizeof line, " %c %-*s %s%s", r->mark, gfxhost__utf8_pad(r->label, LABEL_W), r->label, armed ? "  " : "", armed ? gfxhost__tr("Press again to confirm") : "");
        } else {
            snprintf(val, sizeof val, pend_here ? "< %.*s >" : "  %.*s", gfxhost__utf8_prefix(r->value, vw), r->value);
            int vl = gfxhost__utf8_len(r->value);   // (widths and cuts in codepoints, never inside a UTF-8 sequence)
            int lw = LABEL_W - (vw > VALUE_W && vl > VALUE_W ? (vw - VALUE_W) / 2 + 1 : 0);
            snprintf(line, sizeof line, " %c %-*.*s %-*s%s", r->mark, gfxhost__utf8_pad(r->label, lw), gfxhost__utf8_prefix(r->label, lw), r->label,
                     gfxhost__utf8_pad(val, 20), val, suffix);
            if (here && vl > vw) snprintf(full_v, sizeof full_v, "    = %.*s", gfxhost__utf8_prefix(r->value, 50), r->value);
        }
        if (here) t->highlight = t->nrows;
        put_row(t, line);
    }
    if (full_v[0]) put_row(t, full_v);
    for (int i = 0; i < v->nnotes; i++) snprintf(line, sizeof line, " %s", v->notes[i]), put_row(t, line);
    put_row(t, "");
    if (v->legend[0]) snprintf(line, sizeof line, " %s", v->legend), put_row(t, line);
    if (v->pending[0]) {
        int n = snprintf(line, sizeof line, " %s", v->pending);
        if (n > MENU_TEXT_COLS) memcpy(line + MENU_TEXT_COLS - 4, " ...", 5);
        put_row(t, line);
    }
    if (v->help[0]) {
        line[0] = ' ';
        gfxhost__trf(line + 1, sizeof line - 1, "Help: %1$s", (GfxhostArg[]){TR_S(v->help)}, 1), put_row(t, line);
    }
    snprintf(line, sizeof line, " %s", v->hints), put_row(t, line);
    if (v->prompt) {
        line[0] = ' ';
        gfxhost__trf(line + 1, sizeof line - 1, "%1$s Reverting in %2$d s", (GfxhostArg[]){TR_S(v->prompt_text), TR_D(v->prompt_s)}, 2), put_row(t, line);
        snprintf(line, sizeof line, " %s", gfxhost__tr("A keep  B revert")), put_row(t, line);
    }
    if (v->peek) snprintf(line, sizeof line, " %s", gfxhost__tr("(peek: hidden while Y is held)")), put_row(t, line);
    put_row(t, "");
}

// ---- text
static void put_row(MenuText *t, const char *s) {
    if (t->nrows >= MENU_TEXT_ROWS) return;
    char *d = t->rows[t->nrows++];
    memset(d, ' ', MENU_TEXT_COLS);
    d[MENU_TEXT_COLS] = 0;
    for (int i = 0; i < MENU_TEXT_COLS && *s; i++) {   // (one cell a codepoint; the dump's text is ASCII: '?' for the others)
        uint32_t c = gfxhost__utf8_next(&s);
        d[i] = c >= 32 && c <= 126 ? (char)c : '?';
    }
}
// NXGLUE_DEBUG_LOG=menu_text_log=1 (debug, scripted menu tests): log the menu's text each time it changes, one "[menu] |" line
// per row, ">" on the cursor's row (a text snapshot next to the window shots). Under mu, like build_view.
static void log_text(const MenuText *t) {
    static int on = -1;
    static MenuText last;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:menu_text_log"); on = e && *e && strcmp(e, "0"); }
    if (!on || (t->nrows == last.nrows && t->highlight == last.highlight && !memcmp(t->rows, last.rows, sizeof t->rows))) return;
    last = *t;
    LOG("[menu] text (%d rows)\n", t->nrows);
    for (int i = 0; i < t->nrows; i++) {
        int n = (int)strlen(t->rows[i]);
        while (n > 0 && t->rows[i][n - 1] == ' ') n--;
        LOG("[menu] |%c%.*s\n", i == t->highlight ? '>' : ' ', n, t->rows[i]);
    }
}

bool gfxhost__menu_text(MenuText *out) {
    if (!gfxhost__menu_visible) return false;
    pthread_mutex_lock(&text_mu);
    *out = text;
    pthread_mutex_unlock(&text_mu);
    return out->nrows > 0;
}
bool gfxhost__menu_view(MenuView *out) {
    if (!gfxhost__menu_visible) return false;
    pthread_mutex_lock(&text_mu);
    *out = view;
    pthread_mutex_unlock(&text_mu);
    return true;
}

// ---- navigation
static uint32_t ev_acc;
static void do_open(const char *why) {
    is_open = true, level = 1, pending = false, confirm_armed = false, peek = false, rv_on = false, top2 = 0;
    restore_sp = -1;   // (v2: the tab and its cursor stay where the menu was last closed)
    ev_acc |= GFXHOST_MENU_EV_OPENED;
    LOG("[menu] open (%s)\n", why);
}
static void cal_close(const char *why);
static void do_close(void) {
    if (cal.screen) cal_close("menu closed, not saved");
    rv_end(false, "menu closed");
    is_open = false, latch = true, pending = false, confirm_armed = false, peek = false;
    ev_acc |= GFXHOST_MENU_EV_CLOSED;
    LOG("[menu] closed\n");
}
static void cal_open(void);
static void commit(Row *w, int32_t v) {
    if (w->item == ITEM_HDR_CAL) { cal_open(); return; }
    if (w->item == GFXHOST_MENU_ITEM_QUIT) {   // (v2: the System page's confirm row)
        ev_acc |= GFXHOST_MENU_EV_QUIT;
        LOG("[menu] quit\n");
        if (w->r.apply) w->r.apply(w->r.ctx, w->r.id, 0);
        do_close();
        return;
    }
    int32_t old = row_get(w);
    if (v != old) row_set(w, v);
    if (w->item == GFXHOST_MENU_ITEM_VSYNC) gfxhost__present_want = v;   // (the next frame makes the swapchain)
    if (w->r.apply) w->r.apply(w->r.ctx, w->r.id, v);
    ev_acc |= GFXHOST_MENU_EV_CHANGED;
    char vs[64];
    value_text(w, v, vs, sizeof vs);
    static const char *const when[3] = {"", " (after a restart)", " (after a restart and a game code rebuild)"};
    LOG("[menu] %s = %s%s\n", w->label, vs, when[GFXHOST_MENU_APPLY_CLASS(w->r.flags)]);
}
// A text item (item_text_edit): A opens the keyboard on its current text; when the keyboard closes with OK the answer
// goes through the (wrapped) list's set_text (ORIGIN_MENU) like any menu change. One edit at a time (one keyboard).
static const SetdescList *te_l;
static uint32_t te_id;
static const char *te_label;
static void text_edit_open(const VRow *v) {
    char cur[256];
    if (v->l->get_text(v->l->ctx, v->it->id, cur, sizeof cur) < 0) cur[0] = 0;
    GfxhostTextEntry e;
    memset(&e, 0, sizeof e);
    e.size = sizeof e, e.flags = GFXHOST_TEXT_UPPER_FIRST, e.initial = cur;
    e.title = v->it->label ? v->it->label : v->it->key;
    e.max_chars = v->it->max > 0 && v->it->max <= 255 ? (uint32_t)v->it->max : 0;
    uint32_t r = gfxhost_text_open(NULL, &e);
    if (r != OK_) { LOG("[menu] %s: no keyboard (0x%x)\n", e.title, r); return; }
    te_l = v->l, te_id = v->it->id, te_label = e.title;
}
static void text_edit_done(void) {   // (mu held; the keyboard closed)
    if (!te_l) return;
    const SetdescList *l = te_l;
    te_l = NULL;
    GfxhostTextResult res;
    memset(&res, 0, sizeof res);
    res.size = sizeof res;
    if (gfxhost_text_poll(NULL, &res) != GFXHOST_TEXT_OK) { LOG("[menu] %s: not changed (keyboard cancelled)\n", te_label); return; }
    int32_t r = l->set_text(l->ctx, te_id, res.text, SETDESC_ORIGIN_MENU);
    if (r < 0) { LOG("[menu] %s: not changed (%s)\n", te_label, r == SETDESC_E_LOCKED ? "locked" : "refused"); return; }
    ev_acc |= GFXHOST_MENU_EV_CHANGED;
    char t[SETDESC_DYN_TEXT_SIZE];
    if (l->get_text(l->ctx, te_id, t, sizeof t) < 0) t[0] = 0;
    LOG("[menu] %s = %s\n", te_label, t);
}
static void commit_item(const VRow *v, int32_t x) {   // through the (wrapped) list's set: the port's config records it
    const SetdescItem *it = v->it;
    int32_t r = v->l->set(v->l->ctx, it->id, it->type == SETDESC_ACTION ? 1 : x, SETDESC_ORIGIN_MENU);
    if (r < 0) {
        LOG("[menu] %s: not changed (%s)\n", it->label, r == SETDESC_E_LOCKED ? "locked" : r == SETDESC_E_RANGE ? "not a value" : "refused");
        return;
    }
    ev_acc |= GFXHOST_MENU_EV_CHANGED;
    if (it->type == SETDESC_ACTION) { LOG("[menu] %s\n", it->label); return; }
    char vs[64];
    item_value_text(v, x, vs, sizeof vs);
    LOG("[menu] %s = %s%s\n", it->label, vs, (it->flags & SETDESC_F_REBUILD) ? " (after a restart and a game code rebuild)"
                                              : (it->flags & SETDESC_F_RESTART) ? " (after a restart)" : "");
}
// r66: Restore defaults on tab t: the items of its pages that asked for it (GFXHOST_MENU_PAGE_RESTORE) and their
// Advanced lists' (shown ones) back to the defaults copied at gfxhost_menu_add_settings, through the lists' set /
// set_text (ORIGIN_MENU), as any menu change. Never actions, STRING items (paths), NO_PERSIST items, locked items or
// the legacy rows on the tab.
static void restore_page(int t) {
    int changed = 0, nrs = 0;
    char names[256] = "";
    size_t len = 0;
    for (uint32_t sp = 0; sp < n_spages; sp++)
    for (uint32_t li = 0; li < n_slists; li++) {
        const SPage *pg = &spages[sp];
        if (!(pg->flags & GFXHOST_MENU_PAGE_RESTORE)) continue;
        const SetdescList *l = slists[li];
        for (uint32_t i = 0; i < l->count; i++) {
            const SetdescItem *it = SETDESC_ITEM_AT(l, i);
            const char *sec;
            if (!it->page || strcmp(it->page, pg->id) || item_tab(l, it, pg, &sec) != t) continue;
            VRow v = {.kind = V_ITEM, .l = l, .it = it};
            SetdescState s;
            item_state(&v, &s);
            uint32_t a = it->audience ? it->audience : SETDESC_AUD_PLAYER;
            if (!s.available || a > pg->adv_aud || s.locked || (it->flags & SETDESC_F_NO_PERSIST)) continue;
            if ((it->type < SETDESC_BOOL || it->type > SETDESC_DYNENUM) && !item_text_edit(l, it)) continue;   // (STRING paths, ACTION, later types)
            const Snap *d = &snaps[li][i];
            int32_t r = SETDESC_OK;
            bool tried = false;
            if (it->type == SETDESC_STRING) {   // (a text item: its default text)
                char cur[SETDESC_DYN_TEXT_SIZE];
                const char *dt = it->def_text ? it->def_text : "";
                if (l->get_text(l->ctx, it->id, cur, sizeof cur) < 0) cur[0] = 0;
                if (strcmp(cur, dt)) tried = true, r = l->set_text(l->ctx, it->id, dt, SETDESC_ORIGIN_MENU);
            } else if (it->type == SETDESC_DYNENUM) {
                char cur[SETDESC_DYN_TEXT_SIZE];
                if (l->get_text(l->ctx, it->id, cur, sizeof cur) < 0) cur[0] = 0;
                if (strcmp(cur, d->text ? d->text : "")) tried = true, r = l->set_text(l->ctx, it->id, d->text ? d->text : "", SETDESC_ORIGIN_MENU);
            } else if (item_get(&v) != d->def) tried = true, r = l->set(l->ctx, it->id, d->def, SETDESC_ORIGIN_MENU);
            if (!tried) continue;
            const char *lab = it->label ? it->label : it->key;
            if (r < 0) { LOG("[menu] Restore defaults: %s not changed (%s)\n", lab, r == SETDESC_E_LOCKED ? "locked" : "refused"); continue; }
            changed++;
            int c = vrow_class(&v);
            if (c && len < sizeof names) len += (size_t)snprintf(names + len, sizeof names - len, "%s%c%s", nrs ? ", " : "", gutter_ch[c], lab), nrs++;
        }
    }
    restore_msg[0][0] = ' ';   // (plural pair: one / other, plan 3.2)
    gfxhost__trf(restore_msg[0] + 1, sizeof restore_msg[0] - 1, changed == 1 ? "one|Defaults restored: %1$d changed" : "other|Defaults restored: %1$d changed",
                 (GfxhostArg[]){TR_D(changed)}, 1);
    restore_msg[1][0] = 0;
    if (nrs) {
        restore_msg[1][0] = ' ';
        int n = 1 + (int)gfxhost__trf(restore_msg[1] + 1, sizeof restore_msg[1] - 1, "Restart needed: %1$s", (GfxhostArg[]){TR_S(names)}, 1);
        if (n > MENU_TEXT_COLS) memcpy(restore_msg[1] + MENU_TEXT_COLS - 4, " ...", 5);
    }
    restore_sp = t;
    if (changed) ev_acc |= GFXHOST_MENU_EV_CHANGED;
    LOG("[menu] Restore defaults (%s): %d changed%s%s\n", tab_title[t], changed, nrs ? "; restart needed: " : "", names);
}
static void confirm_arm(const char *label) {   // r66: the first A on a confirm row
    confirm_armed = true, confirm_until = feed_t + (uint64_t)GFXHOST_MENU_CONFIRM_MS * 1000000ull;
    LOG("[menu] %s: press again to confirm\n", label);
}
static void tab_switch(int np, int dir) {   // v2: L / R (Q / E, PgUp / PgDn), wrapping; leaves a sub-list, drops a change
    page_sel = (page_sel + dir + np) % np;
    level = 1, pending = false, restore_sp = -1, top2 = 0;
}
static void nav(uint32_t press, uint32_t fire) {
    bool armed = confirm_armed;   // (r66: any new button or direction cancels a first A; the second A uses armed)
    if (press || fire) confirm_armed = false;
    if (rv_on) {   // (q11: the prompt has the controls)
        if (press & GFXHOST_PAD_EAST) rv_end(true, "");
        else if (press & (GFXHOST_PAD_SOUTH | GFXHOST_PAD_START | GFXHOST_PAD_GUIDE)) {
            rv_end(false, "B");
            if (press & (GFXHOST_PAD_START | GFXHOST_PAD_GUIDE)) do_close();
        }
        return;
    }
    if (press & (GFXHOST_PAD_GUIDE | GFXHOST_PAD_START)) { do_close(); return; }
    TopEnt te[MAX_TOP];
    int np = top_entries(te);
    if (!np) { if (press & GFXHOST_PAD_SOUTH) do_close(); return; }
    if (page_sel >= np) page_sel = 0, level = 1;
    if (press & (GFXHOST_PAD_LSHOULDER | GFXHOST_PAD_RSHOULDER)) { tab_switch(np, (press & GFXHOST_PAD_LSHOULDER) ? -1 : 1); return; }
    VRow rw[MAX_SROWS + 16];
    int nr = view_rows(&te[page_sel], level, rw), *cur = level == 2 ? &cur2 : &tab_cur[page_sel];
    if (!nr) {
        if (level == 2) level = 1;
        else if (press & GFXHOST_PAD_SOUTH) do_close();
        return;
    }
    if (*cur >= nr) *cur = nr - 1;
    if (*cur < 0) *cur = 0;
    *cur = skip_hdr(rw, nr, *cur, 1);
    if (press & GFXHOST_PAD_SOUTH) restore_sp = -1;   // (r66: the Restore defaults lines go with the page)
    if (press & GFXHOST_PAD_SOUTH) {
        if (pending) pending = false;
        else if (armed) {}                // (an armed confirm: B only cancels it)
        else if (level == 2) level = 1;   // (back to the page, on its Advanced entry)
        else do_close();                  // (v2: no page list; B closes from a tab)
        return;
    }
    if (press & GFXHOST_PAD_NORTH) {   // (v2: Restore defaults: to its row, armed; NORTH or A again confirms)
        int ri = level == 1 ? cur_index(rw, nr, V_RESTORE) : -1;
        if (ri < 0) return;
        if (*cur == ri && armed) restore_page(te[page_sel].tab);
        else *cur = ri, pending = false, confirm_arm("Restore defaults");
        return;
    }
    VRow *v = &rw[*cur];
    SetdescState s = {0};
    if (v->kind == V_ITEM) item_state(v, &s);
    bool fixed = v->kind == V_ROW ? (v->w->r.flags & GFXHOST_MENU_READONLY) != 0 : v->kind == V_ITEM ? item_fixed(v, &s) : false;
    if (press & GFXHOST_PAD_EAST) {
        if (v->kind == V_HDR || v->kind == V_INFO) return;
        if (v->kind == V_ADV) { level = 2, cur2 = 0, top2 = 0, pending = false; return; }
        if (v->kind == V_RESTORE) {
            if (armed) restore_page(te[page_sel].tab);
            else confirm_arm("Restore defaults");
            return;
        }
        if (fixed) return;
        if (v->kind == V_ROW) {
            Row *w = v->w;
            int32_t old = w->r.type == GFXHOST_MENU_ACTION ? 0 : row_get(w);
            if (w->r.type == GFXHOST_MENU_ACTION) {
                if (!(w->r.flags & GFXHOST_MENU_CONFIRM) || armed) commit(w, 0);
                else confirm_arm(w->label);
                return;
            }
            else if (pending) commit(w, pend), pending = false;
            else if (w->r.type == GFXHOST_MENU_TOGGLE) commit(w, row_get(w) ? 0 : 1);
            rv_start(v, old, row_get(w));
        } else {
            if (item_text_edit(v->l, v->it)) { pending = false, text_edit_open(v); return; }
            int32_t old = item_get(v);
            if (v->it->type == SETDESC_ACTION) { commit_item(v, 1); return; }
            else if (pending) commit_item(v, pend), pending = false;
            else if (v->it->type == SETDESC_BOOL) commit_item(v, item_get(v) ? 0 : 1);
            rv_start(v, old, item_get(v));
        }
        return;
    }
    if (press & (GFXHOST_PAD_LTRIGGER | GFXHOST_PAD_RTRIGGER)) {   // (stage 1: ZL / ZR jump a section; no sections: JUMP_ROWS, no wrap)
        int dir = (press & GFXHOST_PAD_LTRIGGER) ? -1 : 1;
        if (cur_index(rw, nr, V_HDR) >= 0) *cur = section_jump(rw, nr, *cur, dir);
        else {
            *cur += dir * JUMP_ROWS;
            *cur = *cur < 0 ? 0 : *cur >= nr ? nr - 1 : *cur;
        }
        pending = false;
        return;
    }
    if (fire & (GFXHOST_PAD_DPAD_UP | GFXHOST_PAD_DPAD_DOWN)) {
        int dir = (fire & GFXHOST_PAD_DPAD_UP) ? -1 : 1;
        *cur = skip_hdr(rw, nr, (*cur + dir + nr) % nr, dir);
        pending = false;
        return;
    }
    if (!(fire & (GFXHOST_PAD_DPAD_LEFT | GFXHOST_PAD_DPAD_RIGHT)) || fixed || v->kind == V_ADV || v->kind == V_HDR || v->kind == V_INFO ||
        (v->kind == V_ITEM && item_text_edit(v->l, v->it))) return;   // (a text item: A only)
    int dir = (fire & GFXHOST_PAD_DPAD_LEFT) ? -1 : 1;
    if (v->kind == V_ROW && v->w->r.type != GFXHOST_MENU_ACTION) {
        int32_t c = row_get(v->w), base = pending ? pend : c;
        pend = step_value(v->w, base, dir);
        pending = pend != c;
    } else if (v->kind == V_ITEM && v->it->type != SETDESC_ACTION) {
        int32_t c = item_get(v), base = pending ? pend : c;
        pend = item_step(v, base, dir);
        pending = pend != c;
    }
}


// The directions (d-pad or left stick) pressed now, or repeating while held
static uint32_t nav_fire(const GfxhostPadState *s) {
    const uint32_t dirs = GFXHOST_PAD_DPAD_UP | GFXHOST_PAD_DPAD_DOWN | GFXHOST_PAD_DPAD_LEFT | GFXHOST_PAD_DPAD_RIGHT;
    uint32_t held = s->buttons & dirs;
    if (s->ly > STICK_NAV) held |= GFXHOST_PAD_DPAD_UP;
    if (s->ly < -STICK_NAV) held |= GFXHOST_PAD_DPAD_DOWN;
    if (s->lx < -STICK_NAV) held |= GFXHOST_PAD_DPAD_LEFT;
    if (s->lx > STICK_NAV) held |= GFXHOST_PAD_DPAD_RIGHT;
    uint32_t edge = held & ~prev_nav, fire = edge;
    prev_nav = held;
    if (edge) rep_bit = edge & (0u - edge), rep_t = s->t_ns + REPEAT_FIRST_NS;   // (the lowest new one repeats)
    else if (rep_bit && (held & rep_bit) && s->t_ns >= rep_t) fire |= rep_bit, rep_t = s->t_ns + REPEAT_NS;
    if (!(held & rep_bit)) rep_bit = 0;
    return fire;
}

static void deadzone(int32_t *x, int32_t *y, int pct) {  // round: inside it rest, the travel outside stretched to full
    float dz = (float)pct / 100.0f;
    if (dz <= 0) return;
    float fx = (float)*x / 32767.0f, fy = (float)*y / 32767.0f, r = sqrtf(fx * fx + fy * fy);
    if (r <= dz) { *x = *y = 0; return; }
    float k = fminf((r - dz) / (1 - dz), 1) / r;
    *x = (int32_t)lroundf(fx * k * 32767), *y = (int32_t)lroundf(fy * k * 32767);
}

// ---- the HDR calibration screen (stage 2; hdr_cal.h, research/hdr-design-20261128.md section 2): opened from the Display
// tab's "Calibrate HDR..." row; the pad drives it (gfxhost__hdr_cal_input), the menu chord (Start, Guide, L3 + R3) closes
// it and the menu without saving, B on its first page goes back to the tab. A on the last page writes displays.ini.
static void cal_publish(void) {
    GfxhostHdrCalPattern p;
    gfxhost__hdr_cal_pattern(&cal, &p);
    gfxhost__hdr_cal_publish(&p);
}
static void cal_open(void) {
    GfxhostHdrNow now;
    gfxhost__hdr_now_get(&now);
    if (now.kind == GFXHOST_HDR_OUT_SDR) { LOG("[hdr-cal] not opened: the output is SDR\n"); return; }
    gfxhost__hdr_cal_begin_os(&cal, now.display, now.have_cal ? &now.cal : NULL, now.os_peak, now.os_black, now.os_paper, now.os_src);
    char b[32], k[32], q[32];
    gfxhost__hdr_cal_text(&cal, 0, b, sizeof b), gfxhost__hdr_cal_text(&cal, 1, k, sizeof k), gfxhost__hdr_cal_text(&cal, 2, q, sizeof q);
    LOG("[hdr-cal] open display=\"%s\" out=%s start black=%s (code %d) peak=%s (code %d) paper=%s src=%s\n", cal.display,
        gfxhost__hdr_kind_name(now.kind), b, cal.black_code, k, cal.peak_code, q, cal.src);
    cal_publish();
}
static void cal_close(const char *why) {
    cal.screen = HDR_CAL_CLOSED;
    cal_publish();
    LOG("[hdr-cal] closed (%s)\n", why);
}
static void cal_nav(uint32_t b, uint32_t press, uint32_t fire) {
    const uint32_t LR = GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK;
    if ((press & (GFXHOST_PAD_START | GFXHOST_PAD_GUIDE)) || ((b & LR) == LR && (press & LR))) { do_close(); return; }
    int before = cal.screen;
    GfxhostHdrCalState was = cal;
    int r = gfxhost__hdr_cal_input(&cal, press, fire);
    if (r == HDR_CAL_CANCEL) { cal_close("B, not saved"); return; }
    if (r == HDR_CAL_SAVE) {
        int e = gfxhost__hdr_cal_store(&was);
        ev_acc |= GFXHOST_MENU_EV_CHANGED;
        cal_close(e ? "save FAILED" : "saved");
        return;
    }
    if (cal.screen != before || cal.black_code != was.black_code || cal.peak_code != was.peak_code || cal.paper != was.paper)
        cal_publish();
}
static void cal_view(MenuView *v) {
    v->cal = cal.screen;
    snprintf(v->cal_title, sizeof v->cal_title, "%s", gfxhost__tr(cal.screen == HDR_CAL_RANGE ? "HDR calibration (1/2)" : "HDR calibration (2/2)"));
    snprintf(v->cal_display, sizeof v->cal_display, "%s", cal.display);
    GfxhostHdrNow now;
    gfxhost__hdr_now_get(&now);
    static const char *const label[3] = {"Black", "Peak", "Paper white"};
    int first = cal.screen == HDR_CAL_RANGE ? 0 : 2, last = cal.screen == HDR_CAL_RANGE ? 1 : 2;
    for (int w = first; w <= last; w++) {
        MenuViewRow *r = &v->rows[v->nrows++];
        r->kind = MV_RANGE, r->mark = ' ';
        snprintf(r->label, sizeof r->label, "%s", gfxhost__tr(label[w]));
        gfxhost__hdr_cal_text(&cal, w, r->value, sizeof r->value);
        r->frac = (int16_t)gfxhost__hdr_cal_frac(&cal, w);
        int row = w == 0 ? 2 : w == 1 ? 1 : 3;   // (the HDR row that overrides this value when it is not Auto)
        if (now.rows[row] > (w == 0 ? -1 : 0)) r->flags |= MV_F_CHANGED;
    }
    v->sel = cal.screen == HDR_CAL_RANGE ? cal.sel : 0;
    if (cal.screen == HDR_CAL_RANGE) {
        snprintf(v->cal_lines[v->cal_nlines++], sizeof v->cal_lines[0], "%s", gfxhost__tr("Lower each value until its logo is gone, then raise it until you can only just see it."));
        snprintf(v->cal_lines[v->cal_nlines++], sizeof v->cal_lines[0], "%s", gfxhost__tr("Monitors with dynamic tone mapping never clip sharply: the light logo fades instead of vanishing."));
        snprintf(v->hints, sizeof v->hints, "%s", gfxhost__tr("Left/Right choose  Up/Down adjust  A next  B back  Y reset"));
    } else {
        snprintf(v->cal_lines[v->cal_nlines++], sizeof v->cal_lines[0], "%s", gfxhost__tr("Raise paper white until menus and white text look as bright as you like. Raise it in a bright room."));
        snprintf(v->hints, sizeof v->hints, "%s", gfxhost__tr("Up/Down adjust  A save  B back  Y reset"));
    }
    if (now.rows[1] > 0 || now.rows[2] >= 0 || now.rows[3] > 0)   // (the per-port override: the port's own non-Auto HDR rows win)
        snprintf(v->cal_lines[v->cal_nlines++], sizeof v->cal_lines[0], "%s", gfxhost__tr("A marked value is set in this game's own settings and overrides the calibration there."));
}
static void dump_cal(const MenuView *v, MenuText *t) {
    memset(t, 0, sizeof *t);
    t->ncols = MENU_TEXT_COLS, t->highlight = -1;
    char line[256];
    put_row(t, "");
    snprintf(line, sizeof line, " %s  [%s]", v->cal_title, v->cal_display), put_row(t, line);
    for (int i = 0; i < v->nrows; i++) {
        const MenuViewRow *r = &v->rows[i];
        snprintf(line, sizeof line, " %c %-*s %s%s", r->mark, gfxhost__utf8_pad(r->label, LABEL_W), r->label, r->value,
                 (r->flags & MV_F_CHANGED) ? " *" : "");
        if (i == v->sel) t->highlight = t->nrows;
        put_row(t, line);
    }
    for (int i = 0; i < v->cal_nlines; i++) snprintf(line, sizeof line, " %s", v->cal_lines[i]), put_row(t, line);
    snprintf(line, sizeof line, " %s", v->hints), put_row(t, line);
    put_row(t, "");
}

uint32_t gfxhost_menu_pad(struct GfxhostInstance *inst, const GfxhostPadState *in, GfxhostMenuOut *out) {
    (void)inst;  // (one menu per process, like the HUD)
    if (!in || !out || in->size < sizeof *in || out->size < sizeof *out) return E_INVALID_;
    GfxhostPadState s = *in;
    s.size = sizeof s;
    if (!s.t_ns) s.t_ns = gfxhost__now_ns();
    pthread_mutex_lock(&mu);
    gfxhost__menu_pad_depth++;   // (text.c: gfxhost_text_run refuses on this thread, the rows' callbacks included)
    lib_init();
    out->open = 0, out->mask_game = 0, out->events = 0;
    out->game = s;
    uint32_t tev = 0;
    bool kb = gfxhost__text_pad(&s, &tev);
    if (tev & GFXHOST_MENU_EV_TEXT_DONE) text_edit_done();   // (a text item's keyboard closed: its answer)
    if (kb) {   // the on-screen keyboard (text.c) has the pad: no chord, no menu navigation
        prev_buttons = s.buttons;
        out->mask_game = 1;
        memset(&out->game, 0, sizeof out->game);
        out->game.size = sizeof out->game, out->game.t_ns = s.t_ns;
        out->open = is_open, out->events = ev_acc | tev, ev_acc = 0;
        gfxhost__menu_pad_depth--;
        pthread_mutex_unlock(&mu);
        return OK_;
    }
    ev_acc |= tev;
    uint32_t pev = 0;
    if (gfxhost__picker_pad(&s, is_open, &pev)) {   // the quick picker (picker.c) is up or opens: no chord, no menu navigation
        prev_buttons = s.buttons;
        out->mask_game = 1;
        memset(&out->game, 0, sizeof out->game);
        out->game.size = sizeof out->game, out->game.t_ns = s.t_ns;
        out->open = is_open, out->events = ev_acc | pev, ev_acc = 0;
        gfxhost__menu_pad_depth--;
        pthread_mutex_unlock(&mu);
        return OK_;
    }
    ev_acc |= pev;
    if (!enabled) { out->events = ev_acc, ev_acc = 0; gfxhost__menu_pad_depth--; pthread_mutex_unlock(&mu); return OK_; }
    uint64_t t = s.t_ns;
    uint32_t b = s.buttons, press = b & ~prev_buttons;
    prev_buttons = b;
    uint32_t scr_keys = gfxhost__ext_screens_keys(b, t, is_open);   // (an outside renderer's screen hotkeys, ext_screens.h)
    int combo = row_get(lib_row[GFXHOST_MENU_ITEM_MENU_COMBO]);
    bool ext = combo == GFXHOST_MENU_COMBO_EXTERNAL;   // (the port's controller layer opens the menu: GUIDE for one feed)
    int32_t hold_ms = row_get(lib_row[GFXHOST_MENU_ITEM_MENU_HOLD_MS]);
    if (hold_ms < 200) hold_ms = 200;
    bool hold_on, bs_on, l3_on;
    gfxhost__menu_combo_chords(combo, &bs_on, &l3_on, &hold_on);
    uint32_t fire = nav_fire(&s);
    feed_t = t;
    if (confirm_armed && t >= confirm_until) { confirm_armed = false; LOG("[menu] not confirmed (timed out)\n"); }
    if (rv_on && t >= rv_until) rv_end(false, "timed out");   // (q11: no answer in REVERT_MS)
    if (sh == 2 && !(b & GFXHOST_PAD_START)) sh = 0;  // (the Start that opened the menu is up again)
    if (!is_open) {
        const char *why = NULL;
        if (press & GFXHOST_PAD_GUIDE) why = "Guide";
        const uint32_t BS = GFXHOST_PAD_BACK | GFXHOST_PAD_START, LR = GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK;
        if (bs_on && (b & BS) == BS && (press & BS)) why = "Back + Start";
        if (l3_on && (b & LR) == LR && (press & LR)) why = "L3 + R3";
        if (hold_on && !latch) {
            if (press & GFXHOST_PAD_START) sh = 1, sh_t0 = t;
            else if (sh == 1 && !(b & GFXHOST_PAD_START)) {
                sh = 0;
                tap_until = t + TAP_NS;
                LOG("[menu] Start tap: replayed to the game\n");
            } else if (sh == 1 && t - sh_t0 >= (uint64_t)hold_ms * 1000000ull) {
                sh = 2;
                if (!why) why = "Start hold";
            }
        } else if (sh == 1) sh = 0;
        if (why) {
            if (sh == 1) sh = 2;  // (a Start that was part of the chord is spent: no tap on its release)
            tap_until = 0;
            do_open(why);
        }
    } else if (cal.screen) {
        cal_nav(b, press, fire);
        peek = false;
    } else {
        nav(press, fire);
        peek = is_open && (b & GFXHOST_PAD_WEST) && !rv_on;   // (v2: hold WEST (Switch Y) to see the game)
    }
    if (latch && !is_open && b == 0) latch = false;
    if (is_open || latch) {
        out->mask_game = 1;
        memset(&out->game, 0, sizeof out->game);
        out->game.size = sizeof out->game, out->game.t_ns = t;
    } else {
        if (hold_on) out->game.buttons &= ~GFXHOST_PAD_START;
        out->game.buttons &= ~scr_keys;
        if (t < tap_until) out->game.buttons |= GFXHOST_PAD_START;
        if (!bound[GFXHOST_MENU_ITEM_STICK_DEADZONE] && !ext) {
            int dz = row_get(lib_row[GFXHOST_MENU_ITEM_STICK_DEADZONE]);
            deadzone(&out->game.lx, &out->game.ly, dz);
            deadzone(&out->game.rx, &out->game.ry, dz);
        }
    }
    out->open = is_open;
    out->events = ev_acc;
    ev_acc = 0;
    if (is_open) build_view();
    gfxhost__menu_visible = is_open;
    gfxhost__menu_pad_depth--;
    pthread_mutex_unlock(&mu);
    return OK_;
}

static bool row_ok(const GfxhostMenuRow *r) {
    if (r->size < sizeof *r || r->type < GFXHOST_MENU_TOGGLE || r->type > GFXHOST_MENU_ACTION) return false;
    if (r->type == GFXHOST_MENU_CHOICE && (!r->choices || !r->choice_count)) return false;
    if (r->type == GFXHOST_MENU_TOGGLE && r->choices && r->choice_count < 2) return false;
    if (r->type == GFXHOST_MENU_RANGE && r->max < r->min) return false;
    return true;
}

uint32_t gfxhost_menu_add_page(struct GfxhostInstance *inst, const char *title, const GfxhostMenuRow *rows, uint32_t n) {
    (void)inst;
    if (!title || !rows) return E_INVALID_;
    if (n > MAX_ROWS) return E_LIMIT_;
    for (uint32_t i = 0; i < n; i++) if (!row_ok(&rows[i])) return E_INVALID_;
    pthread_mutex_lock(&mu);
    if (n_port >= MAX_PORT_PAGES) { pthread_mutex_unlock(&mu); return E_LIMIT_; }
    Page *p = &port_pages[n_port++];
    p->title = strdup(title);
    p->n = n;
    for (uint32_t i = 0; i < n; i++) row_from(&p->rows[i], &rows[i], 0);
    pthread_mutex_unlock(&mu);
    return OK_;
}

uint32_t gfxhost_menu_bind(struct GfxhostInstance *inst, uint32_t item, const GfxhostMenuRow *b) {
    (void)inst;
    if (item < 1 || item >= N_ITEMS || !(KNOWN_ITEMS >> item & 1) || !b || b->size < sizeof *b) return E_INVALID_;
    if (b->choices && !b->choice_count) return E_INVALID_;
    pthread_mutex_lock(&mu);
    binding[item] = *b;
    bound[item] = true;
    if (bind_names[item]) {
        free(bind_names[item]), free(bind_vals[item]);  // (the names themselves: leaked on a re-bind, a few bytes)
        bind_names[item] = NULL, bind_vals[item] = NULL;
    }
    if (b->choices) copy_choices(b, &bind_names[item], &bind_vals[item]);
    binding[item].choices = NULL, binding[item].choice_values = NULL, binding[item].label = NULL, binding[item].unit = NULL;
    apply_binding(item);
    if (item == GFXHOST_MENU_ITEM_VSYNC && gfxhost__present_parse(gfxhost__getenv("NXGLUE_PRESENT")) < 0) {
        // the port's saved choice, for the first swapchain (a bad value: Auto)
        int32_t v = b->value ? *b->value : b->get ? b->get(b->ctx, b->id) : GFXHOST_VSYNC_AUTO;
        gfxhost__present_want = v >= 0 && v <= 4 ? v : GFXHOST_VSYNC_AUTO;
    }
    pthread_mutex_unlock(&mu);
    return OK_;
}

// ---- settings lists (HOST_ABI 12)
static void spage_title(const char *id, char *out, size_t n) {   // "hud_extra" -> "Hud extra"
    snprintf(out, n, "%s", id);
    for (char *c = out; *c; c++) if (*c == '_') *c = ' ';
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
}
static bool id_ok(const char *s, size_t max) {
    if (!s || !(*s >= 'a' && *s <= 'z') || strlen(s) >= max) return false;
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) return false;
    return true;
}
static bool spage_add(const char *id) {   // (an item's page the port did not list: after the listed ones)
    if (spage_find(id) >= 0) return true;
    if (n_spages >= MAX_SPAGES) return false;
    SPage *p = &spages[n_spages++];
    memset(p, 0, sizeof *p);
    snprintf(p->id, sizeof p->id, "%s", id);
    spage_title(id, p->title, sizeof p->title);
    p->max_aud = SETDESC_AUD_PLAYER, p->adv_aud = SETDESC_AUD_ADVANCED;
    return true;
}

uint32_t gfxhost_menu_set_pages(struct GfxhostInstance *inst, const GfxhostMenuPageSpec *pages, uint32_t n) {
    (void)inst;
    if (!pages && n) return E_INVALID_;
    if (n > MAX_SPAGES) return E_LIMIT_;
    for (uint32_t i = 0; i < n; i++) {
        const GfxhostMenuPageSpec *g = &pages[i];
        if (g->size < sizeof *g || !id_ok(g->page, sizeof spages[0].id) || !g->title || !*g->title ||
            strlen(g->title) >= sizeof spages[0].title || g->max_audience > SETDESC_AUD_DEBUG || g->advanced_audience > SETDESC_AUD_DEBUG)
            return E_INVALID_;
    }
    pthread_mutex_lock(&mu);
    SPage old[MAX_SPAGES];
    uint32_t n_old = n_spages;
    memcpy(old, spages, sizeof old);
    n_spages = 0;
    for (uint32_t i = 0; i < n; i++) {   // the port's order
        if (spage_find(pages[i].page) >= 0) continue;
        SPage *p = &spages[n_spages++];
        memset(p, 0, sizeof *p);
        snprintf(p->id, sizeof p->id, "%s", pages[i].page);
        snprintf(p->title, sizeof p->title, "%s", pages[i].title);
        p->max_aud = pages[i].max_audience ? pages[i].max_audience : SETDESC_AUD_PLAYER;
        p->adv_aud = pages[i].advanced_audience ? pages[i].advanced_audience : SETDESC_AUD_ADVANCED;
        if (p->adv_aud < p->max_aud) p->adv_aud = p->max_aud;
        p->flags = pages[i].flags & GFXHOST_MENU_PAGE_RESTORE;
        p->listed = true;
    }
    for (uint32_t i = 0; i < n_old; i++) if (!old[i].listed && spage_find(old[i].id) < 0 && n_spages < MAX_SPAGES) spages[n_spages++] = old[i];
    pthread_mutex_unlock(&mu);
    return OK_;
}

uint32_t gfxhost_menu_add_settings(struct GfxhostInstance *inst, const SetdescList *l) {
    (void)inst;
    if (!l || l->size < SETDESC_LIST_V1_SIZE || l->version != NXGLUE_ABI || !l->get || !l->set || !l->get_text ||
        !l->set_text || !l->state || (l->count && (!l->items || l->item_stride < SETDESC_ITEM_V1_SIZE)))
        return E_INVALID_;
    for (uint32_t i = 0; i < l->count; i++) {
        const SetdescItem *it = SETDESC_ITEM_AT(l, i);
        if (it->size < SETDESC_ITEM_V1_SIZE || it->size > l->item_stride) return E_INVALID_;
        if (it->type == SETDESC_DYNENUM && !l->choices) return E_INVALID_;
        if (it->page && !id_ok(it->page, sizeof spages[0].id)) return E_INVALID_;
    }
    pthread_mutex_lock(&mu);
    uint32_t r = OK_;
    if (n_slists >= MAX_LISTS) r = E_LIMIT_;
    for (uint32_t i = 0; r == OK_ && i < n_slists; i++) if (slists[i] == l) r = E_INVALID_;   // (the same list twice)
    uint32_t keep = n_spages;
    for (uint32_t i = 0; r == OK_ && i < l->count; i++) {
        const SetdescItem *it = SETDESC_ITEM_AT(l, i);
        if (it->page && !spage_add(it->page)) r = E_LIMIT_;
    }
    Snap *sn = r == OK_ ? calloc(l->count ? l->count : 1, sizeof *sn) : NULL;
    if (r == OK_ && !sn) r = E_LIMIT_;
    for (uint32_t i = 0; sn && i < l->count; i++) {   // (r66: the defaults Restore defaults goes back to)
        const SetdescItem *it = SETDESC_ITEM_AT(l, i);
        sn[i].def = it->def;
        if (it->type == SETDESC_DYNENUM) sn[i].text = dup_s(it->def_text ? it->def_text : "");
    }
    if (r == OK_) {
        snaps[n_slists] = sn;
        slists[n_slists++] = l;
        if (l->owner && l->section && !strcmp(l->owner, "gfxhost") && !strcmp(l->section, "video")) video_by_list = true;
        LOG("[menu] settings list %s/%s: %u items\n", l->owner ? l->owner : "?", l->section ? l->section : "?", (unsigned)l->count);
    } else n_spages = keep;
    pthread_mutex_unlock(&mu);
    return r;
}

// ---- the GPU row
void gfxhost__gpu_short_name(const char *full, char *out, size_t n) {
    static const char *const drop[] = {"NVIDIA ", "GeForce ", "Intel(R) ", "Intel ", "AMD ", "(R)", "(TM)"};
    char b[256];
    snprintf(b, sizeof b, "%s", full ? full : "?");
    for (size_t k = 0; k < sizeof drop / sizeof drop[0]; k++)
        for (char *s; (s = strstr(b, drop[k]));) memmove(s, s + strlen(drop[k]), strlen(s + strlen(drop[k])) + 1);
    char *paren = strchr(b, '(');  // (a driver suffix: "AMD Radeon 780M Graphics (RADV PHOENIX)"; "(R)" / "(TM)" gone)
    if (paren && paren > b) *paren = 0;
    size_t l = strlen(b);
    while (l && b[l - 1] == ' ') b[--l] = 0;
    char *g = strstr(b, " Graphics");
    if (l > VALUE_W && g) memmove(g, g + 9, strlen(g + 9) + 1);  // ("Radeon 780M": the row shows 16 characters)
    snprintf(out, n, "%s", b[0] ? b : full ? full : "?");
}

uint32_t gfxhost_menu_gpu_saved(struct GfxhostInstance *inst, const char *sel) {
    (void)inst;
    if (sel && strlen(sel) >= sizeof gpu_saved) return E_INVALID_;
    pthread_mutex_lock(&mu);
    snprintf(gpu_saved, sizeof gpu_saved, "%s", sel && strcmp(sel, "auto") && strcmp(sel, "Auto") ? sel : "");
    pthread_mutex_unlock(&mu);
    return OK_;
}
const char *gfxhost__menu_gpu_saved_sel(void) {
    const char *s = gfxhost__sv_gpu_sel();   // (a port on the settings lists: the gpu item's stored name wins)
    return s ? s : gpu_saved;
}

const char *gfxhost_menu_gpu_name(struct GfxhostInstance *inst, int32_t v) {
    (void)inst;
    return v >= 1 && v <= gpu_n && v <= GPU_MAX ? gpu_full[v - 1] : "auto";
}

void gfxhost__menu_gpu_devices(int n, const char *const *names, int32_t value, bool locked) {
    pthread_mutex_lock(&mu);
    lib_init();
    if (n > GPU_MAX) n = GPU_MAX;
    gpu_n = n < 0 ? 0 : n, gpu_locked = locked;
    for (int i = 0; i < gpu_n; i++) snprintf(gpu_full[i], sizeof gpu_full[i], "%s", names[i] ? names[i] : "?");
    Row *w = lib_row[GFXHOST_MENU_ITEM_GPU];
    if (w) {
        for (uint32_t i = 0; w->names && i < w->r.choice_count; i++) free(w->names[i]);
        free(w->names), free(w->vals);
        w->r.choice_count = (uint32_t)gpu_n + 1;
        w->names = calloc(w->r.choice_count, sizeof *w->names), w->vals = calloc(w->r.choice_count, sizeof *w->vals);
        w->names[0] = strdup("Auto");
        for (int i = 0; i < gpu_n; i++) {
            char s[64];
            gfxhost__gpu_short_name(gpu_full[i], s, sizeof s);
            w->names[i + 1] = strdup(s), w->vals[i + 1] = i + 1;
        }
        w->r.choices = (const char *const *)w->names, w->r.choice_values = w->vals;
        w->r.flags &= ~(GFXHOST_MENU_HIDDEN | GFXHOST_MENU_READONLY);
        if (!bound[GFXHOST_MENU_ITEM_GPU] || gpu_n < 2) w->r.flags |= GFXHOST_MENU_HIDDEN;  // (unbound: nothing would save it)
        if (locked) w->r.flags |= GFXHOST_MENU_READONLY;
        row_set(w, value < 0 || value > gpu_n ? 0 : value);
        w->start_known = false;
    }
    pthread_mutex_unlock(&mu);
    gfxhost__sv_gpu_devices(n, names, value);   // (the [video] list's gpu item; its own lock, after the menu's)
}

void gfxhost__menu_test_reset(void) {
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < n_port; i++) {
        for (uint32_t r = 0; r < port_pages[i].n; r++) row_free(&port_pages[i].rows[r]);
        free(port_pages[i].title);
        memset(&port_pages[i], 0, sizeof port_pages[i]);
    }
    for (int i = 0; i < N_LIB_PAGES; i++) {
        for (uint32_t r = 0; r < lib_pages[i].n; r++) row_free(&lib_pages[i].rows[r]);
        free(lib_pages[i].title);
        memset(&lib_pages[i], 0, sizeof lib_pages[i]);
    }
    n_port = 0, lib_built = false, enabled = -1;
    gpu_saved[0] = 0, gpu_n = -1, gpu_locked = false;
    memset(lib_row, 0, sizeof lib_row), memset(bound, 0, sizeof bound), memset(binding, 0, sizeof binding);
    for (int i = 0; i < N_ITEMS; i++) free(bind_names[i]), free(bind_vals[i]), bind_names[i] = NULL, bind_vals[i] = NULL;
    memset(lib_val, 0, sizeof lib_val);
    is_open = latch = pending = confirm_armed = peek = rv_on = false, confirm_until = feed_t = rv_until = 0;
    memset(&cal, 0, sizeof cal);
    level = 1, cur2 = page_sel = 0, pend = 0, top2 = 0;
    memset(tab_cur, 0, sizeof tab_cur), memset(tab_top, 0, sizeof tab_top);
    memset(&view, 0, sizeof view);
    gfxhost__menu_size = -1, gfxhost__menu_win_w = 0, gfxhost__menu_win_h = 0;
    for (uint32_t i = 0; i < n_slists; i++) {
        for (uint32_t k = 0; snaps[i] && k < slists[i]->count; k++) free(snaps[i][k].text);
        free(snaps[i]), snaps[i] = NULL;
    }
    restore_sp = -1, restore_msg[0][0] = restore_msg[1][0] = 0;
    n_slists = 0, n_spages = 0, video_by_list = false;
    memset(slists, 0, sizeof slists), memset(spages, 0, sizeof spages);
    prev_buttons = prev_nav = rep_bit = 0, rep_t = 0, sh = 0, sh_t0 = tap_until = 0, ev_acc = 0;
    memset(&text, 0, sizeof text);
    gfxhost__menu_visible = 0;
    vsync_env = false, gfxhost__present_want = -1, gfxhost__present_offered = 0, gfxhost__present_cur = -1,
    gfxhost__present_bad = 0;
    pthread_mutex_unlock(&mu);
}
