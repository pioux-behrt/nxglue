// The screen view (include/gfxhost_screen.h, src/nvn/screen_core.c + screen.c): the page copy, navigation (edges,
// repeat, chords, pages, the key / pad de-duplication, mouse hit-test, double-click, wheel), the background placement
// and the layout's fit at 720p, 1080p, 4:3 and 4K with the round-2 art geometry (480x270, safe 72,162 336x102, 4:3
// crop 60..419) and without art, and the calls over a stub frame (no GPU).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfxhost_next.h"
#include "gfxhost_screen.h"
#include "screen_core.h"
#include "shader_prep.h"
#include "menu.h"
#include "ui_font.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- stubs for screen.c (device.c and shader_prep.c in the library)
static int g_draws, g_win_w = 1280, g_win_h = 720;
static ScrLayout g_last;
static ScrStream g_st;            // (the last frame's video background; px NULL: none)
static ScrImage g_img[GFXHOST_SCREEN_IMAGE_MAX];   // (the last frame's row images by slot)
static uint32_t g_n_img;
static bool g_smooth;
bool gfxhost__screen_window_size(int *w, int *h) { *w = g_win_w, *h = g_win_h; return g_win_w > 0; }
bool gfxhost__screen_draw(const uint8_t *bg_px, uint32_t bg_w, uint32_t bg_h, uint32_t bg_frames, uint64_t bg_gen,
                          uint32_t frame, const ScrStream *st, const ScrImage *img, uint32_t n_img, bool smooth,
                          const ScrLayout *lay, const char *shot, int *win_w, int *win_h) {
    (void)bg_px, (void)bg_w, (void)bg_h, (void)bg_frames, (void)bg_gen, (void)frame, (void)shot, (void)win_w, (void)win_h;
    g_st = st ? *st : (ScrStream){0};
    g_n_img = n_img > GFXHOST_SCREEN_IMAGE_MAX ? GFXHOST_SCREEN_IMAGE_MAX : n_img;
    memcpy(g_img, img, g_n_img * sizeof *img);
    g_smooth = smooth;
    g_last = *lay;
    g_draws++;
    return true;
}
void gfxhost__screen_release(void) {}
static int g_prep_runs;
bool shader_prep_run(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel) {
    (void)romfs, (void)cancel;
    g_prep_runs++;
    if (progress) progress(0, 0), progress(3, 10), progress(10, 10);
    return true;
}
static int g_inst_runs, g_inst_rc, g_needed = 1, g_inst_builders;
int shader_prep_install(const char *romfs, int builders, void (*status)(void *ctx, const ShaderPrepStatus *st),
                        int (*cancelled)(void *ctx), void *ctx, const volatile int *cancel) {
    (void)romfs, (void)cancel;
    g_inst_runs++, g_inst_builders = builders;
    ShaderPrepStatus st = {4, 9, 1, 2, 5, 2u << 20, "a.bfsha"};
    if (status) status(ctx, &st);
    if (cancelled && cancelled(ctx)) return 1;
    return g_inst_rc;
}
int shader_prep_needed(void) { return g_needed; }

static const ScrBgGeom ART2 = {480, 270, {72, 162, 336, 102}, 60, 420};

static bool rect_in(GfxhostScreenRect in, GfxhostScreenRect out) {
    return in.x >= out.x && in.y >= out.y && in.x + in.w <= out.x + out.w && in.y + in.h <= out.y + out.h;
}

static void t_place(void) {
    ScrBgPlace p;
    scr_bg_place(&ART2, 1920, 1080, &p);
    CHECK(p.scale == 4 && p.src_x == 0 && p.src_y == 0 && p.src_w == 480 && p.src_h == 270);
    CHECK(p.safe_win.x == 288 && p.safe_win.y == 648 && p.safe_win.w == 1344 && p.safe_win.h == 408);
    scr_bg_place(&ART2, 3840, 2160, &p);
    CHECK(p.scale == 8 && p.src_w == 480 && p.safe_win.w == 336 * 8);
    // 720p: 3x covers (1440x810), moved up so the safe rect's bottom (y 264 * 3 = 792) stays in the window
    scr_bg_place(&ART2, 1280, 720, &p);
    CHECK(p.scale == 3);
    CHECK(p.safe_win.y + p.safe_win.h <= 720 && p.safe_win.h == 306 && p.safe_win.w == 1008);
    CHECK(p.src_x * 3 <= 72 * 3 && (p.src_x + p.src_w) * 3 >= 408 * 3);
    // 4:3 1440x1080: 4x, the crop range exactly
    scr_bg_place(&ART2, 1440, 1080, &p);
    CHECK(p.scale == 4 && p.src_x == 60 && p.src_w == 360);
    // 4:3 1024x768 (3x): centred on the crop range, the safe rect kept
    scr_bg_place(&ART2, 1024, 768, &p);
    CHECK(p.scale == 3 && p.safe_win.w == 1008 && p.safe_win.h == 306);
    // 800x480 (small handheld screen): 2x covers (960x540)
    scr_bg_place(&ART2, 800, 480, &p);
    CHECK(p.scale == 2 && p.safe_win.w == 672 && p.safe_win.y + p.safe_win.h <= 480);
    // any other art: 1920x1080 native, one frame, no safe rect: 1x at 1080p, 2x at 4K
    ScrBgGeom big = {1920, 1080, {0, 0, 0, 0}, 0, 0};
    scr_bg_place(&big, 1920, 1080, &p);
    CHECK(p.scale == 1 && p.safe_win.w == 1920);
    scr_bg_place(&big, 1280, 720, &p);
    CHECK(p.scale == 1 && p.src_x == 320 && p.src_y == 180 && p.src_w == 1280);
    // whole art pixels only
    for (int W = 640; W <= 2600; W += 37) {
        scr_bg_place(&ART2, W, W * 9 / 16, &p);
        CHECK(p.scale >= 1 && p.src_w * p.scale >= W && p.src_h * p.scale >= W * 9 / 16);
    }
}

static GfxhostScreenItem items_welcome[] = {
    {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 10, "Find my game files", NULL, NULL},
    {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 11, "Choose a folder", NULL, NULL},
    {GFXHOST_SCREEN_ITEM_TEXT, 0, 0, 12, "-- more --", NULL, NULL},
    {GFXHOST_SCREEN_ITEM_ACTION, 0, GFXHOST_SCREEN_IF_DISABLED, 13, "Options (disabled)", NULL, NULL},
    {GFXHOST_SCREEN_ITEM_OPTION, 0, GFXHOST_SCREEN_IF_REBUILD, 14, "Build speed", "Auto", "Changes how long the build takes"},
    {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 15, "Quit", NULL, NULL},
};
static const char *body1[] = {"This needs your own copy of the game files. Nothing is uploaded, nothing leaves this device at any point."};

static GfxhostScreenView welcome(uint32_t page, uint32_t layout) {
    return (GfxhostScreenView){.size = sizeof(GfxhostScreenView), .layout = layout, .page = page, .title = "Example Game With Long Title",
                               .body = body1, .n_body = 1, .items = items_welcome, .n_items = 6, .cursor = -1};
}

static GfxhostPadState pad(uint32_t b, uint64_t t) { return (GfxhostPadState){.size = sizeof(GfxhostPadState), .buttons = b, .t_ns = t}; }

static void t_nav(void) {
    static ScrPage p;
    GfxhostScreenView v = welcome(1, GFXHOST_SCREEN_PANEL);
    CHECK(scr_page_copy(&p, &v));
    CHECK(p.n_items == 6 && !strcmp(p.items[4].value, "Auto") && p.items[4].flags == GFXHOST_SCREEN_IF_REBUILD);
    ScrNav n;
    scr_nav_reset(&n, 0);
    scr_nav_page(&n, &p);
    CHECK(n.cursor == 0);
    GfxhostScreenOut o = {.size = sizeof o};
    uint64_t t = 1000000000ull;
    GfxhostPadState s = pad(GFXHOST_PAD_DPAD_DOWN, t);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_MOVE && n.cursor == 1 && o.item == 11);
    // held: no move until 400 ms, then every 110 ms; skips the text and the disabled rows
    t += 200000000ull, s.t_ns = t;
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE && n.cursor == 1);
    t += 210000000ull;
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 4 && o.event == GFXHOST_SCREEN_EV_MOVE);
    t += 50000000ull;
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 4);
    t += 70000000ull;
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 5);
    t += 110000000ull;   // (the end: no wrap)
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 5 && o.event == GFXHOST_SCREEN_EV_NONE);
    // released, up twice: the option row; left / right / A change it
    s = pad(0, t += 1000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_UP, NULL, t += 100000000ull, &o);
    CHECK(n.cursor == 4);
    s = pad(GFXHOST_PAD_DPAD_LEFT, t += 100000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_CHANGE && o.delta == -1 && o.item == 14 && o.index == 4);
    s = pad(0, t += 1000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    s = pad(GFXHOST_PAD_EAST, t += 100000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_CHANGE && o.delta == 1);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t += 1000000ull, &o);   // (held: once)
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_RIGHT, NULL, t += 100000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_CHANGE && o.delta == 1);
    // A on an action
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_HOME, NULL, t += 100000000ull, &o);
    CHECK(n.cursor == 0);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_ENTER, NULL, t += 100000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_ACTIVATE && o.item == 10);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_END, NULL, t += 100000000ull, &o);
    CHECK(n.cursor == 5);
    // B, X, Y, L3+R3, Guide; Start alone nothing; Back+Start only with the flag
    uint32_t bt[] = {GFXHOST_PAD_SOUTH, GFXHOST_PAD_NORTH, GFXHOST_PAD_WEST, GFXHOST_PAD_GUIDE, GFXHOST_PAD_START};
    uint32_t ev[] = {GFXHOST_SCREEN_EV_BACK, GFXHOST_SCREEN_EV_X, GFXHOST_SCREEN_EV_Y, GFXHOST_SCREEN_EV_DETAILS, GFXHOST_SCREEN_EV_NONE};
    for (int i = 0; i < 5; i++) {
        s = pad(bt[i], t += 100000000ull);
        scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
        CHECK(o.event == ev[i]);
        s = pad(0, t += 100000000ull);
        scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    }
    s = pad(GFXHOST_PAD_LSTICK, t += 100000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE);
    s = pad(GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK, t += 30000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_DETAILS);
    s = pad(GFXHOST_PAD_BACK | GFXHOST_PAD_START, t += 100000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE);
    ScrNav nd;
    scr_nav_reset(&nd, GFXHOST_SCREEN_F_BACK_START_QUITS);
    scr_nav_page(&nd, &p);
    scr_nav_input(&nd, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_QUIT);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_QUIT, NULL, t += 1000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_QUIT);
    // the left stick moves like the D-pad
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_HOME, NULL, t += 100000000ull, &o);
    s = pad(0, t += 100000000ull);
    s.ly = -30000;
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 1);
    s.ly = 0;
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t += 1000000ull, &o);
    // a key that mirrors a pad edge within 30 ms is dropped (gptokeyb); after 30 ms it counts
    s = pad(GFXHOST_PAD_DPAD_DOWN, t += 100000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 4);
    scr_nav_input(&n, &p, NULL, &s, GFXHOST_SCREEN_KEY_DOWN, NULL, t += 10000000ull, &o);
    CHECK(n.cursor == 4);
    s = pad(0, t += 1000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_UP, NULL, t += 100000000ull, &o);
    CHECK(n.cursor == 1);
    s = pad(GFXHOST_PAD_DPAD_UP, t += 5000000ull);   // (key first, then the pad's mirror: dropped too)
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 1);
    s = pad(0, t += 1000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    s = pad(GFXHOST_PAD_DPAD_UP, t += 100000000ull);
    scr_nav_input(&n, &p, NULL, &s, 0, NULL, t, &o);
    CHECK(n.cursor == 0);
    // same page id again: the cursor stays; a new id: the view's cursor; V_CURSOR forces it
    n.cursor = 4;
    v.cursor = 1;
    scr_page_copy(&p, &v), scr_nav_page(&n, &p);
    CHECK(n.cursor == 4);
    v.page = 2;
    scr_page_copy(&p, &v), scr_nav_page(&n, &p);
    CHECK(n.cursor == 1);
    v.cursor = 5, v.flags = GFXHOST_SCREEN_V_CURSOR;
    scr_page_copy(&p, &v), scr_nav_page(&n, &p);
    CHECK(n.cursor == 5);
    v.cursor = 2, v.page = 3, v.flags = 0;   // (not selectable: the first that is)
    scr_page_copy(&p, &v), scr_nav_page(&n, &p);
    CHECK(n.cursor == 0);
    // a page without selectable rows
    GfxhostScreenView e = {.size = sizeof e, .page = 9, .title = "Starting..."};
    scr_page_copy(&p, &e), scr_nav_page(&n, &p);
    CHECK(n.cursor == -1);
    scr_nav_input(&n, &p, NULL, NULL, GFXHOST_SCREEN_KEY_DOWN | GFXHOST_SCREEN_KEY_ENTER, NULL, t += 100000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE && o.cursor == -1);
    // bad views
    GfxhostScreenView bad = v;
    bad.layout = 7;
    CHECK(!scr_page_copy(&p, &bad));
    bad = v, bad.size = 8;
    CHECK(!scr_page_copy(&p, &bad));
    CHECK(!scr_page_copy(&p, NULL));
}

// A page fits its box: every text op inside the window and the box, columns within the box
static void fits(const ScrLayout *L, const char *what) {
    int bad = 0;
    for (int i = 0; i < L->nops; i++) {
        const ScrOp *o = &L->ops[i];
        if (o->kind == SCR_OP_TEXT) {
            int w = o->w * gfxhost__ui_cw(UI_FACE_BODY, o->s2), h = 9 * o->s2 / 2;
            if (o->x < 0 || o->y < 0 || o->x + w > L->win_w || o->y + h > L->win_h) bad++;
            if (o->x < L->box.x || o->x + w > L->box.x + L->box.w || o->y + h > L->box.y + L->box.h + 1) bad++;
            if ((int)strlen(o->text) > o->w) bad++;
        }
    }
    if (bad) printf("FAIL %s: %d ops outside (%dx%d, box %d,%d %dx%d, s2 %d)\n", what, bad, L->win_w, L->win_h, L->box.x, L->box.y, L->box.w, L->box.h, L->s2);
    fails += bad != 0;
}

static GfxhostScreenItem big_list[120];
static char big_labels[120][32];

static void t_layout(void) {
    static ScrPage p;
    static ScrLayout L;
    ScrNav n;
    const int res[][2] = {{1280, 720}, {1920, 1080}, {1024, 768}, {1440, 1080}, {3840, 2160}, {800, 480}, {854, 480}};
    for (int r = 0; r < 7; r++) {
        int W = res[r][0], H = res[r][1];
        char what[64];
        // PANEL welcome: inside the safe rect, at text scale 2 or more where the window is 720 or taller
        GfxhostScreenView v = welcome(1, GFXHOST_SCREEN_PANEL);
        scr_page_copy(&p, &v), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
        scr_layout(&p, &n, &ART2, 0, W, H, &L);
        snprintf(what, sizeof what, "panel %dx%d", W, H);
        fits(&L, what);
        if (H >= 720) {
            CHECK(L.layout == GFXHOST_SCREEN_PANEL);
            CHECK(rect_in(L.box, L.bg.safe_win));
            CHECK(L.s2 >= 4 && L.cols >= 40);
        }
        if (W == 1280) CHECK(L.s2 == 4 && L.cols >= 54);
        if (W == 1920) CHECK(L.s2 == 6 && L.cols >= 54);
        if (W == 3840) CHECK(L.s2 >= 12);
        if (H >= 720) CHECK(!L.scrim);
        // the same without art: a centred box
        scr_layout(&p, &n, NULL, 0, W, H, &L);
        snprintf(what, sizeof what, "panel no art %dx%d", W, H);
        fits(&L, what);
        CHECK(!L.have_bg);
        // FULL with a long list: 26 rows, scroll keeps the cursor visible
        for (int i = 0; i < 120; i++) {
            snprintf(big_labels[i], sizeof big_labels[i], "folder %03d", i);
            big_list[i] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ENTRY, i == 7 ? GFXHOST_SCREEN_ICON_GAME : GFXHOST_SCREEN_ICON_FOLDER, 0, 100 + i, big_labels[i], i == 3 ? "USB" : NULL, NULL};
        }
        GfxhostScreenView f = {.size = sizeof f, .layout = GFXHOST_SCREEN_FULL, .page = 5, .title = "Choose the folder with the game files",
                               .path = "/userdata/roms/switch/some/very/long/path/that/does/not/fit/in/sixty/columns/at/all", .items = big_list,
                               .n_items = 120, .cursor = 90};
        scr_page_copy(&p, &f), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
        scr_layout(&p, &n, &ART2, 0, W, H, &L);
        snprintf(what, sizeof what, "full %dx%d", W, H);
        fits(&L, what);
        CHECK(L.layout == GFXHOST_SCREEN_FULL && L.scrim && L.rows == 26);
        CHECK(L.cols == 60 || (L.cols >= 40 && L.s2 >= 4));   // (4:3 and 480p: the columns shrink before the text does)
        if (W >= 1280) CHECK(L.cols == 60);
        CHECK(L.scrim_abgr == 0xB2000000u);   // (700 permille)
        CHECK(n.scroll <= 90 && n.scroll + L.list_rows > 90);
        bool shown = false;
        for (int i = 0; i < L.nlog; i++) if (L.log[i][0] == '*' && strstr(L.log[i], "folder 090")) shown = true;
        CHECK(shown);
        CHECK(L.nhits == L.list_rows);
        if (W == 1280) CHECK(L.s2 == 4);
        if (W == 1920) CHECK(L.s2 == 6);
        if (W == 3840) CHECK(L.s2 >= 12);
        // the path is cut from the left
        CHECK(strstr(L.log[1], "...") == L.log[1] + 1);
    }
    // a PANEL page too big for the safe rect at 1280x720 is drawn FULL
    static const char *many[16];
    for (int i = 0; i < 16; i++) many[i] = "A long line of body text that wraps onto a second line at fifty-four columns for sure.";
    GfxhostScreenView v = welcome(1, GFXHOST_SCREEN_PANEL);
    v.body = many, v.n_body = 8;
    scr_page_copy(&p, &v), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
    scr_layout(&p, &n, &ART2, 0, 1280, 720, &L);
    CHECK(L.layout == GFXHOST_SCREEN_FULL);
    fits(&L, "panel->full");
    // progress block: phase line with the percent, the bar, count / eta / elapsed
    GfxhostScreenProgress g = {.permille = 431, .phase = 2, .n_phases = 4, .phase_label = "Recompiling the game code",
                               .count = "40 of 312 parts", .eta = "about 12 min left", .elapsed_ms = 190000};
    GfxhostScreenItem cancel = {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 1, "Cancel", NULL, NULL};
    GfxhostScreenView b = {.size = sizeof b, .layout = GFXHOST_SCREEN_PANEL, .page = 7, .title = "Setting up", .progress = &g,
                           .items = &cancel, .n_items = 1};
    scr_page_copy(&p, &b), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
    scr_layout(&p, &n, &ART2, 0, 1280, 720, &L);
    fits(&L, "progress 720p");
    CHECK(L.layout == GFXHOST_SCREEN_PANEL);
    bool phase = false, info = false, bar = false;
    for (int i = 0; i < L.nlog; i++) {
        if (strstr(L.log[i], "Step 2 of 4: Recompiling the game code") && strstr(L.log[i], "43%")) phase = true;
        if (strstr(L.log[i], "40 of 312 parts") && strstr(L.log[i], "about 12 min left") && strstr(L.log[i], "elapsed 3:10")) info = true;
        if (strstr(L.log[i], "=====") && strstr(L.log[i], "....")) bar = true;
    }
    CHECK(phase && info && bar);
    if (!(phase && info && bar)) for (int i = 0; i < L.nlog; i++) printf("  |%s\n", L.log[i]);
    int rects = 0;
    for (int i = 0; i < L.nops; i++) rects += L.ops[i].kind == SCR_OP_RECT;
    CHECK(rects >= 4);   // (box, bar edge, track, fill, cursor)
    // option rows: "< value >" on the cursor's row, the help line, the '#' gutter mark
    GfxhostScreenView ov = welcome(8, GFXHOST_SCREEN_FULL);
    ov.cursor = 4;
    scr_page_copy(&p, &ov), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
    scr_layout(&p, &n, &ART2, 0, 1920, 1080, &L);
    bool val = false, help = false;
    for (int i = 0; i < L.nlog; i++) {
        if (L.log[i][0] == '*' && L.log[i][1] == '#' && strstr(L.log[i], "< Auto >")) val = true;
        if (strstr(L.log[i], "Changes how long the build takes")) help = true;
    }
    CHECK(val && help);
    // footers
    char ft[128];
    scr_default_footer(&p, 0, ft, sizeof ft);
    CHECK(strstr(ft, "Left/Right change") != NULL);
    GfxhostScreenView fv = welcome(9, GFXHOST_SCREEN_FULL);
    fv.footer = "X use this folder  Y roots";
    scr_page_copy(&p, &fv), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
    scr_layout(&p, &n, &ART2, 0, 1920, 1080, &L);
    CHECK(!strcmp(L.log[L.nlog - 1] + 1, "X use this folder  Y roots"));
    // wrap and elapsed
    char w[8][SCR_COLS_MAX + 1];
    CHECK(scr_wrap("one two three four five six", 10, w, 8) == 3 && !strcmp(w[0], "one two") && !strcmp(w[2], "five six"));
    CHECK(scr_wrap("/a/very/long/path/without/spaces/at/all", 12, w, 8) >= 3 && strlen(w[0]) <= 12);
    scr_elapsed(3723000, ft, sizeof ft);
    CHECK(!strcmp(ft, "1:02:03"));
}

static void t_mouse(void) {
    static ScrPage p;
    static ScrLayout L;
    ScrNav n;
    GfxhostScreenView v = {.size = sizeof v, .layout = GFXHOST_SCREEN_FULL, .page = 5, .title = "Pick", .items = big_list, .n_items = 120};
    scr_page_copy(&p, &v), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
    scr_layout(&p, &n, &ART2, 0, 1920, 1080, &L);
    CHECK(L.nhits > 5);
    const ScrHit *h3 = &L.hits[3];
    GfxhostScreenPointer m = {.size = sizeof m, .x = h3->x + 10, .y = h3->y + h3->h / 2};
    GfxhostScreenOut o = {.size = sizeof o};
    uint64_t t = 5000000000ull;
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t, &o);   // (hover: the cursor follows)
    CHECK(o.event == GFXHOST_SCREEN_EV_MOVE && n.cursor == h3->index);
    m.buttons = 1;   // one click on an entry: the cursor only
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 10000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE);
    m.buttons = 0;
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    m.buttons = 1;   // the second within 400 ms: open
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 100000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_ACTIVATE && o.item == 100 + h3->index);
    m.buttons = 0;
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    m.buttons = 1;   // a click long after: no double
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 900000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_NONE);
    m.buttons = 0, m.wheel = -2;   // wheel down 2 notches = 6 rows
    int c = n.cursor;
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    CHECK(n.cursor == c + 6 && o.event == GFXHOST_SCREEN_EV_MOVE);
    m.wheel = 0, m.x = -1, m.y = -1, m.text = "/media/usb0/switch dump";
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_TEXT && !strcmp(o.text, "/media/usb0/switch dump"));
    // an action row: one click runs it; an option: left click +1, right click -1
    GfxhostScreenView w = welcome(1, GFXHOST_SCREEN_FULL);
    scr_page_copy(&p, &w), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
    scr_layout(&p, &n, &ART2, 0, 1280, 720, &L);
    const ScrHit *ha = NULL, *ho = NULL;
    for (int i = 0; i < L.nhits; i++) {
        if (L.hits[i].index == 1) ha = &L.hits[i];
        if (L.hits[i].index == 4) ho = &L.hits[i];
    }
    CHECK(ha && ho && L.nhits == 4);   // (the text and the disabled rows are not hit rows)
    if (!ha || !ho) return;
    m = (GfxhostScreenPointer){.size = sizeof m, .x = ha->x + 5, .y = ha->y + 2, .buttons = 1};
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_ACTIVATE && o.item == 11);
    m = (GfxhostScreenPointer){.size = sizeof m, .x = ho->x + 5, .y = ho->y + 2, .buttons = 2};
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_CHANGE && o.delta == -1 && o.item == 14);
    m.buttons = 0;
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    m.buttons = 1;
    scr_nav_input(&n, &p, &L, NULL, 0, &m, t += 50000000ull, &o);
    CHECK(o.event == GFXHOST_SCREEN_EV_CHANGE && o.delta == 1);
}

static void prog(void *ctx, uint64_t done, uint64_t total) { uint64_t *v = ctx; v[0] = done, v[1] = total, v[2]++; }
static GfxhostPrepareStatus g_ist;
static int g_cancel_ask;
static void inst_status(void *ctx, const GfxhostPrepareStatus *st) { (void)ctx; g_ist = *st; }
static int inst_cancelled(void *ctx) { (void)ctx; return g_cancel_ask; }

static void t_calls(void) {
    GfxhostScreenView v = welcome(1, GFXHOST_SCREEN_PANEL);
    GfxhostScreenOut o = {.size = sizeof o};
    CHECK(gfxhost_screen_show(NULL, &v) == GFXHOST_E_BUSY);
    CHECK(gfxhost_screen_input(NULL, NULL, 0, NULL, &o) == GFXHOST_E_BUSY);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_E_BUSY);
    CHECK(gfxhost_screen_begin(NULL, NULL) == GFXHOST_E_INVALID);
    static uint8_t px[4][480 * 270 * 4];
    const uint8_t *fr[4] = {px[0], px[1], px[2], px[3]};
    GfxhostScreenBg bg = {.size = sizeof bg, .w = 480, .h = 270, .n_frames = 4, .frame_ms = 350, .frames = fr,
                          .safe = {72, 162, 336, 102}, .crop43_x0 = 60, .crop43_x1 = 420};
    GfxhostScreenCfg cfg = {.size = sizeof cfg, .bg = &bg};
    GfxhostScreenBg badbg = bg;
    badbg.n_frames = 0;
    cfg.bg = &badbg;
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_E_INVALID);
    badbg = bg, badbg.w = 5000;
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_E_INVALID);
    cfg.bg = &bg;
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK);   // (no page yet: the art alone)
    CHECK(gfxhost_screen_show(NULL, &v) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, "x.png") == GFXHOST_OK && g_draws == 2);
    CHECK(g_last.layout == GFXHOST_SCREEN_PANEL && g_last.bg.scale == 3);
    GfxhostPadState s = pad(GFXHOST_PAD_DPAD_DOWN, 0);
    CHECK(gfxhost_screen_input(NULL, &s, 0, NULL, &o) == GFXHOST_OK && o.event == GFXHOST_SCREEN_EV_MOVE && o.cursor == 1);
    o.size = 4;
    CHECK(gfxhost_screen_input(NULL, &s, 0, NULL, &o) == GFXHOST_E_INVALID);
    o.size = sizeof o;
    v.layout = 9;
    CHECK(gfxhost_screen_show(NULL, &v) == GFXHOST_E_INVALID);
    g_win_w = 0;
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_E_DEVICE);
    g_win_w = 1280;
    CHECK(gfxhost_screen_end(NULL) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_E_BUSY);
    // the video background (HOST_ABI 32): busy without a begin; drawn in place of the art from the next frame, copied
    // tightly packed; the same seq copies nothing; the buffer is made once (no allocation per frame); NULL = the art
    static uint8_t vf[2][64 * 36 * 4 + 64 * 4];
    for (int i = 0; i < (int)sizeof vf[0]; i++) vf[0][i] = (uint8_t)i, vf[1][i] = (uint8_t)(255 - i);
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 64, 36, 64 * 4, 1) == GFXHOST_E_BUSY);
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && !g_st.px);              // (no stream: the art)
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 0, 36, 256, 1) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 64, 36, 255, 1) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 5000, 36, 20000, 1) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 64, 36, 64 * 4 + 16, 1) == GFXHOST_OK);   // (a padded stride: packed on copy)
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && g_st.px && g_st.w == 64 && g_st.h == 36);
    CHECK(!memcmp(g_st.px + 64 * 4 * 5, vf[0] + (64 * 4 + 16) * 5, 64 * 4));
    const uint8_t *buf = g_st.px;
    uint64_t gen = g_st.gen;
    CHECK(gfxhost_screen_bg_stream(NULL, vf[1], 64, 36, 64 * 4 + 16, 1) == GFXHOST_OK);   // (same seq: nothing copied)
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && g_st.gen == gen && g_st.px[0] == vf[0][0]);
    for (uint64_t q = 2; q < 6; q++) {
        CHECK(gfxhost_screen_bg_stream(NULL, vf[q & 1], 64, 36, 64 * 4, q) == GFXHOST_OK);
        CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && g_st.px == buf && g_st.gen > gen && g_st.px[1] == vf[q & 1][1]);
        gen = g_st.gen;
    }
    CHECK(g_last.have_bg && g_last.bg.scale == 3);                                   // (the layout stays the art's)
    CHECK(gfxhost_screen_bg_stream(NULL, NULL, 0, 0, 0, 0) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && !g_st.px);              // (back to the art)
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 64, 36, 64 * 4, 9) == GFXHOST_OK);
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_OK);                           // (a new begin drops the stream)
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && !g_st.px);
    CHECK(gfxhost_screen_end(NULL) == GFXHOST_OK);
    CHECK(gfxhost_screen_bg_stream(NULL, vf[0], 64, 36, 64 * 4, 10) == GFXHOST_E_BUSY);
    // the theme (HOST_ABI 32): the library's menu_theme value alone, Pixel unless it says AAA
    gfxhost__menu_theme = MENU_THEME_AAA;
    CHECK(gfxhost_screen_theme(NULL) == GFXHOST_SCREEN_THEME_AAA);
    gfxhost__menu_theme = MENU_THEME_PIXEL;
    CHECK(gfxhost_screen_theme(NULL) == GFXHOST_SCREEN_THEME_PIXEL);
    // prepare
    uint64_t pv[3] = {0};
    GfxhostPrepareReq rq = {.size = sizeof rq, .kind = GFXHOST_PREPARE_SHADERS, .romfs = "/nowhere/romfs", .ctx = pv};
    CHECK(gfxhost_prepare_run(NULL, &rq, prog, NULL) == GFXHOST_OK && g_prep_runs == 1 && pv[0] == 10 && pv[1] == 10 && pv[2] == 3);
    rq.kind = GFXHOST_PREPARE_TEXTURES;
    CHECK(gfxhost_prepare_run(NULL, &rq, prog, NULL) == GFXHOST_E_UNSUPPORTED);
    rq.kind = GFXHOST_PREPARE_PIPELINES;
    CHECK(gfxhost_prepare_run(NULL, &rq, prog, NULL) == GFXHOST_E_UNSUPPORTED);
    rq.kind = 0;
    CHECK(gfxhost_prepare_run(NULL, &rq, prog, NULL) == GFXHOST_E_INVALID);
    rq.kind = GFXHOST_PREPARE_SHADERS, rq.romfs = NULL;
    CHECK(gfxhost_prepare_run(NULL, &rq, prog, NULL) == GFXHOST_E_INVALID);
    // the install step (owner 12-11): the appended fields, status as the public struct and as progress
    GfxhostPrepareReq iq = {.size = sizeof iq, .kind = GFXHOST_PREPARE_SHADERS, .romfs = "/nowhere/romfs", .ctx = pv,
                            .flags = GFXHOST_PREPARE_F_INSTALL, .builders = 3, .status = inst_status, .cancelled = inst_cancelled};
    pv[2] = 0;
    CHECK(gfxhost_prepare_run(NULL, &iq, prog, NULL) == GFXHOST_OK && g_inst_runs == 1 && g_inst_builders == 3 && g_prep_runs == 1);
    CHECK(g_ist.size == sizeof g_ist && g_ist.done == 4 && g_ist.total == 9 && g_ist.missing == 1 && g_ist.failed == 2 && g_ist.builders == 5);
    CHECK(g_ist.cache_bytes == (2u << 20) && !strcmp(g_ist.archive, "a.bfsha") && pv[0] == 4 && pv[1] == 9 && pv[2] == 1);
    g_cancel_ask = 1;
    CHECK(gfxhost_prepare_run(NULL, &iq, prog, NULL) == GFXHOST_OK && g_inst_runs == 2);   // (stopped: still OK)
    g_cancel_ask = 0, g_inst_rc = -1;
    CHECK(gfxhost_prepare_run(NULL, &iq, prog, NULL) == GFXHOST_E_DEVICE);
    g_inst_rc = 0;
    iq.size = offsetof(GfxhostPrepareReq, builders);   // (an old caller: the install flag needs the appended fields)
    CHECK(gfxhost_prepare_run(NULL, &iq, prog, NULL) == GFXHOST_E_INVALID && g_inst_runs == 3);
    iq.flags = 0;
    CHECK(gfxhost_prepare_run(NULL, &iq, prog, NULL) == GFXHOST_OK && g_prep_runs == 2);   // (the old request: the old run)
    CHECK(gfxhost_prepare_needed(NULL) == 1);
    g_needed = 0;
    CHECK(gfxhost_prepare_needed(NULL) == 0);
    g_needed = -1;
    CHECK(gfxhost_prepare_needed(NULL) == GFXHOST_E_DEVICE);
}

// Setup terse view (owner 11-20, burndown row 93): the engine's terse pages (sys-host setup_core.c, the binder's footer
// with its music hint) stay in the v17d art's safe rect (384x216, safe 58,130 268x81, the sys-host asset) as PANEL at
// 720p and 1080p, text scale 2 or more
static const ScrBgGeom ART17 = {384, 216, {58, 130, 268, 81}, 48, 336};
static void t_terse(void) {
    static ScrPage p;
    static ScrLayout L;
    ScrNav n;
    GfxhostScreenProgress g = {.permille = 431, .phase = 0, .n_phases = 0, .phase_label = "Step 2 of 3: Recompiling the game code",
                               .count = "40 of 312", .eta = "about 12 min left", .elapsed_ms = 190000};
    GfxhostScreenItem cancel[] = {{GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 0, "Cancel", NULL, NULL}};
    GfxhostScreenItem failed[] = {{GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 0, "Try again", NULL, NULL},
                                  {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 1, "Details", NULL, NULL},
                                  {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 2, "Quit", NULL, NULL}};
    GfxhostScreenItem review[] = {{GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 0, "Start", NULL, NULL},
                                  {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 1, "Options", NULL, NULL},
                                  {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 2, "Choose another folder", NULL, NULL},
                                  {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 3, "Quit", NULL, NULL}};
    static const char *fb[] = {"code: the build tool stopped with exit code 2 (u3.c: error: boom)",
                               "Try again, or open the details (X/Tab) for the log."};
    static const char *pb[] = {"Extract it first with your own tools and keys, then choose the folder."};
    static const char *rb[] = {"3 steps, about 25 min, 4.2 GB of disk (rough estimate)"};
    const GfxhostScreenView views[] = {
        {.size = sizeof(GfxhostScreenView), .layout = GFXHOST_SCREEN_PANEL, .page = 8 << 8, .title = "Setting up Example Game With Long Title",
         .items = cancel, .n_items = 1, .progress = &g, .footer = "B: cancel  X/Tab: details  Y music off"},
        {.size = sizeof(GfxhostScreenView), .layout = GFXHOST_SCREEN_PANEL, .page = 11 << 8, .flags = GFXHOST_SCREEN_V_ERROR,
         .title = "Setup failed", .body = fb, .n_body = 2, .items = failed, .n_items = 3, .footer = "A: select  B: back  X/Tab: details  Y music off"},
        {.size = sizeof(GfxhostScreenView), .layout = GFXHOST_SCREEN_PANEL, .page = 5 << 8 | 2, .flags = GFXHOST_SCREEN_V_ERROR,
         .title = "This is a packaged copy", .body = pb, .n_body = 1, .items = failed + 1, .n_items = 2, .footer = "A: select  B: back  X/Tab: details  Y music off"},
        {.size = sizeof(GfxhostScreenView), .layout = GFXHOST_SCREEN_PANEL, .page = 7 << 8, .title = "Ready to set up Example Game With Long Title",
         .body = rb, .n_body = 1, .items = review, .n_items = 4, .footer = "A: select  B: back  X/Tab: details  Y music off"},
    };
    const char *names[] = {"building", "failed", "problem", "review"};
    const int res[][2] = {{1280, 720}, {1920, 1080}};
    for (int r = 0; r < 2; r++)
        for (int i = 0; i < 4; i++) {
            char what[64];
            snprintf(what, sizeof what, "terse %s %dx%d", names[i], res[r][0], res[r][1]);
            scr_page_copy(&p, &views[i]), scr_nav_reset(&n, 0), scr_nav_page(&n, &p);
            scr_layout(&p, &n, &ART17, 0, res[r][0], res[r][1], &L);
            if (L.layout != GFXHOST_SCREEN_PANEL || !rect_in(L.box, L.bg.safe_win) || L.s2 < 4)
                printf("FAIL %s: layout %d s2 %d box %d,%d %dx%d safe %d,%d %dx%d\n", what, L.layout, L.s2, L.box.x, L.box.y, L.box.w,
                       L.box.h, L.bg.safe_win.x, L.bg.safe_win.y, L.bg.safe_win.w, L.bg.safe_win.h), fails++;
            fits(&L, what);
        }
}

// Row images (HOST_ABI 49): the call's checks, the copy (stride packed), replace / free, the slot limit, the view's
// images array (and a view of the earlier size, which has none), the layout's IMAGE op in the icon column, the icon
// as fallback for an id with no image, the theme's filter flag, end and begin dropping them
static const ScrOp *find_image_op(const ScrLayout *L, int n) {
    for (int i = 0; i < L->nops; i++) if (L->ops[i].kind == SCR_OP_IMAGE && n-- == 0) return &L->ops[i];
    return NULL;
}
static void t_images(void) {
    static uint8_t ic[2][32 * 4 * 24 + 64];
    for (int i = 0; i < (int)sizeof ic[0]; i++) ic[0][i] = (uint8_t)i, ic[1][i] = (uint8_t)(i * 7);
    CHECK(gfxhost_screen_image(NULL, 1, ic[0], 32, 24, 128) == GFXHOST_E_BUSY);   // (no begin)
    GfxhostScreenCfg cfg = {.size = sizeof cfg};
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_OK);
    CHECK(gfxhost_screen_image(NULL, 0, ic[0], 32, 24, 128) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_image(NULL, -3, ic[0], 32, 24, 128) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_image(NULL, 1, ic[0], 0, 24, 128) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_image(NULL, 1, ic[0], 32, 0, 128) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_image(NULL, 1, ic[0], 513, 24, 4 * 513) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_image(NULL, 1, ic[0], 32, 24, 127) == GFXHOST_E_INVALID);
    CHECK(gfxhost_screen_image(NULL, 9, NULL, 0, 0, 0) == GFXHOST_OK);          // (freeing an id not kept)
    CHECK(gfxhost_screen_image(NULL, 7, ic[0], 30, 24, 128) == GFXHOST_OK);     // (a padded stride: packed on copy)
    CHECK(gfxhost_screen_image(NULL, 8, ic[1], 32, 24, 128) == GFXHOST_OK);
    GfxhostScreenItem items[] = {{GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_GAME, 0, 70, "Game seven", NULL, NULL},
                                 {GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_GAME, 0, 80, "Game eight", NULL, NULL},
                                 {GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_GAME, 0, 90, "Game nine (no image yet)", NULL, NULL},
                                 {GFXHOST_SCREEN_ITEM_ACTION, 0, 0, 99, "Add game", NULL, NULL}};
    const int32_t ids[] = {7, 8, 9, 0};
    GfxhostScreenView v = {.size = sizeof v, .layout = GFXHOST_SCREEN_FULL, .page = 1, .title = "Games", .items = items,
                           .n_items = 4, .images = ids};
    CHECK(gfxhost_screen_show(NULL, &v) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK);
    int s7 = -1, s8 = -1;
    for (uint32_t k = 0; k < g_n_img; k++) {
        if (g_img[k].px && g_img[k].w == 30) s7 = (int)k;
        if (g_img[k].px && g_img[k].w == 32) s8 = (int)k;
    }
    CHECK(g_n_img == GFXHOST_SCREEN_IMAGE_MAX && s7 >= 0 && s8 >= 0 && s7 != s8);
    CHECK(s7 >= 0 && g_img[s7].h == 24 && !memcmp(g_img[s7].px + 30 * 4 * 5, ic[0] + 128 * 5, 30 * 4) && g_img[s7].gen);
    CHECK(!g_smooth);   // (Pixel: nearest)
    const ScrOp *a = find_image_op(&g_last, 0), *b = find_image_op(&g_last, 1);
    CHECK(a && b && !find_image_op(&g_last, 2));   // (two rows with an image kept; the third keeps its icon)
    if (a && b) {
        CHECK(a->image == s7 + 1 && b->image == s8 + 1 && a->w == a->h && a->w > 0 && b->y > a->y);
        CHECK(a->x > g_last.box.x && a->x + a->w < g_last.box.x + g_last.box.w / 4);   // (the icon column, left of the label)
    }
    // the log rows: "[]" for an image row, the badge for the row whose id has no image
    int saw_img = 0, saw_badge = 0;
    for (int r = 0; r < g_last.nlog; r++) {
        if (strstr(g_last.log[r], "[] Game seven")) saw_img++;
        if (strstr(g_last.log[r], "@  Game nine")) saw_badge++;
    }
    CHECK(saw_img == 1 && saw_badge == 1);
    // the image arrives later: the next frame draws it
    CHECK(gfxhost_screen_image(NULL, 9, ic[1], 16, 16, 64) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && find_image_op(&g_last, 2));
    // replace: new pixels, a new gen, the same slot
    uint64_t gen7 = s7 >= 0 ? g_img[s7].gen : 0;
    CHECK(gfxhost_screen_image(NULL, 7, ic[1], 30, 24, 120) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && s7 >= 0 && g_img[s7].gen != gen7 && g_img[s7].px[1] == ic[1][1]);
    // free: the row goes back to its icon
    CHECK(gfxhost_screen_image(NULL, 8, NULL, 0, 0, 0) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && s8 >= 0 && !g_img[s8].px && !find_image_op(&g_last, 2));
    // the AAA theme: filtered
    gfxhost__menu_theme = MENU_THEME_AAA;
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && g_smooth);
    gfxhost__menu_theme = MENU_THEME_PIXEL;
    // a view of the earlier size (callers built before HOST_ABI 49): accepted, no images
    GfxhostScreenView old = v;
    old.size = GFXHOST_SCREEN_VIEW_SIZE_V22, old.page = 2;
    CHECK(gfxhost_screen_show(NULL, &old) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && !find_image_op(&g_last, 0));
    old.size = GFXHOST_SCREEN_VIEW_SIZE_V22 - 4;
    CHECK(gfxhost_screen_show(NULL, &old) == GFXHOST_E_INVALID);
    // the slot limit
    for (int32_t id = 100; id < 100 + (int32_t)GFXHOST_SCREEN_IMAGE_MAX; id++) {
        uint32_t rc = gfxhost_screen_image(NULL, id, ic[0], 4, 4, 16);
        if (id < 100 + (int32_t)GFXHOST_SCREEN_IMAGE_MAX - 3) CHECK(rc == GFXHOST_OK);   // (ids 7 and 9 hold two slots; 8 was freed)
        else if (id > 100 + (int32_t)GFXHOST_SCREEN_IMAGE_MAX - 3) CHECK(rc == GFXHOST_E_NO_MEMORY);
    }
    CHECK(gfxhost_screen_image(NULL, 7, ic[0], 4, 4, 16) == GFXHOST_OK);   // (a kept id still replaces)
    // end and a new begin drop them all
    CHECK(gfxhost_screen_end(NULL) == GFXHOST_OK);
    CHECK(gfxhost_screen_begin(NULL, &cfg) == GFXHOST_OK);
    CHECK(gfxhost_screen_show(NULL, &v) == GFXHOST_OK);
    CHECK(gfxhost_screen_frame(NULL, NULL) == GFXHOST_OK && !find_image_op(&g_last, 0));
    int kept = 0;
    for (uint32_t k = 0; k < g_n_img; k++) kept += g_img[k].px != NULL;
    CHECK(kept == 0);
    CHECK(gfxhost_screen_end(NULL) == GFXHOST_OK);
}

int main(void) {
    t_place();
    t_nav();
    t_layout();
    t_terse();
    t_mouse();
    t_calls();
    t_images();
    if (fails) { printf("t_core_screen: %d FAILED\n", fails); return 1; }
    printf("t_core_screen: ok\n");
    return 0;
}
