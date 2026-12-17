// The quick picker (src/nvn/picker.c, include/gfxhost_picker.h, CONTRACTS §1.44): register's arguments, the hotkey
// (hold = ring, release picks the pointed slot; tap = list), the ring's slots (favourites, then recent, then game order),
// stick pointing, the list (move, page, sorts, favourites, letter filter, typed search, B), items that cannot be picked,
// the saved callback, open from the port, the menu first, the game's masked pad, and the view. Made-up pads and times;
// no GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfxhost_menu.h"
#include "gfxhost_picker.h"
#include "menu.h"
#include "picker.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define MS 1000000ull
static uint64_t now_ms = 1000;
static GfxhostMenuOut feed_s(uint32_t b, int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
    GfxhostPadState in = {.size = sizeof in, .buttons = b, .lx = lx, .ly = ly, .rx = rx, .ry = ry, .t_ns = now_ms * MS};
    GfxhostMenuOut o = {.size = sizeof o};
    CHECK(gfxhost_menu_pad(NULL, &in, &o) == 0);
    return o;
}
static GfxhostMenuOut feed(uint32_t b) { return feed_s(b, 0, 0, 0, 0); }
static void tap(uint32_t b) { feed(b); now_ms += 16; feed(0); now_ms += 16; }

// the port's side: 20 items, names out of game order, item 7 not usable now
static const char *const names[] = {"Water Block", "Old Bed", "Table", "Boulder", "Pot", "Moblin", "Crow", "Zol",
                                    "Ignizol", "Electric Keese", "Bombfish", "Trampoline", "Brazier", "Ghini", "Lynel",
                                    "Peahat", "Spear Moblin", "Sea Urchin", "Cloud", "Wind Cannon"};
#define NITEMS 20
static int n_items = NITEMS, items_calls;
static int32_t picked = -1;
static int picks;
static int32_t saved_favs[8], saved_recent[8];
static uint32_t saved_nfav, saved_nrecent, saves;
static uint32_t items_cb(void *ctx, GfxhostPickerItem *out, uint32_t max) {
    (void)ctx;
    items_calls++;
    CHECK(max == GFXHOST_PICKER_MAX_ITEMS && out[0].size == sizeof out[0]);
    for (int i = 0; i < n_items; i++) {
        out[i].id = 100 + i;
        out[i].order = NITEMS - i;            // (the game's order: the reverse of the list)
        out[i].cost = i % 4 + 1;
        out[i].flags = i == 7 ? GFXHOST_PICKER_ITEM_OFF : 0;
        snprintf(out[i].label, sizeof out[i].label, "%s", names[i]);
    }
    return (uint32_t)n_items;
}
static void select_cb(void *ctx, int32_t id) { (void)ctx; picked = id, picks++; }
static void saved_cb(void *ctx, const int32_t *f, uint32_t nf, const int32_t *r, uint32_t nr) {
    (void)ctx;
    memcpy(saved_favs, f, nf * sizeof *f), saved_nfav = nf;
    memcpy(saved_recent, r, nr * sizeof *r), saved_nrecent = nr;
    saves++;
}
#define HOT (GFXHOST_PAD_BACK | GFXHOST_PAD_RSTICK)
static GfxhostPickerSpec spec(void) {
    static const int32_t favs[] = {103, 110, 103, 999};   // (a repeat is dropped; an id with no item is kept, not shown)
    static const int32_t recent[] = {105};
    GfxhostPickerSpec s = {.size = sizeof s, .title = "Echoes", .hotkey = HOT, .face = GFXHOST_PICKER_RING, .slots = 6,
                           .items = items_cb, .select = select_cb, .saved = saved_cb, .favs = favs, .nfav = 4,
                           .recent = recent, .nrecent = 1};
    return s;
}
static bool view_has(const char *s) {
    PickView v;
    if (!gfxhost__picker_view(&v)) return false;
    for (int r = 0; r < v.nrows; r++) if (strstr(v.rows[r], s)) return true;
    return false;
}
static const char *hl_now(void) {   // the highlighted cells, spaces trimmed
    static char b[PICK_COLS + 1];
    PickView v;
    b[0] = 0;
    if (!gfxhost__picker_view(&v) || v.hl_w <= 0) return b;
    snprintf(b, sizeof b, "%.*s", v.hl_w, v.rows[v.hl_row] + v.hl_col);
    char *p = b;
    while (*p == ' ' || *p == '*' || *p == '-') p++;
    memmove(b, p, strlen(p) + 1);
    for (int i = (int)strlen(b) - 1; i >= 0 && b[i] == ' '; i--) b[i] = 0;
    return b;
}

int main(void) {
    gfxhost__picker_test_reset(), gfxhost__menu_test_reset();
    // ---- arguments
    GfxhostPickerSpec s = spec();
    CHECK(gfxhost_picker_register(NULL, NULL) == 0x100u);
    s.size = 4; CHECK(gfxhost_picker_register(NULL, &s) == 0x100u); s = spec();
    s.items = NULL; CHECK(gfxhost_picker_register(NULL, &s) == 0x100u); s = spec();
    s.select = NULL; CHECK(gfxhost_picker_register(NULL, &s) == 0x100u); s = spec();
    s.face = 2; CHECK(gfxhost_picker_register(NULL, &s) == 0x100u); s = spec();
    s.slots = 3; CHECK(gfxhost_picker_register(NULL, &s) == 0x100u); s = spec();
    s.slots = 9; CHECK(gfxhost_picker_register(NULL, &s) == 0x100u); s = spec();
    CHECK(gfxhost_picker_open(NULL, 0) == 0x108u);
    CHECK(gfxhost_picker_unregister(NULL) == 0x108u);
    CHECK(gfxhost_picker_search(NULL, "a") == 0x108u && gfxhost_picker_search(NULL, NULL) == 0x100u);
    CHECK(gfxhost_picker_register(NULL, &s) == 0);
    CHECK(gfxhost_picker_open(NULL, 5) == 0x100u);

    // ---- no picker without the whole chord; the game gets the pad
    GfxhostMenuOut o = feed(GFXHOST_PAD_BACK);
    CHECK(!o.mask_game && !gfxhost__picker_visible && o.game.buttons == GFXHOST_PAD_BACK);
    feed(0), now_ms += 16;

    // ---- hold: the ring. Slots: favourites 103, 110 (999 has no item), recent 105, then game order (highest index first)
    o = feed(HOT);
    CHECK(gfxhost__picker_visible && o.mask_game && o.game.buttons == 0 && items_calls == 1);
    CHECK(view_has("Echoes") && view_has("*Boulder") && view_has("*Bombfish") && view_has("Moblin") && view_has("point a stick"));
    CHECK(view_has("Wind Cannon") && view_has("Cloud") && view_has("Sea Urchin") && !view_has("Water Block"));   // 6 slots
    now_ms += 300;
    feed_s(HOT, 0, 0, 0, 32000);              // right stick up: slot 0 (Boulder)
    CHECK(!strcmp(hl_now(), "Boulder") && view_has("(4)"));
    feed_s(HOT, 0, 0, 32000, 0);              // right: slot 1 or 2 of 6 (60 deg steps: 90 deg rounds to slot 2)
    CHECK(!strcmp(hl_now(), "Moblin"));
    feed_s(HOT, 0, 0, 0, 0);                  // back to the centre: still pointed
    CHECK(!strcmp(hl_now(), "Moblin"));
    o = feed(0);                              // let go: picks
    CHECK(picked == 105 && picks == 1 && !gfxhost__picker_visible && (o.events & GFXHOST_MENU_EV_PICKED) && o.mask_game);
    CHECK(saves == 1 && saved_nrecent == 1 && saved_recent[0] == 105 && saved_nfav == 3 && saved_favs[0] == 103 && saved_favs[2] == 999);
    o = feed(0);
    CHECK(!o.mask_game);

    // ---- a hold with nothing pointed closes without a pick
    now_ms += 16, feed(HOT), now_ms += 400, feed(0);
    CHECK(!gfxhost__picker_visible && picks == 1);
    feed(0), now_ms += 16;

    // ---- a tap: the list (game order: Wind Cannon first)
    feed(HOT), now_ms += 50, o = feed(0);
    CHECK(gfxhost__picker_visible && o.mask_game && view_has("Sort: Game") && view_has("20 of 20"));
    CHECK(!strncmp(hl_now(), "Wind Cannon", 11));
    tap(GFXHOST_PAD_DPAD_DOWN);
    CHECK(!strncmp(hl_now(), "Cloud", 5));
    tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_UP);   // (wraps to the last)
    CHECK(!strncmp(hl_now(), "Water Block", 11));
    tap(GFXHOST_PAD_DPAD_RIGHT);              // a page stops at the end
    CHECK(!strncmp(hl_now(), "Water Block", 11));
    // held direction repeats: 400 ms, then every 110 ms
    feed(GFXHOST_PAD_DPAD_UP), now_ms += 300, feed(GFXHOST_PAD_DPAD_UP);
    CHECK(!strncmp(hl_now(), "Old Bed", 7));
    now_ms += 120, feed(GFXHOST_PAD_DPAD_UP), now_ms += 120, feed(GFXHOST_PAD_DPAD_UP);
    CHECK(!strncmp(hl_now(), "Boulder", 7));
    feed(0), now_ms += 16;
    // sorts: R = next (Favourites first: Boulder, Bombfish lead)
    tap(GFXHOST_PAD_RSHOULDER);
    CHECK(view_has("Sort: Favourites"));
    tap(GFXHOST_PAD_RSHOULDER);
    CHECK(view_has("Sort: Recent"));
    tap(GFXHOST_PAD_RSHOULDER);
    CHECK(view_has("Sort: Name"));
    tap(GFXHOST_PAD_DPAD_LEFT), tap(GFXHOST_PAD_DPAD_LEFT);   // the top
    CHECK(!strncmp(hl_now(), "Bombfish", 8));
    tap(GFXHOST_PAD_RSHOULDER);
    CHECK(view_has("Sort: Cost"));
    tap(GFXHOST_PAD_RSHOULDER);
    CHECK(view_has("Sort: Game"));
    tap(GFXHOST_PAD_LSHOULDER);
    CHECK(view_has("Sort: Cost"));
    tap(GFXHOST_PAD_RSHOULDER);
    // the letter filter: ZR steps to the first letter some item starts with
    tap(GFXHOST_PAD_RTRIGGER);
    CHECK(view_has("Letter: B") && view_has("3 of 20") && view_has("Bombfish") && !view_has("Cloud"));
    tap(GFXHOST_PAD_LTRIGGER);
    CHECK(view_has("Letter: all") && view_has("20 of 20"));
    tap(GFXHOST_PAD_LTRIGGER);
    CHECK(view_has("Letter: Z") && view_has("1 of 20"));
    tap(GFXHOST_PAD_SOUTH);                   // B clears the letter first
    CHECK(gfxhost__picker_visible && view_has("20 of 20"));
    // typed search (any case), Backspace, Esc
    CHECK(gfxhost_picker_search(NULL, "mob") == 0);
    CHECK(view_has("Search: mob_") && view_has("Moblin") && view_has("Spear Moblin") && !view_has("Cloud"));
    CHECK(gfxhost_picker_search(NULL, "\b\b") == 0 && view_has("Search: m_"));
    CHECK(gfxhost_picker_search(NULL, "\x1b" "zol") == 0 && view_has("Zol") && view_has("Ignizol") && !view_has("Moblin"));
    // favourites: X adds (cap = slots 6), again removes
    saves = 0;
    tap(GFXHOST_PAD_NORTH);                   // the cursor's item (Zol, game order first of the two? Zol order 13, Ignizol 12)
    CHECK(saves == 1 && saved_nfav == 4 && view_has("Added to favourites"));
    tap(GFXHOST_PAD_NORTH);
    CHECK(saves == 2 && saved_nfav == 3 && view_has("Removed from favourites"));
    // an item that cannot be used: no pick, a note
    CHECK(gfxhost_picker_search(NULL, "\x1b" "zol") == 0);
    for (int i = 0; i < 4 && strncmp(hl_now(), "Zol", 3); i++) tap(GFXHOST_PAD_DPAD_DOWN);
    CHECK(!strncmp(hl_now(), "Zol", 3));
    tap(GFXHOST_PAD_EAST);
    CHECK(gfxhost__picker_visible && picks == 1 && view_has("Not available now"));
    // Enter typed: picks the cursor's item at the next feed (Ignizol)
    tap(GFXHOST_PAD_DPAD_DOWN);
    CHECK(!strncmp(hl_now(), "Ignizol", 7));
    CHECK(gfxhost_picker_search(NULL, "\r") == 0);
    o = feed(0);
    CHECK(picked == 108 && picks == 2 && !gfxhost__picker_visible && (o.events & GFXHOST_MENU_EV_PICKED));
    CHECK(saved_nrecent == 2 && saved_recent[0] == 108 && saved_recent[1] == 105);
    now_ms += 16, feed(0);

    // ---- favourites full
    gfxhost_picker_open(NULL, GFXHOST_PICKER_LIST);
    CHECK(gfxhost_picker_open(NULL, GFXHOST_PICKER_LIST) == 0x10Bu);
    feed(0), now_ms += 16;
    CHECK(gfxhost__picker_visible && view_has("Sort: Game"));   // (the sort is kept between opens: L then R above)
    for (int i = 0; i < 3; i++) { tap(GFXHOST_PAD_DPAD_DOWN); tap(GFXHOST_PAD_NORTH); }
    CHECK(saved_nfav == 6);
    tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_NORTH);
    CHECK(saved_nfav == 6 && view_has("Favourites full (6)"));
    // Y: the ring, A picks the pointed slot, d-pad steps round
    tap(GFXHOST_PAD_WEST);
    CHECK(view_has("A: pick"));
    tap(GFXHOST_PAD_EAST);                    // nothing pointed: stays
    CHECK(gfxhost__picker_visible);
    tap(GFXHOST_PAD_DPAD_RIGHT);
    CHECK(!strcmp(hl_now(), "Boulder"));
    tap(GFXHOST_PAD_DPAD_LEFT), tap(GFXHOST_PAD_DPAD_LEFT);
    tap(GFXHOST_PAD_EAST);
    CHECK(picks == 3 && !gfxhost__picker_visible);
    now_ms += 16, feed(0);

    // ---- B closes; the menu comes first; the menu's chord while up is the picker's
    feed(HOT), now_ms += 50, feed(0);
    CHECK(gfxhost__picker_visible);
    tap(GFXHOST_PAD_SOUTH);
    CHECK(!gfxhost__picker_visible && picks == 3);
    tap(GFXHOST_PAD_GUIDE);                   // the menu opens
    MenuView mv;
    CHECK(gfxhost__menu_view(&mv));
    feed(HOT), now_ms += 400;
    CHECK(!gfxhost__picker_visible);          // (no hotkey while the menu is up)
    feed(0), now_ms += 16;
    CHECK(gfxhost_picker_open(NULL, GFXHOST_PICKER_RING) == 0);
    feed(0), now_ms += 16;
    CHECK(!gfxhost__picker_visible && gfxhost_picker_open(NULL, 0) == 0);   // (dropped while the menu is up; may ask again)
    tap(GFXHOST_PAD_GUIDE);                   // the menu closes (the request made while it was up is dropped)
    CHECK(!gfxhost__picker_visible);
    CHECK(gfxhost_picker_open(NULL, GFXHOST_PICKER_RING) == 0);
    feed(0), now_ms += 16;
    CHECK(gfxhost__picker_visible && view_has("A: pick"));
    tap(GFXHOST_PAD_SOUTH);
    now_ms += 16, feed(0);

    // ---- no items: nothing opens; unregister stops the hotkey
    n_items = 0;
    feed(HOT), now_ms += 16, feed(0);
    CHECK(!gfxhost__picker_visible);
    n_items = NITEMS;
    CHECK(gfxhost_picker_unregister(NULL) == 0);
    o = feed(HOT);
    CHECK(!gfxhost__picker_visible && o.game.buttons == HOT);
    feed(0);

    gfxhost__picker_test_reset(), gfxhost__menu_test_reset();
    if (fails) { fprintf(stderr, "t_core_picker: %d failure(s)\n", fails); return 1; }
    printf("t_core_picker: ok\n");
    return 0;
}
