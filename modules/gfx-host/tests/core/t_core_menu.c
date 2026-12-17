// The in-game menu's pure part (src/nvn/menu.c, CONTRACTS §1.17): the combos (Guide, Back + Start, L3 + R3, the Start
// hold and its replayed tap), the game's masked pad, pages of rows, navigation, pending values, restart marks (r45:
// the gutter, the legend, the "Restart to apply" footer, rebuild rows), Quit.
// Made-up pads and times; no GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfxhost_menu.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "menu.h"
#include "ui_font.h"

#include "hud_text.h"
extern int gfxhost__hud_mode, gfxhost__hud_size, gfxhost__hud_corner;  // (hud_text.c)

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define MS 1000000ull
static uint64_t now_ms = 1000;
static GfxhostMenuOut feed_s(uint32_t b, int32_t lx, int32_t ly) {
    GfxhostPadState in = {.size = sizeof in, .buttons = b, .lx = lx, .ly = ly, .t_ns = now_ms * MS};
    GfxhostMenuOut o = {.size = sizeof o};
    CHECK(gfxhost_menu_pad(NULL, &in, &o) == 0);
    return o;
}
static GfxhostMenuOut feed(uint32_t b) { return feed_s(b, 0, 0); }
static GfxhostMenuOut hold(uint32_t b, uint64_t ms) {  // b held for ms, a call every 16 ms; the last call's result
    GfxhostMenuOut o = feed(b);
    for (uint64_t t = 16; t <= ms; t += 16) now_ms += 16, o = feed(b);
    return o;
}
static GfxhostMenuOut tap(uint32_t b) { GfxhostMenuOut o = feed(b); now_ms += 16; feed(0); now_ms += 16; return o; }
static bool text_has(const char *s) {
    MenuText t;
    if (!gfxhost__menu_text(&t)) return false;
    for (int r = 0; r < t.nrows; r++) if (strstr(t.rows[r], s)) return true;
    return false;
}
static int text_count(const char *s) {   // rows of the menu's text that have s
    MenuText t;
    int n = 0;
    if (!gfxhost__menu_text(&t)) return 0;
    for (int r = 0; r < t.nrows; r++) n += strstr(t.rows[r], s) != NULL;
    return n;
}
static bool hi_has(const char *s) {  // the highlighted row
    MenuText t;
    return gfxhost__menu_text(&t) && t.highlight >= 0 && strstr(t.rows[t.highlight], s) != NULL;
}

static bool tab_is(const char *t) {   // the active tab: "[Title]" in the dump's tab strip
    char b[64];
    snprintf(b, sizeof b, "[%s]", t);
    return text_has(b);
}
static void goto_tab(const char *t) { for (int i = 0; i < 16 && !tab_is(t); i++) tap(GFXHOST_PAD_RSHOULDER); }

static int32_t v_toggle, v_choice = 10, v_range = 30, applied, applied_id, applied_v, action_runs, quit_runs;
static void on_apply(void *ctx, int32_t id, int32_t v) { (void)ctx; applied++, applied_id = id, applied_v = v; }
static void on_action(void *ctx, int32_t id, int32_t v) { (void)ctx, (void)id, (void)v; action_runs++; }
static void on_quit(void *ctx, int32_t id, int32_t v) { (void)ctx, (void)id, (void)v; quit_runs++; }
static int32_t g_combo;

static void add_test_page(void) {
    static const char *const names[] = {"Ten", "Twenty", "Thirty"};
    static const int32_t vals[] = {10, 20, 30};
    GfxhostMenuRow rows[4] = {
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 1, .label = "Toggle row", .value = &v_toggle, .apply = on_apply},
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_CHOICE, .id = 2, .label = "Choice row", .choices = names,
         .choice_values = vals, .choice_count = 3, .value = &v_choice, .apply = on_apply},
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_RANGE, .flags = GFXHOST_MENU_RESTART, .id = 3, .label = "Range row",
         .min = 0, .max = 40, .step = 5, .unit = "%", .value = &v_range, .apply = on_apply},
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_ACTION, .id = 4, .label = "Action row", .apply = on_action},
    };
    CHECK(gfxhost_menu_add_page(NULL, "Test", rows, 4) == 0);
}

int main(void) {
    unsetenv("GFXHOST_MENU"), unsetenv("GFXHOST_MENU_COMBO"), unsetenv("NXGLUE_HUD");
    // ---- arguments
    {
        GfxhostPadState in = {.size = sizeof in};
        GfxhostMenuOut o = {.size = sizeof o};
        CHECK(gfxhost_menu_pad(NULL, NULL, &o) == 0x100u && gfxhost_menu_pad(NULL, &in, NULL) == 0x100u);
        in.size = 8;
        CHECK(gfxhost_menu_pad(NULL, &in, &o) == 0x100u);
        GfxhostMenuRow bad = {.size = sizeof bad, .type = GFXHOST_MENU_CHOICE, .label = "no choices"};
        CHECK(gfxhost_menu_add_page(NULL, "Bad", &bad, 1) == 0x100u);
        bad.type = 9;
        CHECK(gfxhost_menu_add_page(NULL, "Bad", &bad, 1) == 0x100u);
        GfxhostMenuRow r = {.size = sizeof r, .type = GFXHOST_MENU_RANGE, .min = 5, .max = 1};
        CHECK(gfxhost_menu_add_page(NULL, "Bad", &r, 1) == 0x100u);
        CHECK(gfxhost_menu_bind(NULL, 0, &r) == 0x100u && gfxhost_menu_bind(NULL, 11, &r) == 0x100u);
        GfxhostMenuRow many[25];
        memset(many, 0, sizeof many);
        CHECK(gfxhost_menu_add_page(NULL, "Many", many, 25) == 0x113u);
    }
    gfxhost__menu_test_reset();

    // ---- default combo (both): Start never reaches the game pressed; a short press is replayed as a 50 ms tap
    {
        GfxhostMenuOut o = feed(GFXHOST_PAD_EAST);
        CHECK(!o.open && !o.mask_game && o.game.buttons == GFXHOST_PAD_EAST);
        now_ms += 16;
        o = hold(GFXHOST_PAD_START, 300);
        CHECK(!o.open && !(o.game.buttons & GFXHOST_PAD_START));
        now_ms += 16;
        o = feed(0);   // released after 300 ms: the tap
        CHECK(!o.open && (o.game.buttons & GFXHOST_PAD_START));
        now_ms += 32;
        CHECK(feed(0).game.buttons & GFXHOST_PAD_START);
        now_ms += 32;  // 64 ms after the release: over
        CHECK(!(feed(0).game.buttons & GFXHOST_PAD_START));
    }
    // ---- a Start hold opens the menu at menu_hold_ms (800), the game gets nothing; no tap on the release
    {
        now_ms += 100;
        GfxhostMenuOut o = hold(GFXHOST_PAD_START | GFXHOST_PAD_WEST, 700);
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_WEST);
        o = hold(GFXHOST_PAD_START | GFXHOST_PAD_WEST, 120);
        CHECK(o.open && o.mask_game && o.game.buttons == 0 && o.game.lx == 0);
        CHECK(tab_is("Display") && hi_has("Vsync") && text_has("Test") == false);   // (v2: no page list; the first tab)
        now_ms += 16;
        o = feed(0);
        CHECK(o.open && o.events == 0 && o.game.buttons == 0);
        now_ms += 100;
        o = feed(0);
        CHECK(o.open);
        // close with B (south): the game stays masked while B is held, then gets its input back
        o = feed(GFXHOST_PAD_SOUTH);
        CHECK(!o.open && o.mask_game && (o.events & GFXHOST_MENU_EV_CLOSED) && gfxhost__menu_visible == 0);
        now_ms += 16;
        o = feed(GFXHOST_PAD_SOUTH | GFXHOST_PAD_EAST);
        CHECK(o.mask_game && o.game.buttons == 0);
        now_ms += 16;
        o = feed(0);
        CHECK(!o.mask_game);
        now_ms += 16;
        CHECK(feed(GFXHOST_PAD_EAST).game.buttons == GFXHOST_PAD_EAST);
        now_ms += 16, feed(0), now_ms += 16;
    }
    // ---- r40 default (both = L3 + R3 and the Start hold): Back + Start does NOT open it (the Batocera / ROCKNIX exit
    // chord); its Start is the hold's, a short press reaches the game as the tap. L3 + R3 opens it; Guide toggles it
    {
        GfxhostMenuOut o = feed(GFXHOST_PAD_BACK);
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_BACK);
        now_ms += 16;
        o = feed(GFXHOST_PAD_BACK | GFXHOST_PAD_START);
        CHECK(!o.open && !(o.events & GFXHOST_MENU_EV_OPENED) && o.game.buttons == GFXHOST_PAD_BACK);
        now_ms += 16;
        o = feed(GFXHOST_PAD_BACK | GFXHOST_PAD_START);
        CHECK(!o.open);
        now_ms += 16;
        o = feed(0);   // released within the hold time: Start is the game's tap, the menu stays shut
        CHECK(!o.open && (o.game.buttons & GFXHOST_PAD_START));
        now_ms += 100;
        o = feed(0);
        CHECK(!o.open && !(o.game.buttons & GFXHOST_PAD_START));
        now_ms += 16;
        o = feed(GFXHOST_PAD_LSTICK);
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_LSTICK);
        now_ms += 16;
        o = feed(GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK);
        CHECK(o.open);
        now_ms += 16, feed(0), now_ms += 16;
        CHECK(!tap(GFXHOST_PAD_GUIDE).open);
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        CHECK(!tap(GFXHOST_PAD_GUIDE).open);
        feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();

    // ---- r40 parsing and chords: both = l3_r3_hold (no Back + Start); all = r38's both; back_start opt-in
    {
        CHECK(gfxhost__menu_parse_combo(NULL) == GFXHOST_MENU_COMBO_L3R3_HOLD && gfxhost__menu_parse_combo("") == 4);
        CHECK(gfxhost__menu_parse_combo("both") == 0 && gfxhost__menu_parse_combo("back_start") == 1);
        CHECK(gfxhost__menu_parse_combo("l3_r3") == 2 && gfxhost__menu_parse_combo("start_hold") == 3);
        CHECK(gfxhost__menu_parse_combo("l3_r3_hold") == 4 && gfxhost__menu_parse_combo("external") == 5);
        CHECK(gfxhost__menu_parse_combo("all") == GFXHOST_MENU_COMBO_ALL && gfxhost__menu_parse_combo("6") == 6);
        CHECK(gfxhost__menu_parse_combo("4") == 4 && gfxhost__menu_parse_combo("7") == 4 && gfxhost__menu_parse_combo("bogus") == 4);
        static const struct { int v; bool bs, l3, hold; } want[] = {
            {0, false, true, true}, {1, true, false, false}, {2, false, true, false}, {3, false, false, true},
            {4, false, true, true}, {5, false, false, false}, {6, true, true, true}, {-1, false, true, true}, {99, false, true, true}};
        for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
            bool bs = !want[i].bs, l3 = !want[i].l3, hold = !want[i].hold;
            gfxhost__menu_combo_chords(want[i].v, &bs, &l3, &hold);
            if (bs != want[i].bs || l3 != want[i].l3 || hold != want[i].hold)
                fprintf(stderr, "FAIL chords(%d): bs %d l3 %d hold %d\n", want[i].v, bs, l3, hold), fails++;
        }
    }
    // ---- GFXHOST_MENU_COMBO=all: Back + Start opens it again (no tap); the Start hold still does
    {
        setenv("GFXHOST_MENU_COMBO", "all", 1);
        now_ms += 100;
        GfxhostMenuOut o = feed(GFXHOST_PAD_BACK);
        now_ms += 16;
        o = feed(GFXHOST_PAD_BACK | GFXHOST_PAD_START);
        CHECK(o.open && (o.events & GFXHOST_MENU_EV_OPENED));
        now_ms += 16;
        o = feed(0);   // (the Start was the chord's: no tap)
        CHECK(o.open);
        now_ms += 16;
        o = tap(GFXHOST_PAD_START);
        CHECK(!o.open);
        o = feed(0);
        CHECK(!o.mask_game && !(o.game.buttons & GFXHOST_PAD_START));
        now_ms += 100;
        o = hold(GFXHOST_PAD_START, 900);
        CHECK(o.open);
        now_ms += 16, feed(0), now_ms += 16;
        CHECK(!tap(GFXHOST_PAD_GUIDE).open);
        feed(0), now_ms += 16;
        unsetenv("GFXHOST_MENU_COMBO");
    }
    gfxhost__menu_test_reset();
    // ---- GFXHOST_MENU_COMBO=back_start (opt-in): Back + Start opens it; Start is the game's at once (no hold)
    {
        setenv("GFXHOST_MENU_COMBO", "back_start", 1);
        now_ms += 100;
        GfxhostMenuOut o = feed(GFXHOST_PAD_START);
        CHECK(!o.open && (o.game.buttons & GFXHOST_PAD_START));
        now_ms += 16;
        o = feed(GFXHOST_PAD_START | GFXHOST_PAD_BACK);
        CHECK(o.open);
        now_ms += 16, feed(0), now_ms += 16;
        CHECK(!tap(GFXHOST_PAD_GUIDE).open);
        feed(0), now_ms += 16;
        o = feed(GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK);
        CHECK(!o.open);
        now_ms += 16, feed(0), now_ms += 16;
        unsetenv("GFXHOST_MENU_COMBO");
    }
    gfxhost__menu_test_reset();

    // ---- a port's binding of the combo: l3_r3 only; Start then passes to the game as it is
    {
        GfxhostMenuRow b = {.size = sizeof b, .value = &g_combo, .apply = on_apply, .id = 77};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_MENU_COMBO, &b) == 0);
        g_combo = GFXHOST_MENU_COMBO_L3_R3;
        GfxhostMenuOut o = hold(GFXHOST_PAD_START, 1200);
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_START);
        now_ms += 16;
        o = feed(GFXHOST_PAD_START | GFXHOST_PAD_BACK);
        CHECK(!o.open);
        now_ms += 16, feed(0), now_ms += 16;
        o = feed(GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK);
        CHECK(o.open);
        now_ms += 16, feed(0), now_ms += 16;
        // the Controls page shows the bound value; changing it writes the port's int and runs its apply
        CHECK(tab_is("Display"));                // (the Vsync row is shown unbound)
        goto_tab("Controls");
        CHECK(tab_is("Controls") && hi_has("Menu button") && hi_has("L3 + R3"));
        tap(GFXHOST_PAD_DPAD_RIGHT);
        CHECK(hi_has("< Hold Start >") && hi_has("[A]") && g_combo == GFXHOST_MENU_COMBO_L3_R3);
        applied = 0;
        tap(GFXHOST_PAD_EAST);
        CHECK(g_combo == GFXHOST_MENU_COMBO_START_HOLD && applied == 1 && applied_id == 77 && applied_v == 3);
        CHECK(hi_has("Hold Start") && !hi_has("[A]"));
        CHECK(!tap(GFXHOST_PAD_START).open);   // (closes; Start now the hold's)
        GfxhostMenuOut c = feed(0);
        CHECK(!(c.game.buttons & GFXHOST_PAD_START));
        now_ms += 16;
        c = hold(GFXHOST_PAD_START, 900);
        CHECK(c.open);
        now_ms += 16, feed(0), now_ms += 16;
        tap(GFXHOST_PAD_GUIDE), feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();

    // ---- pages and rows (stage 1): fixed tabs, the port's page a section of Gameplay, the library's legacy rows on
    // Display / Graphics / Controls / Accessibility / About (Debug a section of About, Quit its last row)
    {
        add_test_page();
        int32_t drs = 0, res = 2;
        GfxhostMenuRow b = {.size = sizeof b, .value = &drs};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_GAME_DRS, &b) == 0);
        b.value = &res;
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_RES_MODE, &b) == 0);
        b = (GfxhostMenuRow){.size = sizeof b, .apply = on_quit};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_QUIT, &b) == 0);
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        // the fixed order; a tab with no shown row (Audio here) is left out; the first tab first
        CHECK(text_has(" [Display]  Graphics  Controls  Gameplay  Accessibility") && text_has(" About") && !text_has("Audio"));
        CHECK(!text_has("Performance  ") && !text_has("System") && !text_has("[Test]"));
        goto_tab("Gameplay");
        CHECK(text_has(" -- Test") && hi_has("Toggle row") && hi_has("Off"));   // (the header is never the cursor's)
        applied = 0;
        tap(GFXHOST_PAD_EAST);                     // A on a toggle flips it at once
        CHECK(v_toggle == 1 && applied == 1 && applied_id == 1 && hi_has("On"));
        tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(hi_has("Choice row") && hi_has("Ten"));
        tap(GFXHOST_PAD_DPAD_LEFT);                // wraps to the last
        CHECK(hi_has("< Thirty >") && v_choice == 10);
        tap(GFXHOST_PAD_DPAD_RIGHT);               // back to the current value: nothing pending
        CHECK(hi_has("Ten") && !hi_has("[A]"));
        tap(GFXHOST_PAD_DPAD_RIGHT);
        tap(GFXHOST_PAD_SOUTH);                    // B drops the pending change, stays on the page
        CHECK(v_choice == 10 && hi_has("Choice row") && !hi_has("[A]"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(v_choice == 20 && applied == 2 && applied_v == 20);
        // the stick as the d-pad: down to the range row
        feed_s(0, 0, -30000), now_ms += 16, feed(0), now_ms += 16;
        // r45: the gutter marks the restart row before any change, the page has the legend, nothing waits yet
        CHECK(hi_has(" * Range row") && hi_has("30%") && text_has("* applies after a restart") && !text_has("Restart to apply"));
        for (int i = 0; i < 3; i++) tap(GFXHOST_PAD_DPAD_RIGHT);   // clamped at 40
        CHECK(hi_has("< 40% >"));
        tap(GFXHOST_PAD_EAST);
        CHECK(v_range == 40 && hi_has(" * Range row") && hi_has("40%") && !hi_has("40% *") && text_has("Restart to apply: *Range row"));
        tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(hi_has("Action row"));
        tap(GFXHOST_PAD_DPAD_RIGHT);
        CHECK(!hi_has("<"));
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 1);
        tap(GFXHOST_PAD_DPAD_DOWN);                // wraps to the first row (past the section header)
        CHECK(hi_has("Toggle row"));
        tap(GFXHOST_PAD_DPAD_UP);                  // and back up past it to the last
        CHECK(hi_has("Action row"));
        tap(GFXHOST_PAD_DPAD_DOWN);
        // a held direction repeats: 400 ms, then every 110 ms (0, 400, 510 ms: three moves)
        hold(GFXHOST_PAD_DPAD_DOWN, 600);
        CHECK(hi_has("Action row"));
        now_ms += 16, feed(0), now_ms += 16;
        // L / R switch tabs and wrap; each tab keeps its cursor; ZL / ZR jump a section (one section here: its first
        // row, then the list's last)
        tap(GFXHOST_PAD_LSHOULDER);
        CHECK(tab_is("Controls"));
        tap(GFXHOST_PAD_RSHOULDER);
        CHECK(tab_is("Gameplay") && hi_has("Action row"));
        tap(GFXHOST_PAD_LTRIGGER);
        CHECK(hi_has("Toggle row"));
        tap(GFXHOST_PAD_RTRIGGER);
        CHECK(hi_has("Action row"));
        // a pending change is dropped by a tab switch
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_RIGHT);
        CHECK(hi_has("Choice row") && hi_has("[A]"));
        tap(GFXHOST_PAD_RSHOULDER), tap(GFXHOST_PAD_LSHOULDER);
        CHECK(hi_has("Choice row") && !hi_has("[A]") && v_choice == 20);
        // Display (bound): the Resolution row's names (a v0.2.x 2x shows as 2160p); L from the first tab wraps to About
        goto_tab("Display");
        CHECK(hi_has("Resolution") && hi_has("2160p") && !text_has("Upscaler"));
        tap(GFXHOST_PAD_LSHOULDER);
        CHECK(tab_is("About"));
        tap(GFXHOST_PAD_RSHOULDER);
        CHECK(tab_is("Display") && hi_has("Resolution"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(res == 0x1000 + 3240);   // (GFXHOST_RES_LINES_BASE + 3240 lines)
        // q11: a Resolution change asks to keep it; A keeps
        CHECK(text_has("Keep Resolution: ") && text_has("Reverting in 15 s") && text_has("A keep  B revert"));
        tap(GFXHOST_PAD_RSHOULDER);   // (the prompt has the controls: no tab switch)
        CHECK(tab_is("Display") && text_has("Keep Resolution"));
        tap(GFXHOST_PAD_EAST);
        CHECK(res == 0x1000 + 3240 && !text_has("Keep Resolution"));
        // Graphics: the legacy Performance page's restart row
        goto_tab("Graphics");
        CHECK(hi_has("Game's dynamic resolution") && hi_has("Off"));
        tap(GFXHOST_PAD_EAST);
        CHECK(drs == 1 && hi_has(" * Game's dynamic resolution") && hi_has("On") && 
              text_has("Restart to apply: *Game's dynamic resolution, *Rang"));   // (in tab order: Graphics, then Gameplay)
        CHECK(!text_has("Keep "));   // (a restart row: no keep-or-revert prompt)
        // About: the Debug section (the HUD row is live: the HUD's mode)
        goto_tab("About");
        CHECK(text_has(" -- Debug") && hi_has("Performance overlay (HUD)") && hi_has("Off"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(gfxhost__hud_mode == HUD_FRAMETIME && hi_has("Frame time"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(gfxhost__hud_mode == HUD_FULL && hi_has("Full"));
        // ... and the overlay size row under it (small -> medium)
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(hi_has("Overlay size") && gfxhost__hud_size == HUD_MEDIUM && hi_has("Medium"));
        // ... and the HUD corner row (top left -> top right)
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(hi_has("HUD corner") && gfxhost__hud_corner == HUD_CORNER_TR && hi_has("Top right"));
        // Quit (q5): the last row of the About tab, A twice
        tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(hi_has("Quit game"));
        tap(GFXHOST_PAD_DPAD_DOWN);   // (the last row: down wraps past the Debug header to its first row)
        CHECK(hi_has("Performance overlay (HUD)"));
        tap(GFXHOST_PAD_DPAD_UP);
        CHECK(hi_has("Quit game"));
        GfxhostMenuOut o = tap(GFXHOST_PAD_EAST);
        CHECK(o.open && !(o.events & GFXHOST_MENU_EV_QUIT) && hi_has("Press again to confirm"));
        o = feed(GFXHOST_PAD_EAST);
        CHECK(!o.open && (o.events & GFXHOST_MENU_EV_QUIT) && quit_runs == 1);
        now_ms += 16, feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();

    // ---- Vsync: unbound default On; only the offered modes; a store is the swapchain's wish; the environment locks it
    {
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_AUTO);  // (unbound: Auto, set at the first pad)
        CHECK(tab_is("Display") && hi_has("Vsync") && hi_has("Auto"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);  // Auto -> On (every mode while nothing is known)
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_ON && hi_has("On"));
        CHECK(!text_has("Vsync here"));                      // (no swapchain yet: nothing known, every mode)
        gfxhost__present_offered = (1u << GFXHOST_VSYNC_ON) | (1u << GFXHOST_VSYNC_OFF);   // (the UHD 630's Windows list)
        gfxhost__present_cur = GFXHOST_VSYNC_ON;
        tap(GFXHOST_PAD_DPAD_RIGHT);                         // On -> (Adaptive, Fast not offered) -> Off
        CHECK(hi_has("< Off >") && text_has("Vsync here: On, Off (no Adaptive, Fast)"));
        tap(GFXHOST_PAD_EAST);
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_OFF && hi_has("Off") && !hi_has("[A]"));
        CHECK(!text_has("is not offered"));                  // (offered: the next frame's swapchain uses it)
        gfxhost__present_cur = GFXHOST_VSYNC_OFF;
        tap(GFXHOST_PAD_DPAD_LEFT);                          // Off -> (Fast, Adaptive skipped) -> On
        CHECK(hi_has("< On >"));
        tap(GFXHOST_PAD_DPAD_LEFT), tap(GFXHOST_PAD_EAST);   // On -> Auto: shows what it picked
        gfxhost__present_cur = GFXHOST_VSYNC_ON;
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_DOWN);   // (redraw)
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_AUTO && hi_has("Auto (On)") && text_has("Auto: On"));
        gfxhost__present_bad = (1u << GFXHOST_VSYNC_ON) | (1u << GFXHOST_VSYNC_ADAPTIVE);
        gfxhost__present_cur = GFXHOST_VSYNC_OFF;
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(text_has("Auto: Off (skips On: known bad here)"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);  // an explicit known-bad choice is allowed, and marked
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_ON && text_has("Vsync On is known bad here"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);  // On -> Off
        tap(GFXHOST_PAD_GUIDE), feed(0), now_ms += 16;
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_OFF);   // (dropped, not stored)
    }
    gfxhost__menu_test_reset();
    {
        int32_t saved = GFXHOST_VSYNC_FAST;                  // a port's saved choice reaches the swapchain at the bind
        GfxhostMenuRow b = {.size = sizeof b, .value = &saved, .apply = on_apply};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_VSYNC, &b) == 0);
        CHECK(gfxhost__present_want == GFXHOST_VSYNC_FAST);
        gfxhost__present_offered = (1u << GFXHOST_VSYNC_ON) | (1u << GFXHOST_VSYNC_OFF);   // (no Fast here: FIFO used)
        gfxhost__present_cur = GFXHOST_VSYNC_ON;
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        CHECK(hi_has("Vsync") && hi_has("Fast") && text_has("Vsync Fast is not offered: On in use"));
        applied = 0;
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // Fast -> Off
        CHECK(saved == GFXHOST_VSYNC_OFF && gfxhost__present_want == GFXHOST_VSYNC_OFF && applied == 1);
        tap(GFXHOST_PAD_GUIDE), feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();
    {
        setenv("NXGLUE_PRESENT", "mailbox", 1);             // the environment wins: shown, locked, not the wish
        int32_t saved = GFXHOST_VSYNC_OFF;
        GfxhostMenuRow b = {.size = sizeof b, .value = &saved, .apply = on_apply};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_VSYNC, &b) == 0);
        CHECK(gfxhost__present_want == -1);
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        CHECK(hi_has("Vsync") && hi_has("Fast") && hi_has("lock"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(saved == GFXHOST_VSYNC_OFF && gfxhost__present_want == -1 && hi_has("Fast"));
        tap(GFXHOST_PAD_GUIDE), feed(0), now_ms += 16;
        unsetenv("NXGLUE_PRESENT");
        CHECK(gfxhost__present_parse("auto") == 4 && gfxhost__present_parse("adaptive") == 3 && gfxhost__present_parse("fifo") == 2 &&
              gfxhost__present_parse("fast") == 1 && gfxhost__present_parse("off") == 0 && gfxhost__present_parse("x") == -1 &&
              gfxhost__present_parse(NULL) == -1);
    }
    gfxhost__menu_test_reset();
    {   // Auto's pick: MAILBOX, FIFO_RELAXED, FIFO minus the known bad; then MAILBOX / IMMEDIATE; explicit offered wins
        const unsigned all = 0xf, fifo_imm = (1u << 2) | 1u, rocknix_bad = (1u << 2) | (1u << 3);
        CHECK(gfxhost__present_resolve(4, all, 0) == 1);
        CHECK(gfxhost__present_resolve(4, (1u << 2) | (1u << 3), 0) == 3);
        CHECK(gfxhost__present_resolve(4, fifo_imm, 0) == 2);             // (UHD 630: FIFO, never IMMEDIATE)
        CHECK(gfxhost__present_resolve(4, all, rocknix_bad) == 1);        // (ROCKNIX libmali: MAILBOX)
        CHECK(gfxhost__present_resolve(4, fifo_imm | (1u << 3), rocknix_bad) == 0);   // (nothing else: IMMEDIATE)
        CHECK(gfxhost__present_resolve(2, all, rocknix_bad) == 2);        // (explicit wins)
        CHECK(gfxhost__present_resolve(1, fifo_imm, 0) == 2);             // (explicit not offered: Auto's pick)
    }

    // ---- r40: unbound: no deadzone (input-host owns it); the row is hidden
    {
        GfxhostMenuOut o = feed_s(0, 3000, 3000);
        CHECK(o.game.lx == 3000 && o.game.ly == 3000);
        CHECK(tap(GFXHOST_PAD_GUIDE).open && text_has("Controls"));
        goto_tab("Controls");
        CHECK(text_has("Menu button") && text_has("< Standard >") == false && text_has("L3 + R3, Hold Start") && !text_has("Stick deadzone"));
        tap(GFXHOST_PAD_SOUTH);
        feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();
    // ---- r40 pages: a library page whose id is a settings page's folds into it (one "Controls" entry, its rows
    // there); stage 1: the library's other pages go to their fixed tabs (Debug a section of About, not a tab)
    {
        GfxhostMenuPageSpec pg[] = {{.size = sizeof(GfxhostMenuPageSpec), .page = "display", .title = "Display"},
                                    {.size = sizeof(GfxhostMenuPageSpec), .page = "audio", .title = "Audio"},
                                    {.size = sizeof(GfxhostMenuPageSpec), .page = "controls", .title = "Controls"},
                                    {.size = sizeof(GfxhostMenuPageSpec), .page = "system", .title = "System"}};
        CHECK(gfxhost_menu_set_pages(NULL, pg, 4) == 0);
        CHECK(tap(GFXHOST_PAD_GUIDE).open);
        CHECK(text_count("Controls") == 1 && text_count("Display") == 1 && text_count("About") == 1 && !text_has("Audio"));
        CHECK(!text_has("Debug") && !text_has("System"));
        goto_tab("Controls");
        CHECK(text_has("Menu button") && text_has("Start hold time"));
        tap(GFXHOST_PAD_SOUTH);
        feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();
    // ---- GFXHOST_MENU=0: everything passes
    {
        setenv("GFXHOST_MENU", "0", 1);
        GfxhostMenuOut o = hold(GFXHOST_PAD_START, 1000);
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_START);
        o = feed(GFXHOST_PAD_GUIDE);
        CHECK(!o.open && o.game.buttons == GFXHOST_PAD_GUIDE);
        unsetenv("GFXHOST_MENU");
    }

    gfxhost__menu_test_reset();

    // ---- the GPU row (GFXHOST_MENU_ITEM_GPU, r30): short names, the saved choice, hidden with one device or unbound,
    // the names and value after the pick, what a port saves, restart only, locked by NXGLUE_GPU
    {
        static const char *const one[] = {"AMD Radeon 780M Graphics (RADV PHOENIX)"};
        static const char *const two[] = {"Intel(R) UHD Graphics 770", "NVIDIA GeForce RTX 2060"};
        char sn[64];
        gfxhost__gpu_short_name(two[0], sn, sizeof sn); CHECK(!strcmp(sn, "UHD Graphics 770"));
        gfxhost__gpu_short_name(two[1], sn, sizeof sn); CHECK(!strcmp(sn, "RTX 2060"));
        gfxhost__gpu_short_name(one[0], sn, sizeof sn); CHECK(!strcmp(sn, "Radeon 780M"));
        CHECK(gfxhost_menu_gpu_saved(NULL, "intel") == 0 && !strcmp(gfxhost__menu_gpu_saved_sel(), "intel"));
        CHECK(gfxhost_menu_gpu_saved(NULL, "auto") == 0 && !strcmp(gfxhost__menu_gpu_saved_sel(), ""));
        CHECK(gfxhost_menu_gpu_saved(NULL, NULL) == 0 && !strcmp(gfxhost__menu_gpu_saved_sel(), ""));
        static int32_t v_gpu = -1;
        GfxhostMenuRow b = {.size = sizeof b, .value = &v_gpu, .apply = on_apply};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_GPU, &b) == 0);
        gfxhost__menu_gpu_devices(1, one, 0, false);  // one device (ARM boards): hidden
        tap(GFXHOST_PAD_GUIDE);
        CHECK(tab_is("Display"));   // (the Vsync row keeps Display shown)
        CHECK(text_has("Vsync") && !text_has("GPU (applies"));
        tap(GFXHOST_PAD_GUIDE);
        gfxhost__menu_gpu_devices(2, two, 2, false);  // two GPUs: the 2060 picked by the saved name
        CHECK(v_gpu == 2);
        CHECK(!strcmp(gfxhost_menu_gpu_name(NULL, 2), two[1]) && !strcmp(gfxhost_menu_gpu_name(NULL, 1), two[0]));
        CHECK(!strcmp(gfxhost_menu_gpu_name(NULL, 0), "auto") && !strcmp(gfxhost_menu_gpu_name(NULL, 3), "auto"));
        tap(GFXHOST_PAD_GUIDE);
        CHECK(tab_is("Display"));                     // (the first tab)
        CHECK(text_has("GPU ") && text_has("RTX 2060") && !text_has(" lock"));
        tap(GFXHOST_PAD_DPAD_DOWN);                   // Vsync is the first row, GPU the second
        applied = 0;
        tap(GFXHOST_PAD_DPAD_RIGHT);                  // 2 -> wraps to Auto
        CHECK(text_has("< Auto >"));
        tap(GFXHOST_PAD_EAST);
        CHECK(v_gpu == 0 && applied == 1 && applied_v == 0 && text_has("* applies after a restart"));
        tap(GFXHOST_PAD_START);
    }
    gfxhost__menu_test_reset();
    {   // unbound: hidden (nothing would save it), two devices or not
        static const char *const two[] = {"Intel(R) UHD Graphics 770", "NVIDIA GeForce RTX 2060"};
        gfxhost__menu_gpu_devices(2, two, 0, false);
        tap(GFXHOST_PAD_GUIDE);
        CHECK(tab_is("Display"));   // (the Vsync row keeps Display shown)
        CHECK(text_has("Vsync") && !text_has("GPU (applies"));
        tap(GFXHOST_PAD_GUIDE);
    }
    gfxhost__menu_test_reset();
    {   // NXGLUE_GPU set: shown with its choice, locked (A changes nothing)
        static const char *const two[] = {"Intel(R) UHD Graphics 770", "NVIDIA GeForce RTX 2060"};
        static int32_t v_gpu = -1;
        GfxhostMenuRow b = {.size = sizeof b, .value = &v_gpu, .apply = on_apply};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_GPU, &b) == 0);
        gfxhost__menu_gpu_devices(2, two, 1, true);
        CHECK(v_gpu == 1);
        tap(GFXHOST_PAD_GUIDE);
        CHECK(text_has("UHD Graphics 770") && text_has(" lock"));
        tap(GFXHOST_PAD_DPAD_DOWN);
        tap(GFXHOST_PAD_DPAD_RIGHT);
        tap(GFXHOST_PAD_EAST);
        CHECK(v_gpu == 1);
        tap(GFXHOST_PAD_START);
    }

    gfxhost__menu_test_reset();
    {   // r45 apply marks: one gutter column ('*' restart, '#' rebuild, ' ' live), labels aligned, legend before any
        // change, "Restart to apply: ..." on every list while a marked row waits, gone when it is set back
        static int32_t live = 0, rst = 0, rbd = 1, rbd_only = 0;
        static const char *const lv[] = {"Low", "High"};
        GfxhostMenuRow rows[5] = {
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 1, .label = "Live row", .value = &live},
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_CHOICE, .flags = GFXHOST_MENU_RESTART, .id = 2,
             .label = "Restart row", .choices = lv, .choice_count = 2, .value = &rst},
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_RANGE, .flags = GFXHOST_MENU_RESTART | GFXHOST_MENU_REBUILD,
             .id = 3, .label = "Rebuild row", .min = 0, .max = 3, .value = &rbd},
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .flags = GFXHOST_MENU_REBUILD, .id = 4,
             .label = "Rebuild alone", .value = &rbd_only},   // (REBUILD without RESTART: still a rebuild row)
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_ACTION, .id = 5, .label = "Do it", .apply = on_action},
        };
        CHECK(GFXHOST_MENU_APPLY_CLASS(0) == GFXHOST_MENU_APPLY_LIVE && GFXHOST_MENU_APPLY_CLASS(GFXHOST_MENU_RESTART) == 1 &&
              GFXHOST_MENU_APPLY_CLASS(GFXHOST_MENU_RESTART | GFXHOST_MENU_REBUILD) == 2 &&
              GFXHOST_MENU_APPLY_CLASS(GFXHOST_MENU_REBUILD) == 2);
        CHECK(gfxhost_menu_add_page(NULL, "Marks", rows, 5) == 0);
        tap(GFXHOST_PAD_GUIDE);
        goto_tab("Gameplay");
        CHECK(tab_is("Gameplay") && text_has(" -- Marks") && !text_has("Restart to apply"));
        MenuText t;
        CHECK(gfxhost__menu_text(&t));
        static const char *const want[5][2] = {{"Live row", " "}, {"Restart row", "*"}, {"Rebuild row", "#"},
                                               {"Rebuild alone", "#"}, {"Do it", " "}};
        int col = -1, found = 0;
        for (int k = 0; k < 5; k++)
            for (int r = 0; r < t.nrows; r++) {
                const char *at = strstr(t.rows[r], want[k][0]);
                if (!at) continue;
                int c = (int)(at - t.rows[r]);
                found++;
                CHECK(c == 3 && t.rows[r][0] == ' ' && t.rows[r][1] == want[k][1][0] && t.rows[r][2] == ' ');
                if (col < 0) col = c;
                CHECK(c == col);   // (labels aligned whatever the mark)
                break;
            }
        CHECK(found == 5);
        CHECK(text_has(" * applies after a restart  # also rebuilds game code") && !text_has("Restart to apply"));
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_DPAD_DOWN);   // the rebuild row: 1 -> 2
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(rbd == 2 && hi_has(" # Rebuild row") && text_has(" Restart to apply: #Rebuild row") && text_count("Restart to apply") == 1);
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // the restart row: Low -> High
        CHECK(rst == 1 && text_has(" Restart to apply: *Restart row, #Rebuild row"));
        goto_tab("Display");   // every tab says it too
        CHECK(text_has(" Restart to apply: *Restart row, #Rebuild row"));
        goto_tab("Gameplay");  // (its cursor kept: the restart row) back to Low: only the rebuild waits
        CHECK(hi_has("Restart row"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(rst == 0 && text_has(" Restart to apply: #Rebuild row") && !text_has("*Restart row"));
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_EAST);     // a live change adds nothing
        CHECK(live == 1 && text_has(" Restart to apply: #Rebuild row") && !text_has("Live row,"));
        tap(GFXHOST_PAD_START);
    }

    gfxhost__menu_test_reset();
    {   // r66 confirm rows: the first A arms ("Press again to confirm"), the second runs apply; a move, another button or
        // GFXHOST_MENU_CONFIRM_MS without the second A cancels; a row without the flag runs on one A
        action_runs = 0;
        GfxhostMenuRow rows[2] = {
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_ACTION, .flags = GFXHOST_MENU_CONFIRM, .id = 1,
             .label = "Reset bindings", .apply = on_action},
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_ACTION, .id = 2, .label = "Plain action", .apply = on_action},
        };
        CHECK(gfxhost_menu_add_page(NULL, "Danger", rows, 2) == 0);
        tap(GFXHOST_PAD_GUIDE);
        goto_tab("Gameplay");
        CHECK(hi_has("Reset bindings") && !text_has("Press again"));
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 0 && hi_has("Reset bindings") && hi_has("Press again to confirm"));
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 1 && !text_has("Press again"));
        tap(GFXHOST_PAD_EAST);                                          // armed again, then moving away cancels
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_DPAD_UP);
        CHECK(!text_has("Press again"));
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 1 && text_has("Press again"));
        tap(GFXHOST_PAD_WEST);                                          // another button cancels too
        CHECK(!text_has("Press again"));
        tap(GFXHOST_PAD_EAST);
        now_ms += GFXHOST_MENU_CONFIRM_MS + 10, feed(0);                // the timeout
        CHECK(!text_has("Press again"));
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 1 && text_has("Press again"));
        now_ms += GFXHOST_MENU_CONFIRM_MS - 500, feed(0);               // inside the time: still armed
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 2);
        tap(GFXHOST_PAD_EAST), tap(GFXHOST_PAD_START), feed(0), now_ms += 16;   // closing the menu cancels
        tap(GFXHOST_PAD_GUIDE);
        tap(GFXHOST_PAD_EAST);
        CHECK(action_runs == 2 && text_has("Press again"));
        tap(GFXHOST_PAD_SOUTH);                                         // B cancels it (and does not close)
        CHECK(!text_has("Press again") && hi_has("Reset bindings") && gfxhost__menu_visible);
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_EAST);              // the plain action: one A
        CHECK(action_runs == 3 && !text_has("Press again"));
        tap(GFXHOST_PAD_START);
    }

    gfxhost__menu_test_reset();
    {   // q11 keep-or-revert: a live Resolution change asks for REVERT_MS (15 s); the timeout, B and closing revert
        // through the row's set + apply; A keeps. A restart row never asks.
        int32_t res = 0x1000 + 1080;
        applied = 0;
        GfxhostMenuRow b = {.size = sizeof b, .value = &res, .apply = on_apply, .id = 50};
        CHECK(gfxhost_menu_bind(NULL, GFXHOST_MENU_ITEM_RES_MODE, &b) == 0);
        tap(GFXHOST_PAD_GUIDE);
        CHECK(tab_is("Display") && hi_has("Resolution"));
        int32_t was = res;
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        int32_t now = res;
        CHECK(now != was && applied == 1 && text_has("Reverting in 15 s"));
        now_ms += 5000, feed(0);
        CHECK(text_has("Reverting in 10 s") && res == now);
        tap(GFXHOST_PAD_DPAD_DOWN);   // (the prompt has the controls: the cursor stays)
        CHECK(hi_has("Resolution"));
        now_ms += 10000, feed(0);     // the timeout: back to the old value, apply runs again (the port saves it)
        CHECK(res == was && applied == 2 && applied_v == was && !text_has("Reverting"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(res == now && text_has("Keep Resolution"));
        tap(GFXHOST_PAD_SOUTH);       // B reverts and the menu stays up
        CHECK(res == was && gfxhost__menu_visible && !text_has("Keep Resolution"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(res == now);
        tap(GFXHOST_PAD_EAST);        // A keeps it; no timer afterwards
        now_ms += 20000, feed(0);
        CHECK(res == now && !text_has("Keep Resolution"));
        tap(GFXHOST_PAD_DPAD_LEFT), tap(GFXHOST_PAD_EAST);
        CHECK(res == was && text_has("Keep Resolution"));
        GfxhostMenuOut o = tap(GFXHOST_PAD_START);   // closing the menu reverts
        CHECK(!o.open && res == now);
        feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();
    {   // v2 peek (q10): WEST held hides the menu (the game still gets nothing); released, it is back. Text size row
        // (was Menu size; Accessibility): live, Small / Default / Large / Extra large
        tap(GFXHOST_PAD_GUIDE);
        GfxhostMenuOut o = feed(GFXHOST_PAD_WEST);
        CHECK(o.open && o.mask_game && text_has("(peek"));
        MenuView v;
        CHECK(gfxhost__menu_view(&v) && v.peek == 1);
        now_ms += 16, feed(0);
        CHECK(gfxhost__menu_view(&v) && v.peek == 0 && !text_has("(peek"));
        CHECK(gfxhost__menu_size_now() == MENU_SIZE_AUTO);
        goto_tab("Accessibility");
        for (int i = 0; i < 8 && !hi_has("Text size"); i++) tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(hi_has("Text size") && hi_has("Default") && !text_has("Menu size"));
        CHECK(text_has("Help: The menu's text size"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
        CHECK(gfxhost__menu_size == MENU_SIZE_LARGE && hi_has("Large") && !text_has("Reverting"));
        tap(GFXHOST_PAD_START), feed(0), now_ms += 16;
        CHECK(gfxhost__menu_view(&v) == false);   // (closed)
    }
    gfxhost__menu_test_reset();
    {   // stage 1: the Text size row steps Small -> Default -> Large -> Extra large; NXGLUE_MENU_SIZE=xlarge reads as
        // Extra large
        tap(GFXHOST_PAD_GUIDE);
        goto_tab("Accessibility");
        for (int i = 0; i < 8 && !hi_has("Text size"); i++) tap(GFXHOST_PAD_DPAD_DOWN);
        tap(GFXHOST_PAD_DPAD_LEFT), tap(GFXHOST_PAD_EAST);
        CHECK(gfxhost__menu_size == MENU_SIZE_SMALL && hi_has("Small"));
        static const struct { int z; const char *name; } step[] = {
            {MENU_SIZE_AUTO, "Default"}, {MENU_SIZE_LARGE, "Large"}, {MENU_SIZE_XLARGE, "Extra large"}};
        for (size_t i = 0; i < sizeof step / sizeof step[0]; i++) {
            tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);
            if (gfxhost__menu_size != step[i].z || !hi_has(step[i].name))
                fprintf(stderr, "FAIL text size step %zu: %d, want %s\n", i, gfxhost__menu_size, step[i].name), fails++;
        }
        tap(GFXHOST_PAD_START), feed(0), now_ms += 16;
        gfxhost__menu_test_reset();
        setenv("NXGLUE_MENU_SIZE", "xlarge", 1);
        CHECK(gfxhost__menu_size_now() == MENU_SIZE_XLARGE);
        gfxhost__menu_test_reset();
        setenv("NXGLUE_MENU_SIZE", "small", 1);
        CHECK(gfxhost__menu_size_now() == MENU_SIZE_SMALL);
        unsetenv("NXGLUE_MENU_SIZE");
    }
    gfxhost__menu_test_reset();
    {   // stage 1 sections: a header row is never the cursor's (up / down step past it, wrapping); RT jumps to the next
        // section's first row, LT back to this section's first row, then the previous section's
        static int32_t a1, a2, b1, b2;
        GfxhostMenuRow ra[2] = {
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 1, .label = "Alpha one", .value = &a1},
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 2, .label = "Alpha two", .value = &a2}};
        GfxhostMenuRow rb[2] = {
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 3, .label = "Bravo one", .value = &b1},
            {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 4, .label = "Bravo two", .value = &b2}};
        CHECK(gfxhost_menu_add_page(NULL, "Alpha", ra, 2) == 0 && gfxhost_menu_add_page(NULL, "Bravo", rb, 2) == 0);
        tap(GFXHOST_PAD_GUIDE);
        goto_tab("Gameplay");
        MenuView v;
        CHECK(gfxhost__menu_view(&v) && v.nrows == 6 && v.rows[0].kind == MV_HEADER && v.rows[3].kind == MV_HEADER);
        CHECK(text_has(" -- Alpha") && text_has(" -- Bravo") && hi_has("Alpha one") && v.sel == 1);
        tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(hi_has("Alpha two"));
        tap(GFXHOST_PAD_DPAD_DOWN);                // (1) past the Bravo header
        CHECK(hi_has("Bravo one") && gfxhost__menu_view(&v) && v.sel == 4);
        tap(GFXHOST_PAD_DPAD_UP);
        CHECK(hi_has("Alpha two"));
        tap(GFXHOST_PAD_DPAD_UP), tap(GFXHOST_PAD_DPAD_UP);   // (past the Alpha header, wrapping to the last row)
        CHECK(hi_has("Bravo two"));
        tap(GFXHOST_PAD_DPAD_DOWN);                // (wrapping past the Alpha header to its first row)
        CHECK(hi_has("Alpha one"));
        tap(GFXHOST_PAD_RTRIGGER);                 // (2) the next section's first row
        CHECK(hi_has("Bravo one"));
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_LTRIGGER);   // this section's first row, then the previous one's
        CHECK(hi_has("Bravo one"));
        tap(GFXHOST_PAD_LTRIGGER);
        CHECK(hi_has("Alpha one"));
        tap(GFXHOST_PAD_EAST);                     // (A on a row works as ever)
        CHECK(a1 == 1);
        tap(GFXHOST_PAD_START), feed(0), now_ms += 16;
    }
    gfxhost__menu_test_reset();
    {   // v2 3.1 the size rule: k = H / 360, lowered until the canvas is 352 x 240 cells; Large / Small; q4 Auto on
        // 480-line screens = Large. Layout: the rows in view (16 at 640 x 360 cells, 9 at 400 x 240)
        static const struct { int w, h, pref, k, cw, ch; } T[] = {
            {1280, 720, 0, 2, 640, 360}, {1920, 1080, 0, 3, 640, 360}, {2560, 1440, 0, 4, 640, 360}, {3840, 2160, 0, 6, 640, 360},
            {1280, 800, 0, 2, 640, 400}, {3440, 1440, 0, 4, 860, 360}, {1024, 768, 0, 2, 512, 384}, {800, 480, 0, 2, 400, 240},
            {720, 720, 0, 2, 360, 360}, {640, 480, 0, 1, 640, 480}, {1920, 1080, 1, 4, 480, 270}, {1920, 1080, 2, 2, 960, 540},
            {1280, 720, 1, 3, 426, 240}, {640, 480, 1, 1, 640, 480}, {800, 480, 2, 1, 800, 480}, {0, 0, 0, 2, 640, 360}};
        for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
            MenuScale m = gfxhost__menu_scale(T[i].w, T[i].h, T[i].pref);
            if (m.k != T[i].k || m.cw != T[i].cw || m.ch != T[i].ch)
                fprintf(stderr, "FAIL scale %dx%d pref %d: k %d canvas %dx%d\n", T[i].w, T[i].h, T[i].pref, m.k, m.cw, m.ch), fails++;
        }
        // stage 1 layout: full screen, 18-cell rows, 5 % margins, the content capped at 16:9 and centred; the description
        // panel right of the list (1100/1728 of the inner width), or a strip under it on small / narrow canvases and
        // at Text size Large / Extra large
        CHECK(gfxhost__menu_vis_rows(1920, 1080, 0) == 16 && gfxhost__menu_vis_rows(800, 480, 0) == 8);
        MenuLayout L;
        MenuView v;
        memset(&v, 0, sizeof v);
        v.ntabs = 12, v.tab = 11;
        for (int i = 0; i < 12; i++) snprintf(v.tabs[i], sizeof v.tabs[i], "Page number %d", i);
        gfxhost__menu_layout(&v, 800, 480, 0, &L);   // (a narrow canvas: the strip scrolls to the active tab)
        CHECK(L.s.k == 2 && L.panel.w == 400 && L.panel.h == 240 && L.tab_last == 11 && L.tab_first > 0 && L.more_left && !L.more_right);
        CHECK(L.tab[11].x + L.tab[11].w <= L.rchip.x);
        CHECK(L.strip && L.vis == 8 && L.help_lines == 2 && L.tabs.y == L.head.y && L.list.w == 355 && L.help.w == 360 &&
              L.help.y >= L.list.y + L.list.h && L.footer.y >= L.help.y + L.help.h);   // (240 cells: no title line)
        gfxhost__menu_layout(&v, 1920, 1080, 0, &L);
        CHECK(L.panel.x == 0 && L.panel.w == 640 && L.panel.h == 360 && L.ox == 0 && L.list.y > L.tabs.y + L.tabs.h &&
              L.footer.y >= L.list.y + L.list.h && L.footer.y + L.footer.h <= L.panel.y + L.panel.h);
        CHECK(!L.strip && L.vis == 16 && L.tabs.y == L.head.y + 20 && L.list.x == 32 && L.list.w == 361 &&
              L.help.x == 414 && L.help.w == 194 && L.help.y == L.list.y && L.help.h == L.list.h && L.help_lines == 12);
        gfxhost__menu_layout(&v, 1920, 1080, MENU_SIZE_LARGE, &L);   // (Large: k 4, the strip)
        CHECK(L.s.k == 4 && L.strip && L.vis == 8 && L.help.y > L.list.y + L.list.h - 1 && L.footer.y > L.help.y);
        gfxhost__menu_layout(&v, 1920, 1080, MENU_SIZE_XLARGE, &L);
        CHECK(L.s.k == 4 && L.strip);
        gfxhost__menu_layout(&v, 720, 720, 0, &L);   // (narrower than 4:3: the strip)
        CHECK(L.strip && L.s.cw == 360);
        gfxhost__menu_layout(&v, 3440, 1440, 0, &L);  // (ultrawide: the 16:9 content centred on the 860-cell canvas)
        CHECK(L.s.k == 4 && L.s.cw == 860 && L.panel.x == 110 && L.panel.w == 640 && L.list.x == 142 && L.help.x == 524 &&
              L.footer.x == 142 && !L.strip && L.vis == 16);
        gfxhost__menu_layout(&v, 3840, 2160, 0, &L);  // (k 6: the 1080p layout at twice the pixels)
        CHECK(L.s.k == 6 && L.panel.w == 640 && L.list.w == 361 && L.vis == 16 && !L.strip);
        char f[64];
        gfxhost__menu_fit(UI_FACE_OVL_PO16, "Short", 200, f, sizeof f);
        CHECK(!strcmp(f, "Short"));
        gfxhost__menu_fit(UI_FACE_OVL_PO16, "A very long value that will not fit", 60, f, sizeof f);
        CHECK(strlen(f) > 2 && !strcmp(f + strlen(f) - 2, "..") && gfxhost__ui_text_w(UI_FACE_OVL_PO16, 2, f) <= 60);
        char w[3][128];
        int n = gfxhost__menu_wrap(UI_FACE_OVL_M5X7, "one two three four five six seven eight nine ten eleven twelve", 80, w, 3);
        CHECK(n >= 2 && gfxhost__ui_text_w(UI_FACE_OVL_M5X7, 2, w[0]) <= 80 && w[0][0] == 'o' && w[1][0] != ' ');
    }

    if (fails) { fprintf(stderr, "t_core_menu: %d failed\n", fails); return 1; }
    printf("PASS t_core_menu\n");
    return 0;
}
