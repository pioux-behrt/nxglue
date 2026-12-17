// The menu's text items (settings_desc SETDESC_F_TEXT_EDIT, 12-06 Player name): A on a STRING item with the flag opens
// the on-screen keyboard (text.c) on its current text and with its max as the character cap; OK goes through the list's
// set_text with ORIGIN_MENU (EV_CHANGED); a cancelled keyboard changes nothing; left / right do nothing; a STRING item
// without the flag stays read-only; Restore defaults puts the default text back. No GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu.h"
#include "gfxhost_menu.h"
#include "gfxhost_text.h"
#include "settings_desc.h"
#include "text.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define MS 1000000ull
static uint64_t now_ms = 1000;
static uint32_t ev_seen;
static GfxhostMenuOut feed(uint32_t b) {
    GfxhostPadState in = {.size = sizeof in, .buttons = b, .t_ns = now_ms * MS};
    GfxhostMenuOut o = {.size = sizeof o};
    CHECK(gfxhost_menu_pad(NULL, &in, &o) == 0);
    ev_seen |= o.events;
    return o;
}
static GfxhostMenuOut tap(uint32_t b) { GfxhostMenuOut o = feed(b); now_ms += 16; feed(0); now_ms += 16; return o; }
static bool hi_has(const char *s) {
    MenuText t;
    return gfxhost__menu_text(&t) && t.highlight >= 0 && strstr(t.rows[t.highlight], s) != NULL;
}
static bool any_has(const char *s) {
    MenuText t;
    if (!gfxhost__menu_text(&t)) return false;
    for (int i = 0; i < MENU_TEXT_ROWS; i++) if (strstr(t.rows[i], s)) return true;
    return false;
}

enum { I_NAME = 1, I_PATH, N_I };
static SetdescItem items[N_I - 1];
static char name[64] = "Player";
static uint32_t sets, last_origin;
static int32_t g_get(void *c, uint32_t id, int32_t *v) { (void)c, (void)id, (void)v; return SETDESC_E_INVALID; }
static int32_t g_set(void *c, uint32_t id, int32_t v, uint32_t o) { (void)c, (void)id, (void)v, (void)o; return SETDESC_E_INVALID; }
static int32_t g_get_text(void *c, uint32_t id, char *b, uint32_t n) {
    (void)c;
    const char *t = id == I_NAME ? name : id == I_PATH ? "/mods" : NULL;
    if (!t) return SETDESC_E_INVALID;
    if (b && n) snprintf(b, n, "%s", t);
    return (int32_t)strlen(t);
}
static int32_t g_set_text(void *c, uint32_t id, const char *t, uint32_t o) {
    (void)c;
    if (id != I_NAME || !t) return SETDESC_E_INVALID;
    snprintf(name, sizeof name, "%s", t);
    sets++, last_origin = o;
    return SETDESC_OK;
}
static int32_t g_state(void *c, uint32_t id, SetdescState *s) {
    (void)c;
    if (id < 1 || id >= N_I || !s || s->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    s->origin = SETDESC_ORIGIN_INI, s->locked = 0, s->pending = 0, s->available = 1, s->reserved = 0;
    return SETDESC_OK;
}
static SetdescList list = {.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "port", .section = "game",
                           .items = items, .count = N_I - 1, .item_stride = sizeof(SetdescItem), .get = g_get, .set = g_set,
                           .get_text = g_get_text, .set_text = g_set_text, .state = g_state};

// open the menu and walk the tabs and rows to the row whose text has s
static bool find_row(const char *s) {
    if (!tap(GFXHOST_PAD_GUIDE).open) return false;
    for (int t = 0; t < 16; t++) {
        if (any_has(s)) {
            for (int r = 0; r < 64 && !hi_has(s); r++) tap(GFXHOST_PAD_DPAD_DOWN);
            return hi_has(s);
        }
        tap(GFXHOST_PAD_RSHOULDER);
    }
    return false;
}
static void close_menu(void) { tap(GFXHOST_PAD_START), feed(0), now_ms += 16; }

int main(void) {
    gfxhost__menu_test_reset();
    gfxhost__text_test_reset();
    items[0] = (SetdescItem){.size = sizeof(SetdescItem), .id = I_NAME, .type = SETDESC_STRING, .flags = SETDESC_F_TEXT_EDIT,
                             .audience = SETDESC_AUD_PLAYER, .order = 1, .key = "user_name", .env = "USER_NAME",
                             .label = "Player name", .page = "game", .help = "the nickname", .max = 10, .def_text = "Player"};
    items[1] = (SetdescItem){.size = sizeof(SetdescItem), .id = I_PATH, .type = SETDESC_STRING, .audience = SETDESC_AUD_PLAYER,
                             .order = 2, .key = "folder", .label = "Mods folder", .page = "game", .help = "a path", .def_text = ""};
    static const GfxhostMenuPageSpec pages[] = {
        {.size = sizeof(GfxhostMenuPageSpec), .page = "game", .title = "Example Game", .flags = GFXHOST_MENU_PAGE_RESTORE}};
    CHECK(gfxhost_menu_set_pages(NULL, pages, 1) == 0);
    CHECK(gfxhost_menu_add_settings(NULL, &list) == 0);

    // A opens the keyboard on the current text; typed text + Return = OK: set_text(ORIGIN_MENU), EV_CHANGED
    CHECK(find_row("Player name"));
    ev_seen = 0;
    tap(GFXHOST_PAD_EAST);
    CHECK(gfxhost_text_poll(NULL, NULL) == GFXHOST_TEXT_OPEN);
    GfxhostTextResult r = {.size = sizeof r};
    CHECK(gfxhost_text_poll(NULL, &r) == GFXHOST_TEXT_OPEN && !strcmp(r.text, "Player"));
    CHECK(gfxhost_text_feed(NULL, "\b\b\b\b\b\bZelda of Hyrule\r") == 0);   // (10 characters at most: "Zelda of H")
    feed(0), now_ms += 16;
    CHECK(sets == 1 && last_origin == SETDESC_ORIGIN_MENU && !strcmp(name, "Zelda of H"));
    CHECK(ev_seen & GFXHOST_MENU_EV_CHANGED);
    feed(0), now_ms += 16;   // (the view of the next round shows the new text)
    CHECK(hi_has("Zelda of H"));
    // a cancelled keyboard changes nothing
    tap(GFXHOST_PAD_EAST);
    CHECK(gfxhost_text_poll(NULL, NULL) == GFXHOST_TEXT_OPEN);
    CHECK(gfxhost_text_cancel(NULL) == 0);
    feed(0), now_ms += 16;
    CHECK(sets == 1 && !strcmp(name, "Zelda of H"));
    // left / right: nothing
    tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
    CHECK(gfxhost_text_poll(NULL, NULL) == GFXHOST_TEXT_OPEN);
    CHECK(gfxhost_text_cancel(NULL) == 0);
    feed(0), now_ms += 16;
    CHECK(sets == 1);
    // a STRING item without the flag stays read-only: A opens nothing
    for (int i = 0; i < 8 && !hi_has("Mods folder"); i++) tap(GFXHOST_PAD_DPAD_DOWN);
    CHECK(hi_has("Mods folder"));
    tap(GFXHOST_PAD_EAST);
    CHECK(gfxhost_text_poll(NULL, NULL) != GFXHOST_TEXT_OPEN);
    // Restore defaults (NORTH twice) puts the default text back
    tap(GFXHOST_PAD_NORTH), tap(GFXHOST_PAD_NORTH);
    CHECK(sets == 2 && !strcmp(name, "Player"));
    close_menu();

    gfxhost__menu_test_reset();
    gfxhost__text_test_reset();
    if (fails) { fprintf(stderr, "t_core_menu_textedit: %d failed\n", fails); return 1; }
    printf("PASS t_core_menu_textedit\n");
    return 0;
}
