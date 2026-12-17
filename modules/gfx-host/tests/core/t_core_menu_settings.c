// The menu's settings rows (gfxhost_menu_add_settings / gfxhost_menu_set_pages, CONTRACTS §1.17 r36 + §1.20): text
// goldens of whole menu snapshots (tests/core/golden/menu_*.txt) with a fake port list and the library's own [video]
// list, driven by a scripted pad: page order, shared pages, unlisted pages, the Advanced sub-list, debug rows,
// scrolling, the lock mark and its "set by" footer, the restart mark and footer, hidden rows, a dynamic list that
// changes while the menu is up, fixed-point values, long UTF-8 device names; then GFXHOST_MENU_COMBO_EXTERNAL.
// MENU_GOLDEN_UPDATE=1 rewrites the goldens (review the diff). No GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu.h"
#include "gfxhost_menu.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "gfxhost_settings.h"
#include "temporal.h"
#include "host.h"
#include "gfxhost_passes.h"
#include "pass_rules.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define MS 1000000ull
static uint64_t now_ms = 1000;
static GfxhostMenuOut feed_s(uint32_t b, int32_t lx) {
    GfxhostPadState in = {.size = sizeof in, .buttons = b, .lx = lx, .t_ns = now_ms * MS};
    GfxhostMenuOut o = {.size = sizeof o};
    CHECK(gfxhost_menu_pad(NULL, &in, &o) == 0);
    return o;
}
static GfxhostMenuOut feed(uint32_t b) { return feed_s(b, 0); }
static GfxhostMenuOut tap(uint32_t b) { GfxhostMenuOut o = feed(b); now_ms += 16; feed(0); now_ms += 16; return o; }
static void taps(uint32_t b, int n) { for (int i = 0; i < n; i++) tap(b); }

// ---- goldens: the snapshot's rows, trailing spaces cut, the highlighted row marked '>' in column 0
static void snap_text(char *out, size_t n) {
    MenuText t;
    out[0] = 0;
    if (!gfxhost__menu_text(&t)) { snprintf(out, n, "(closed)\n"); return; }
    for (int r = 0; r < t.nrows; r++) {
        char row[MENU_TEXT_COLS + 2];
        snprintf(row, sizeof row, "%s", t.rows[r]);
        size_t l = strlen(row);
        while (l && row[l - 1] == ' ') row[--l] = 0;
        snprintf(out + strlen(out), n - strlen(out), "%c%s\n", r == t.highlight ? '>' : '|', row);
    }
}
static int f_ao_on;   // (a port's ao pass-rule rows, as pass_rules.c binds them: settings_video.c gfxhost__sv_ao_bind)
static void f_ao_set(int on) { f_ao_on = on; }
static int f_ao_get(void) { return f_ao_on; }
static void golden(const char *name) {
    char got[8192], path[128], want[8192];
    snap_text(got, sizeof got);
    snprintf(path, sizeof path, "tests/core/golden/menu_%s.txt", name);
    if (getenv("MENU_GOLDEN_UPDATE")) {
        FILE *f = fopen(path, "w");
        if (!f) { fprintf(stderr, "FAIL cannot write %s\n", path); fails++; return; }
        fputs(got, f), fclose(f);
        printf("updated %s\n", path);
        return;
    }
    FILE *f = fopen(path, "r");
    size_t k = f ? fread(want, 1, sizeof want - 1, f) : 0;
    if (f) fclose(f);
    want[k] = 0;
    if (strcmp(got, want)) {
        fprintf(stderr, "FAIL golden %s differs (MENU_GOLDEN_UPDATE=1 to rewrite). Got:\n%s", path, got);
        fails++;
    }
}
static bool text_has(const char *s) {
    char t[8192];
    snap_text(t, sizeof t);
    return strstr(t, s) != NULL;
}
static bool hi_has(const char *s) {   // the highlighted row
    MenuText t;
    return gfxhost__menu_text(&t) && t.highlight >= 0 && strstr(t.rows[t.highlight], s) != NULL;
}

// ---- a fake port list: section "game", every type, plus rows for the shared, unlisted and scrolling pages
enum { F_MOVIE = 1, F_VOLUME, F_LANG, F_OUTPUT, F_FONT, F_QUIT, F_ADV, F_DBG, F_HIDDEN, F_LOCKED, F_GDRS, F_MANY0 };
#define N_MANY 40
#define N_F (F_MANY0 + N_MANY)
static const SetdescChoice lang_ch[] = {{0, "Auto", "auto"}, {1, "English", "en"}, {2, "Japanese", "ja"}, {3, "French", "fr"}};
static SetdescItem f_items[N_F - 1];
static int32_t f_val[N_F], f_eff[N_F];
static uint32_t f_gen = 1, f_sets, f_last_origin;
static int f_ndev = 2;
static char f_out[160] = "";
static const char *const dev_full[] = {"Speakers (Realtek(R) Audio)", "Kopfh\xc3\xb6rer \xe2\x80\x93 USB Audio Device with a very long name",
                                       "HDMI 2"};
static char many_labels[N_MANY][24];

static void f_build(void) {
    memset(f_items, 0, sizeof f_items);
    int k = 0;
#define IT(i_, t_, fl_, aud_, ord_, key_, env_, lab_, page_) \
    f_items[k++] = (SetdescItem){.size = sizeof(SetdescItem), .id = (i_), .type = (t_), .flags = (fl_), .audience = (aud_), \
                                 .order = (ord_), .key = (key_), .env = (env_), .label = (lab_), .page = (page_), .help = "a test row"}
    IT(F_MOVIE, SETDESC_BOOL, 0, SETDESC_AUD_PLAYER, 10, "movie_audio", "MOVIE_AUDIO", "Movie audio", "game");
    IT(F_VOLUME, SETDESC_INT, 0, SETDESC_AUD_PLAYER, 20, "volume", "VOLUME", "Volume", "audio");
    f_items[k - 1].min = 0, f_items[k - 1].max = 200, f_items[k - 1].step = 5, f_items[k - 1].scale = 100, f_items[k - 1].def = 100;
    IT(F_LANG, SETDESC_ENUM, SETDESC_F_RESTART, SETDESC_AUD_PLAYER, 30, "language", "LANGUAGE", "Language", "game");
    f_items[k - 1].choices = lang_ch, f_items[k - 1].choice_count = 4;
    IT(F_OUTPUT, SETDESC_DYNENUM, 0, SETDESC_AUD_PLAYER, 10, "audio_device", "AUDIO_DEVICE", "Audio output", "audio");
    f_items[k - 1].def_text = "";
    IT(F_FONT, SETDESC_STRING, SETDESC_F_RESTART, SETDESC_AUD_PLAYER, 40, "font", "FONT", "Font file", "game");
    f_items[k - 1].def_text = "/usr/share/fonts/x.ttf";
    IT(F_QUIT, SETDESC_ACTION, SETDESC_F_NO_PERSIST, SETDESC_AUD_PLAYER, 90, "reset_camera", NULL, "Reset camera", "game");
    IT(F_ADV, SETDESC_BOOL, SETDESC_F_RESTART | SETDESC_F_REBUILD, SETDESC_AUD_ADVANCED, 50, "frame_skip", "FRAME_SKIP", "Frame skip", "game");
    IT(F_DBG, SETDESC_BOOL, 0, SETDESC_AUD_DEBUG, 60, "trace_calls", "TRACE_CALLS", "Trace guest calls", "game");
    IT(F_HIDDEN, SETDESC_BOOL, 0, SETDESC_AUD_PLAYER, 15, "pointer", "POINTER", "Pointer", "game");
    IT(F_LOCKED, SETDESC_BOOL, 0, SETDESC_AUD_PLAYER, 15, "borderless", "BORDERLESS", "Borderless", "display");
    IT(F_GDRS, SETDESC_BOOL, SETDESC_F_RESTART, SETDESC_AUD_PLAYER, 25, "game_dynamic_resolution", "GAME_DRS", "Game's dynamic resolution", "game");
    for (int i = 0; i < N_MANY; i++) {
        snprintf(many_labels[i], sizeof many_labels[i], "Row %02d", i + 1);
        static char keys[N_MANY][16];
        snprintf(keys[i], sizeof keys[i], "many_%02d", i + 1);
        IT(F_MANY0 + i, SETDESC_INT, 0, SETDESC_AUD_PLAYER, (uint32_t)i, keys[i], NULL, many_labels[i], "many");
        f_items[k - 1].min = 0, f_items[k - 1].max = 10, f_items[k - 1].step = 1;
    }
#undef IT
    memset(f_val, 0, sizeof f_val);
    f_val[F_VOLUME] = 100, f_val[F_LOCKED] = 1;
    memcpy(f_eff, f_val, sizeof f_eff);
    f_ndev = 2, f_out[0] = 0, f_sets = 0;
}
static const SetdescItem *f_item(uint32_t id) { return id >= 1 && id < N_F ? &f_items[id - 1] : NULL; }
static int32_t f_get(void *c, uint32_t id, int32_t *v) {
    (void)c;
    const SetdescItem *it = f_item(id);
    if (!it || !v || it->type == SETDESC_STRING) return SETDESC_E_INVALID;
    if (id == F_OUTPUT) {
        *v = -1;
        if (!f_out[0]) *v = 0;
        for (int k = 0; k < f_ndev; k++) if (!strcmp(f_out, dev_full[k])) *v = k + 1;
        return SETDESC_OK;
    }
    *v = it->type == SETDESC_ACTION ? 0 : f_val[id];
    return SETDESC_OK;
}
static int32_t f_set(void *c, uint32_t id, int32_t v, uint32_t origin) {
    (void)c;
    const SetdescItem *it = f_item(id);
    if (!it) return SETDESC_E_INVALID;
    f_sets++, f_last_origin = origin;
    if (id == F_LOCKED) return SETDESC_E_LOCKED;
    if (id == F_OUTPUT) {
        if (v < 0 || v > f_ndev) return SETDESC_E_RANGE;
        snprintf(f_out, sizeof f_out, "%s", v ? dev_full[v - 1] : "");
        return SETDESC_PENDING;
    }
    f_val[id] = v;
    return SETDESC_PENDING;
}
static int32_t f_get_text(void *c, uint32_t id, char *b, uint32_t n) {
    (void)c;
    const SetdescItem *it = f_item(id);
    if (!it) return SETDESC_E_INVALID;
    const char *s = id == F_OUTPUT ? f_out : id == F_FONT ? it->def_text : "x";
    if (n) snprintf(b, n, "%s", s);
    return (int32_t)strlen(s);
}
static int32_t f_set_text(void *c, uint32_t id, const char *t, uint32_t o) { (void)c, (void)id, (void)t, (void)o; return SETDESC_E_RANGE; }
static int32_t f_state(void *c, uint32_t id, SetdescState *s) {
    (void)c;
    const SetdescItem *it = f_item(id);
    if (!it || !s || s->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    s->origin = id == F_LOCKED ? SETDESC_ORIGIN_ENV : SETDESC_ORIGIN_INI;
    s->locked = id == F_LOCKED;
    s->pending = (it->flags & SETDESC_F_RESTART) && it->type != SETDESC_STRING && f_val[id] != f_eff[id];
    s->available = id != F_HIDDEN;
    s->reserved = 0;
    return SETDESC_OK;
}
static int32_t f_choices(void *c, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)c;
    if (id != F_OUTPUT || !n) return SETDESC_E_INVALID;
    uint32_t cnt = (uint32_t)f_ndev + 1;
    for (uint32_t k = 0; k < cnt && k < cap; k++) {
        memset(&out[k], 0, sizeof out[k]);
        out[k].value = (int32_t)k;
        snprintf(out[k].label, sizeof out[k].label, "%s", k ? dev_full[k - 1] : "System default");
        snprintf(out[k].text, sizeof out[k].text, "%s", k ? dev_full[k - 1] : "");
    }
    *n = cnt;
    return SETDESC_OK;
}
static uint32_t f_generation(void *c) { (void)c; return f_gen; }
static SetdescList f_list = {.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "port", .section = "game",
                             .items = f_items, .count = N_F - 1, .item_stride = sizeof(SetdescItem), .get = f_get, .set = f_set,
                             .get_text = f_get_text, .set_text = f_set_text, .state = f_state, .choices = f_choices,
                             .generation = f_generation};

static bool tab_is(const char *t) {   // v2: the active tab, "[Title]" in the dump's tab strip
    char b[64];
    snprintf(b, sizeof b, "[%s]", t);
    return text_has(b);
}
static void goto_tab(const char *t) { for (int i = 0; i < 16 && !tab_is(t); i++) tap(GFXHOST_PAD_RSHOULDER); CHECK(tab_is(t)); }
static void open_tab(const char *t) {   // v2: no page list; open, then R to the tab
    CHECK(tap(GFXHOST_PAD_GUIDE).open);
    goto_tab(t);
}
static void close_menu(void) { tap(GFXHOST_PAD_START), feed(0), now_ms += 16; }

int main(void) {
    gfxhost__menu_test_reset();
    gfxhost__sv_test_reset();
    f_build();
    // ---- argument checks
    {
        GfxhostMenuPageSpec bad = {.size = 4, .page = "display", .title = "Display"};
        CHECK(gfxhost_menu_set_pages(NULL, &bad, 1) == 0x100u);
        bad.size = sizeof bad, bad.page = "Display";
        CHECK(gfxhost_menu_set_pages(NULL, &bad, 1) == 0x100u);
        CHECK(gfxhost_menu_set_pages(NULL, NULL, 1) == 0x100u && gfxhost_menu_set_pages(NULL, NULL, 0) == 0);
        CHECK(gfxhost_menu_add_settings(NULL, NULL) == 0x100u);
        SetdescList v2 = f_list;
        v2.version = NXGLUE_ABI + 1;   // any other version is refused
        CHECK(gfxhost_menu_add_settings(NULL, &v2) == 0x100u);
        SetdescList nostate = f_list;
        nostate.state = NULL;
        CHECK(gfxhost_menu_add_settings(NULL, &nostate) == 0x100u);
    }
    // ---- the port's page order; the library's [video] list and the port's list share "display"; "audio" and "many"
    // are not listed (titled from their ids, after the listed ones); debug rows in the game page's Advanced list
    static const GfxhostMenuPageSpec pages[] = {
        {.size = sizeof(GfxhostMenuPageSpec), .page = "game", .title = "Example Game", .advanced_audience = SETDESC_AUD_DEBUG},
        {.size = sizeof(GfxhostMenuPageSpec), .page = "display", .title = "Display"},
        {.size = sizeof(GfxhostMenuPageSpec), .page = "debug", .title = "Debug"},
    };
    CHECK(gfxhost_menu_set_pages(NULL, pages, 3) == 0);
    const SetdescList *video[1];
    uint32_t nl = 0;
    CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
    CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
    CHECK(gfxhost_menu_add_settings(NULL, &f_list) == 0);
    CHECK(gfxhost_menu_add_settings(NULL, &f_list) == 0x100u);   // (the same list twice)
    tap(GFXHOST_PAD_GUIDE);
    golden("top");   // stage 1 tabs: Display, Graphics, Audio, Controls, Gameplay (the port's pages as sections), Accessibility, About
    close_menu();

    // ---- Example Game (a section of Gameplay, then Many's): BOOL, restart ENUM, read-only STRING, ACTION, hidden row,
    // the tab's one Advanced entry
    open_tab("Gameplay");
    golden("game");
    taps(GFXHOST_PAD_DPAD_DOWN, 2);   // Language (restart; Pointer is hidden: available 0)
    tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_DPAD_RIGHT);
    golden("game_pending");   // < Japanese > [A]
    uint32_t s0 = f_sets;
    tap(GFXHOST_PAD_EAST);
    CHECK(f_sets == s0 + 1 && f_last_origin == SETDESC_ORIGIN_MENU && f_val[F_LANG] == 2);
    golden("game_restart");   // r45: * Language, footer "Restart to apply: *Language"
    taps(GFXHOST_PAD_DPAD_UP, 3);   // Advanced > (the tab's last row: up past the Example Game header wraps to it)
    tap(GFXHOST_PAD_EAST);
    golden("game_advanced");   // # Frame skip (advanced, rebuild), Trace guest calls (debug: advanced_audience 3)
    tap(GFXHOST_PAD_EAST);   // A on a BOOL: flips
    CHECK(f_val[F_ADV] == 1);
    tap(GFXHOST_PAD_SOUTH);
    CHECK(tab_is("Gameplay") && !text_has("> Advanced") && hi_has("Advanced >"));
    CHECK(text_has(" Restart to apply: *Language, #Frame skip"));   // (r45: the Advanced list's rows count too)
    tap(GFXHOST_PAD_EAST);   // v2: a tab switch leaves the sub-list; back, the page's cursor is where it was
    CHECK(text_has("> Advanced"));
    tap(GFXHOST_PAD_RSHOULDER);
    CHECK(tab_is("Accessibility") && !text_has("> Advanced"));
    tap(GFXHOST_PAD_LSHOULDER);
    CHECK(tab_is("Gameplay") && !text_has("> Advanced") && hi_has("Advanced >"));
    close_menu();

    // ---- Display: the [video] items (r40: the library Fullscreen first, order 5; its Screen section) next to the
    // port's locked Borderless row; legacy library rows retired. Stage 1: the resolution and image sections are on
    // Graphics, the Text size row on Accessibility
    open_tab("Display");
    golden("display");
    taps(GFXHOST_PAD_DPAD_DOWN, 4);   // Borderless (the port's, no section: after the library's Screen rows)
    golden("display_locked");   // " lock", footer "Locked: set by <PORT>_BORDERLESS"
    tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
    CHECK(f_val[F_LOCKED] == 1);
    goto_tab("Graphics");
    golden("graphics");
    // Quality preset Ultra (owner 12-01, generic-ao): a port with an ao pass rule (a fake bind) on a desktop GPU shows the
    // Ambient occlusion row (Image section); Ultra = High + Native. Back to Game and unbound after.
    gfxhost__sv_ao_bind(f_ao_set, f_ao_get);
    gfxhost__sv_ao_device(false);
    feed(0), now_ms += 16;
    taps(GFXHOST_PAD_DPAD_RIGHT, 2), tap(GFXHOST_PAD_EAST);   // Game -> High -> Ultra
    CHECK(f_ao_on == 1 && text_has("Ultra"));
    golden("graphics_ultra");
    taps(GFXHOST_PAD_DPAD_LEFT, 2), tap(GFXHOST_PAD_EAST);    // Ultra -> High -> Game
    CHECK(f_ao_on == 0);
    gfxhost__sv_ao_bind(NULL, NULL);
    feed(0), now_ms += 16;
    goto_tab("Accessibility");
    golden("access");
    close_menu();

    // ---- Audio (unlisted): fixed-point INT, a DYNENUM with a long UTF-8 name, the list changing while open
    open_tab("Audio");
    tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // Audio output: the USB headset
    golden("audio");
    f_ndev = 1, f_gen++;   // the headset is unplugged: the stored name is no choice now
    feed(0), now_ms += 16;
    golden("audio_unplugged");
    tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_DPAD_LEFT), tap(GFXHOST_PAD_EAST);   // Volume 1.00 -> 0.95
    CHECK(f_val[F_VOLUME] == 95 && text_has("0.95"));
    close_menu();

    // ---- Many (unlisted, 40 rows; Gameplay's second section): scrolling
    open_tab("Gameplay");
    tap(GFXHOST_PAD_LTRIGGER);   // (stage 1: from Advanced >, where the cursor was left, LT: the Many section's first row)
    golden("many_top");
    taps(GFXHOST_PAD_DPAD_DOWN, 30);
    golden("many_scrolled");
    tap(GFXHOST_PAD_DPAD_UP);   // (wraps from the first: the last row)
    close_menu();

    // ---- Debug (a section of About): the library's HUD rows from the [video] list
    open_tab("About");
    golden("debug");
    close_menu();

    // ---- COMBO_EXTERNAL: no chord, no Start hold, no deadzone, the Controls rows hidden; Guide still opens
    {
        int32_t combo = GFXHOST_MENU_COMBO_EXTERNAL;
        GfxhostMenuRow b = {.size = sizeof b, .value = &combo};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_MENU_COMBO, &b) == 0);
        GfxhostMenuOut o = feed(GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK);
        CHECK(!o.open && o.game.buttons == (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK));
        feed(0), now_ms += 16;
        o = feed(GFXHOST_PAD_START);   // (Start reaches the game: no hold detection)
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_START);
        now_ms += 2000;
        o = feed(GFXHOST_PAD_START);
        CHECK(!o.open);
        feed(0), now_ms += 16;
        o = feed_s(0, 3000);   // (a small stick value passes: no deadzone)
        CHECK(o.game.lx == 3000);
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        golden("external_top");   // no Controls tab (the Display tab, where the menu was closed)
        close_menu();
    }
    // ---- r66 Restore defaults: a page with GFXHOST_MENU_PAGE_RESTORE ends with the row (confirm twice); it sets the
    // page's and its Advanced list's items back to the defaults copied at add_settings, never actions, STRING items,
    // hidden, debug-only (above advanced_audience) or other pages' items; it lists the restart / rebuild rows it changed
    gfxhost__menu_test_reset();
    gfxhost__sv_test_reset();
    f_build();
    {
        static const GfxhostMenuPageSpec rp[] = {
            {.size = sizeof(GfxhostMenuPageSpec), .page = "game", .title = "Game", .flags = GFXHOST_MENU_PAGE_RESTORE},
            {.size = sizeof(GfxhostMenuPageSpec), .page = "audio", .title = "Audio", .flags = GFXHOST_MENU_PAGE_RESTORE},
        };
        CHECK(gfxhost_menu_set_pages(NULL, rp, 2) == 0);
        CHECK(gfxhost_menu_add_settings(NULL, &f_list) == 0);
        f_val[F_MOVIE] = 1, f_val[F_LANG] = 2, f_val[F_ADV] = 1, f_val[F_GDRS] = 1, f_val[F_DBG] = 1, f_val[F_HIDDEN] = 1;
        f_val[F_VOLUME] = 50;
        snprintf(f_out, sizeof f_out, "%s", dev_full[0]);
        open_tab("Gameplay");
        CHECK(text_has(" -- Game") && !text_has("Defaults restored"));   // (stage 1: one Restore defaults row for the tab)
        tap(GFXHOST_PAD_DPAD_UP);   // (wraps past the Game header: the last row)
        CHECK(hi_has("Restore defaults"));
        tap(GFXHOST_PAD_EAST);
        CHECK(f_val[F_LANG] == 2 && hi_has("Press again to confirm"));
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_DOWN);   // (moving away cancels)
        tap(GFXHOST_PAD_EAST);
        CHECK(f_val[F_LANG] == 2 && hi_has("Press again to confirm"));
        tap(GFXHOST_PAD_EAST);
        CHECK(f_val[F_MOVIE] == 0 && f_val[F_LANG] == 0 && f_val[F_ADV] == 0 && f_val[F_GDRS] == 0);
        CHECK(f_val[F_DBG] == 1 && f_val[F_HIDDEN] == 1 && f_val[F_VOLUME] == 50 && f_val[F_QUIT] == 0);
        CHECK(f_last_origin == SETDESC_ORIGIN_MENU && !strcmp(f_out, dev_full[0]));
        CHECK(text_has(" Defaults restored: 4 changed"));
        CHECK(text_has(" Restart needed: *Language, #Frame skip, *Game's"));
        tap(GFXHOST_PAD_EAST), tap(GFXHOST_PAD_EAST);   // again: nothing left to change
        CHECK(text_has(" Defaults restored: 0 changed") && !text_has("Restart needed"));
        goto_tab("Audio");   // (v2: the lines go with the tab)
        CHECK(!text_has("Defaults restored"));
        // Audio: the INT goes back; the DYNENUM's set_text refuses. v2: NORTH goes to the row and arms it, NORTH confirms
        CHECK(hi_has("Audio output"));
        tap(GFXHOST_PAD_NORTH);
        CHECK(hi_has("Restore defaults") && hi_has("Press again to confirm") && f_val[F_VOLUME] == 50);
        tap(GFXHOST_PAD_NORTH);
        CHECK(f_val[F_VOLUME] == 100 && text_has(" Defaults restored: 1 changed") && !text_has("Restart needed"));
        goto_tab("Display");   // Display: not flagged (NORTH does nothing)
        CHECK(text_has("Borderless") && !text_has("Restore defaults"));
        tap(GFXHOST_PAD_NORTH);
        CHECK(!text_has("Press again"));
        close_menu();
    }
    // ---- the temporal upscaler row on a GPU where it is unavailable (asr-menu-gate F1): a saved ON value waits for no
    // restart (none applies it there), so no "Restart to apply" footer; the same value on a GPU that can: the footer
    gfxhost__menu_test_reset();
    gfxhost__sv_test_reset();
    gfxhost__temporal_test_reset();
    {
        GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
        CHECK(gfxhost__temporal_enable(&t) == 1);
        gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
        gfxhost__sv_device_facts(true);   // (after the start: a saved change waits for the restart)
        CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
        CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
        uint32_t tid = 0;
        for (uint32_t k = 0; k < video[0]->count; k++) {
            const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
            if (!strcmp(it->key, "upscaler_temporal")) tid = it->id;
        }
        CHECK(tid && video[0]->set(video[0]->ctx, tid, 1, SETDESC_ORIGIN_MENU) == SETDESC_PENDING);   // (saved: ASR Quality)
        SetdescState st = {.size = sizeof st};
        CHECK(video[0]->state(video[0]->ctx, tid, &st) == SETDESC_OK && st.pending && st.available);
        open_tab("Graphics");
        CHECK(text_has("Temporal upscaler") && text_has("Unavailable") && !text_has("Restart to apply"));
        close_menu();
        gfxhost__temporal_gpu(GFXHOST__TCLASS_DESKTOP);   // (a GPU that can: the saved value waits for the restart)
        open_tab("Graphics");
        CHECK(text_has("Temporal upscaler") && !text_has("Unavailable") && text_has("Restart to apply: *Temporal upscaler"));
        close_menu();
    }
    // ---- F3: an ini Arm ASR Performance on a Mali GPU is HIDDEN (ini only): the row shows it by name (in effect, no
    // "Unavailable", no restart footer); ini Quality there is UNAVAILABLE (the row says so)
    gfxhost__menu_test_reset();
    gfxhost__sv_test_reset();
    gfxhost__temporal_test_reset();
    {
        GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
        CHECK(gfxhost__temporal_enable(&t) == 1);
        CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
        uint32_t tid = 0;
        for (uint32_t k = 0; k < video[0]->count; k++) {
            const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
            if (!strcmp(it->key, "upscaler_temporal")) tid = it->id;
        }
        CHECK(tid && video[0]->set_text(video[0]->ctx, tid, "performance", SETDESC_ORIGIN_INI) == SETDESC_PENDING);   // (before the start)
        gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
        gfxhost__sv_device_facts(false);
        CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
        open_tab("Graphics");
        CHECK(text_has("Temporal upscaler") && text_has("ASR Performance") && !text_has("Unavailable") && !text_has("Restart to apply"));
        close_menu();
    }
    gfxhost__menu_test_reset();
    gfxhost__sv_test_reset();
    gfxhost__temporal_test_reset();
    {
        GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
        CHECK(gfxhost__temporal_enable(&t) == 1);
        CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
        uint32_t tid = 0;
        for (uint32_t k = 0; k < video[0]->count; k++) {
            const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
            if (!strcmp(it->key, "upscaler_temporal")) tid = it->id;
        }
        CHECK(tid && video[0]->set_text(video[0]->ctx, tid, "quality", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
        gfxhost__sv_device_facts(false);
        CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
        open_tab("Graphics");
        CHECK(text_has("Temporal upscaler") && text_has("Unavailable"));
        close_menu();
    }
    // ---- the default auto (owner 11-30 sgsr2-1129-fu1): nothing set, a Mali GPU: the row shows Auto (SGSR2 Quality), the
    // render-size row Auto (Preset ratio), no restart footer; a desktop GPU: Auto (Off) and Auto (Resolution row)
    for (int pass = 0; pass < 2; pass++) {
        // (the test menu is 56 columns wide: the value column cuts a long value to 16 characters, so the checks match the cut text)
        gfxhost__menu_test_reset();
        gfxhost__sv_test_reset();
        gfxhost__temporal_test_reset();
        GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
        CHECK(gfxhost__temporal_enable(&t) == 1);
        CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
        gfxhost__temporal_gpu(pass ? GFXHOST__TCLASS_DESKTOP : GFXHOST__TCLASS_MALI);
        gfxhost__sv_device_facts(false);
        CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
        open_tab("Graphics");
        if (!pass) CHECK(text_has("Temporal upscaler") && text_has("Auto (SGSR2 Qual") && text_has("Auto (Preset rat") && !text_has("Restart to apply"));
        else CHECK(text_has("Temporal upscaler") && text_has("Auto (Off)") && text_has("Auto (Resolution") && !text_has("SGSR2"));
        close_menu();
    }
    // ---- r88 effect classes with a Native value (owner 12-01 oss-shaders q5): the port's Effects page (gfxhost_pass_rows
    // through gfxhost_menu_add_page, a section of Gameplay): Effects, Bloom a toggle, Ambient occlusion Off / Game /
    // Native, Game upscaling Game / Native (the game's upscale cannot be removed); Native on the upscale row switches the
    // master to Custom and saves fx_game_upscale=native
    {
        gfxhost__menu_test_reset();
        gfxhost__sv_test_reset();
        gfxhost__pr_reset();
        CHECK(gfxhost_pass_set_rules(NULL, "bl\tBloom\thash:4a\tauto\ton\tbloom\n"
                                           "aon\tOur AO\thash:2a\tao\ton\tssao,native\n"
                                           "aog\tGame AO\thash:2b\tone\ton\tssao\n"
                                           "up\tGame upscale\thash:1a\tup\ton\tgame_upscale,native\n") == 4);
        gfxhost__pr_set_ready();
        GfxhostMenuRow fx[8];
        uint32_t nfx = gfxhost_pass_rows(NULL, fx, 8);
        CHECK(nfx == 4 && gfxhost_menu_add_page(NULL, "Effects", fx, nfx) == 0);
        open_tab("Gameplay");
        golden("effects_native");
        taps(GFXHOST_PAD_DPAD_DOWN, 3);   // Game upscaling
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // Game -> Native
        golden("effects_native_set");
        CHECK(!strcmp(gfxhost_pass_effects(NULL), "fx=custom,fx_game_upscale=native") && gfxhost_pass_fx(NULL, -1) == GFXHOST_PASS_FX_CUSTOM);
        close_menu();
        gfxhost__pr_reset();
    }
    gfxhost__temporal_test_reset();
    gfxhost__menu_test_reset();
    gfxhost__sv_test_reset();
    if (fails) { fprintf(stderr, "t_core_menu_settings: %d failed\n", fails); return 1; }
    printf("PASS t_core_menu_settings\n");
    return 0;
}
