// Text entry, the on-screen keyboard (src/nvn/text.c, include/gfxhost_text.h, CONTRACTS §1.36): the calls' arguments
// and results, entry with the pad (keys, pages, shift, cursor, repeat), with a keyboard (typed text and the control
// characters), and without either (gfxhost_text_feed alone, as an IME-less test or NXGLUE_DEBUG_SCRIPT=text_auto), cancel, min and
// max length, UTF-8, the game's masked pad and the menu chord while it is up, the blocking run (pump, the present
// again, the quit sequence, the wrong thread) and the view. Made-up pads and times; no GPU.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "gfxhost_menu.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "gfxhost_text.h"
#include "menu.h"
#include "text.h"
#include "../../src/nvn/nxglue_debug.h"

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
static GfxhostMenuOut tap(uint32_t b) { GfxhostMenuOut o = feed(b); now_ms += 16; feed(0); now_ms += 16; return o; }
static void taps(uint32_t b, int n) { for (int i = 0; i < n; i++) tap(b); }
static GfxhostTextResult res(void) {
    GfxhostTextResult r = {.size = sizeof r};
    gfxhost_text_poll(NULL, &r);
    return r;
}
static const char *text_now(void) { static GfxhostTextResult r; r = res(); return r.text; }
static uint32_t state_now(void) { return gfxhost_text_poll(NULL, NULL); }
static uint32_t open_e(const char *title, const char *initial, uint32_t min, uint32_t max, uint32_t flags) {
    GfxhostTextEntry e = {.size = sizeof e, .flags = flags, .title = title, .initial = initial, .min_chars = min, .max_chars = max};
    uint32_t r = gfxhost_text_open(NULL, &e);
    feed(0), now_ms += 16;   // (the buttons held as it opened are up)
    return r;
}
static bool view_has(const char *s) {
    OskView v;
    if (!gfxhost__text_view(&v)) return false;
    for (int r = 0; r < v.nrows; r++) if (strstr(v.rows[r], s)) return true;
    return false;
}
static const char *key_now(void) {   // the highlighted key's label
    static char k[16];
    OskView v;
    if (!gfxhost__text_view(&v) || v.key_w <= 0) return "";
    snprintf(k, sizeof k, "%.*s", v.key_w, v.rows[v.key_row] + v.key_col);
    return k;
}

// the blocking run's helpers
static int pumps, represents;
static const char *pump_text;
static int pump_at;
static void pump(void *ctx) {
    (void)ctx;
    if (++pumps == pump_at && pump_text) gfxhost_text_feed(NULL, pump_text);
}
static void represent(void) { represents++; }
static GfxhostTextResult run_out;
static uint32_t run_rc;
static void *run_thread(void *a) {
    (void)a;
    GfxhostTextEntry e = {.size = sizeof e, .title = "Name", .initial = "Mio", .max_chars = 8, .pump = pump};
    run_out.size = sizeof run_out;
    run_rc = gfxhost_text_run(NULL, &e, &run_out);
    return NULL;
}
static int32_t cb_rc;
static void row_cb(void *ctx, int32_t id, int32_t v) {   // a menu row's callback trying the blocking run
    (void)ctx, (void)id, (void)v;
    GfxhostTextEntry e = {.size = sizeof e};
    GfxhostTextResult r = {.size = sizeof r};
    cb_rc = (int32_t)gfxhost_text_run(NULL, &e, &r);
}

int main(void) {
    unsetenv("GFXHOST_MENU"), unsetenv("GFXHOST_MENU_COMBO"), nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:text_auto", NULL), nxglue_debug_setenv("NXGLUE_DEBUG_SHOT:text_shot", NULL);
    // ---- arguments and results
    {
        GfxhostTextEntry e = {.size = sizeof e};
        GfxhostTextResult r = {.size = sizeof r};
        CHECK(gfxhost_text_poll(NULL, &r) == 0x108u && r.state == GFXHOST_TEXT_CANCELLED);   // (nothing opened yet)
        CHECK(gfxhost_text_open(NULL, NULL) == 0x100u);
        e.size = 8;
        CHECK(gfxhost_text_open(NULL, &e) == 0x100u);
        e.size = sizeof e, e.min_chars = 5, e.max_chars = 4;
        CHECK(gfxhost_text_open(NULL, &e) == 0x100u);
        e.min_chars = 0, e.max_chars = 256;
        CHECK(gfxhost_text_open(NULL, &e) == 0x100u);
        CHECK(gfxhost_text_feed(NULL, "a") == 0x108u && gfxhost_text_cancel(NULL) == 0x108u && gfxhost_text_feed(NULL, NULL) == 0x100u);
        r.size = 4;
        CHECK(gfxhost_text_poll(NULL, &r) == 0x100u);
        CHECK(gfxhost_text_run(NULL, &e, NULL) == 0x100u);
        CHECK(!gfxhost__text_visible);
        e.max_chars = 0;
        CHECK(gfxhost_text_open(NULL, &e) == 0 && gfxhost__text_visible && state_now() == GFXHOST_TEXT_OPEN);
        CHECK(gfxhost_text_open(NULL, &e) == 0x10Bu);   // (one at a time)
        CHECK(view_has("Text") && view_has("0 / 64"));   // (NULL title: "Text"; max 0: 64)
        CHECK(gfxhost_text_cancel(NULL) == 0 && state_now() == GFXHOST_TEXT_CANCELLED && !gfxhost__text_visible);
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- pad: the key cursor starts on the first letter row; A types, B deletes, Start is OK; the game is masked
    {
        CHECK(open_e("Name", "Link", 0, 10, 0) == 0 && !strcmp(text_now(), "Link") && view_has("Name") && view_has("4 / 10"));
        CHECK(!strcmp(key_now(), " q "));
        GfxhostMenuOut o = feed(GFXHOST_PAD_EAST);
        CHECK(o.mask_game && o.game.buttons == 0 && !o.open && !strcmp(text_now(), "Linkq"));
        now_ms += 16, feed(0), now_ms += 16;
        tap(GFXHOST_PAD_SOUTH);
        CHECK(!strcmp(text_now(), "Link"));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // (w)
        tap(GFXHOST_PAD_WEST);                                // (space)
        CHECK(!strcmp(text_now(), "Linkw "));
        // L / R move the cursor; typing goes in at it
        taps(GFXHOST_PAD_LSHOULDER, 3), tap(GFXHOST_PAD_EAST);
        CHECK(!strcmp(text_now(), "Linwkw "));
        tap(GFXHOST_PAD_RSHOULDER), tap(GFXHOST_PAD_SOUTH);   // (deletes the k after the w)
        CHECK(!strcmp(text_now(), "Linww "));
        // the menu chord does nothing while it is up
        o = tap(GFXHOST_PAD_GUIDE);
        CHECK(!o.open && o.mask_game && !gfxhost__menu_visible);
        // OK with Start: EV_TEXT_DONE, and the game stays masked until Start is up
        o = feed(GFXHOST_PAD_START);
        CHECK(state_now() == GFXHOST_TEXT_OK && !strcmp(text_now(), "Linww ") && (o.events & GFXHOST_MENU_EV_TEXT_DONE) && o.mask_game);
        now_ms += 16;
        o = feed(GFXHOST_PAD_START);
        CHECK(o.mask_game && !(o.events & GFXHOST_MENU_EV_TEXT_DONE));
        now_ms += 16;
        o = feed(0);
        CHECK(o.mask_game);   // (this call sees every button up)
        now_ms += 16;
        o = feed(GFXHOST_PAD_EAST);
        CHECK(!o.mask_game && o.game.buttons == GFXHOST_PAD_EAST && !o.open);   // (the game has the pad again)
        now_ms += 16, feed(0), now_ms += 16;
        CHECK(!gfxhost__text_view(&(OskView){0}));
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- buttons held as it opens are not presses; B on an empty text cancels (keeps the initial text)
    {
        GfxhostTextEntry e = {.size = sizeof e, .title = "Name", .initial = "Zelda", .max_chars = 10};
        feed(GFXHOST_PAD_EAST), now_ms += 16;
        CHECK(gfxhost_text_open(NULL, &e) == 0);
        feed(GFXHOST_PAD_EAST), now_ms += 16;   // (still the A that asked for it)
        CHECK(!strcmp(text_now(), "Zelda"));
        feed(0), now_ms += 16;
        taps(GFXHOST_PAD_SOUTH, 5);
        CHECK(!strcmp(text_now(), "") && state_now() == GFXHOST_TEXT_OPEN);
        GfxhostMenuOut o = tap(GFXHOST_PAD_SOUTH);
        CHECK(state_now() == GFXHOST_TEXT_CANCELLED && !strcmp(text_now(), "Zelda") && (o.events & GFXHOST_MENU_EV_TEXT_DONE));
        // a held B deletes with the repeat, and stops at an empty text (no cancel while held)
        CHECK(open_e("Name", "abcdef", 0, 10, 0) == 0);
        feed(GFXHOST_PAD_SOUTH);
        for (int i = 0; i < 100; i++) now_ms += 16, feed(GFXHOST_PAD_SOUTH);   // (1.6 s: 1 + about 11 repeats)
        CHECK(!strcmp(text_now(), "") && state_now() == GFXHOST_TEXT_OPEN);
        now_ms += 16, feed(0), now_ms += 16;
        gfxhost_text_cancel(NULL);
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- min and max length (code points); the notes
    {
        CHECK(open_e("Name", "", 2, 3, 0) == 0);
        tap(GFXHOST_PAD_EAST);   // (q)
        tap(GFXHOST_PAD_START);
        CHECK(state_now() == GFXHOST_TEXT_OPEN && view_has("At least 2 characters"));
        CHECK(gfxhost_text_feed(NULL, "abcdef") == 0 && !strcmp(text_now(), "qab") && view_has("At most 3 characters"));
        tap(GFXHOST_PAD_START);
        CHECK(state_now() == GFXHOST_TEXT_OK && !strcmp(text_now(), "qab"));
        // the initial text is cut to max_chars
        CHECK(open_e("Name", "Ganondorf", 0, 5, 0) == 0 && !strcmp(text_now(), "Ganon") && view_has("5 / 5"));
        gfxhost_text_cancel(NULL);
        CHECK(!strcmp(text_now(), "Ganon"));
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- typed text (a keyboard: SDL text + the control characters input-host queues; an IME-less test path)
    {
        CHECK(open_e("Name", "", 0, 20, 0) == 0);
        CHECK(gfxhost_text_feed(NULL, "Akira") == 0 && !strcmp(text_now(), "Akira"));
        gfxhost_text_feed(NULL, "\b\b");
        CHECK(!strcmp(text_now(), "Aki"));
        tap(GFXHOST_PAD_LSHOULDER), tap(GFXHOST_PAD_LSHOULDER);
        gfxhost_text_feed(NULL, "\x7f");   // (Delete: after the cursor)
        CHECK(!strcmp(text_now(), "Ai"));
        gfxhost_text_feed(NULL, "\b\b\b\b");   // (at the start: nothing more to delete; Backspace never cancels)
        CHECK(!strcmp(text_now(), "i") && state_now() == GFXHOST_TEXT_OPEN);
        gfxhost_text_feed(NULL, "\x7f");
        CHECK(!strcmp(text_now(), "") && state_now() == GFXHOST_TEXT_OPEN);
        gfxhost_text_feed(NULL, "\x01\t\x1f ok");   // (other control characters dropped)
        CHECK(!strcmp(text_now(), " ok"));
        gfxhost_text_feed(NULL, "\r");
        CHECK(state_now() == GFXHOST_TEXT_OK && !strcmp(text_now(), " ok"));
        CHECK(gfxhost_text_feed(NULL, "x") == 0x108u);   // (closed: dropped)
        CHECK(open_e("Name", "Mio", 0, 20, 0) == 0);
        gfxhost_text_feed(NULL, "abc\x1b" "def");   // (Esc cancels; the rest is dropped)
        CHECK(state_now() == GFXHOST_TEXT_CANCELLED && !strcmp(text_now(), "Mio"));
        CHECK(open_e("Name", "", 0, 20, 0) == 0);
        gfxhost_text_feed(NULL, "Ty\n");   // (Return as \n)
        CHECK(state_now() == GFXHOST_TEXT_OK && !strcmp(text_now(), "Ty"));
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- UTF-8: code points counted, Backspace takes a whole one, invalid sequences dropped, the flags
    {
        CHECK(open_e("Name", "", 0, 4, 0) == 0);
        gfxhost_text_feed(NULL, "\xc3\xa9\xe6\xbc\xa2\xf0\x9f\x98\x80");   // (é 漢 😀: 2 + 3 + 4 bytes)
        CHECK(!strcmp(text_now(), "\xc3\xa9\xe6\xbc\xa2\xf0\x9f\x98\x80") && view_has("3 / 4") && view_has("???"));
        gfxhost_text_feed(NULL, "\xff\xc0\xaf\xed\xa0\x80\xf4\x90\x80\x80\xe6\xbc");   // (bad, overlong, surrogate, > U+10FFFF, cut)
        CHECK(!strcmp(text_now(), "\xc3\xa9\xe6\xbc\xa2\xf0\x9f\x98\x80") && view_has("3 / 4"));
        gfxhost_text_feed(NULL, "\b");
        CHECK(!strcmp(text_now(), "\xc3\xa9\xe6\xbc\xa2"));
        gfxhost_text_feed(NULL, "abc");   // (max 4 code points: c refused)
        CHECK(!strcmp(text_now(), "\xc3\xa9\xe6\xbc\xa2" "ab") && view_has("At most 4 characters"));
        gfxhost_text_cancel(NULL);
        // the 255-byte cap with 4-byte code points: 63 of them, whatever max_chars says
        CHECK(open_e("Name", "", 0, 255, 0) == 0);
        for (int i = 0; i < 70; i++) gfxhost_text_feed(NULL, "\xf0\x9f\x98\x80");
        CHECK(strlen(text_now()) == 252 && view_has("Text is full"));
        gfxhost_text_cancel(NULL);
        // ASCII: é dropped; DIGITS: letters dropped, the number pad
        CHECK(open_e("Name", "\xc3\xa9t\xc3\xa9", 0, 8, GFXHOST_TEXT_ASCII) == 0 && !strcmp(text_now(), "t"));
        gfxhost_text_cancel(NULL);
        CHECK(open_e("PIN", "12a", 0, 4, GFXHOST_TEXT_DIGITS) == 0 && !strcmp(text_now(), "12"));
        CHECK(!strcmp(key_now(), " 1 ") && view_has("6  7  8  9  0"));
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_EAST);   // (6)
        tap(GFXHOST_PAD_NORTH);                               // (no shift on the number pad)
        tap(GFXHOST_PAD_WEST);                                // (no space either: digits only)
        CHECK(!strcmp(text_now(), "126"));
        tap(GFXHOST_PAD_DPAD_DOWN);
        CHECK(!strcmp(key_now(), " Del "));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // (OK)
        CHECK(state_now() == GFXHOST_TEXT_OK && !strcmp(text_now(), "126"));
        // SECRET: '*' in the view, the text itself unchanged
        CHECK(open_e("Password", "abc", 0, 8, GFXHOST_TEXT_SECRET) == 0 && view_has("***") && !view_has("abc"));
        gfxhost_text_cancel(NULL);
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- pages: upper first (one letter), shift, caps lock, symbols; moving keeps the column; wrap; the held repeat
    {
        CHECK(open_e("Name", "", 0, 20, GFXHOST_TEXT_UPPER_FIRST) == 0 && !strcmp(key_now(), " Q "));
        tap(GFXHOST_PAD_EAST), tap(GFXHOST_PAD_EAST);
        CHECK(!strcmp(text_now(), "Qq"));   // (upper for one letter)
        tap(GFXHOST_PAD_NORTH), tap(GFXHOST_PAD_NORTH);   // (twice: caps lock)
        CHECK(view_has("CAPS"));
        tap(GFXHOST_PAD_EAST), tap(GFXHOST_PAD_EAST);
        CHECK(!strcmp(text_now(), "QqQQ"));
        tap(GFXHOST_PAD_NORTH);   // (off)
        taps(GFXHOST_PAD_DPAD_DOWN, 3);   // (from q: the special row, the key nearest below: Shift)
        CHECK(!strcmp(key_now(), " Shift "));
        tap(GFXHOST_PAD_DPAD_RIGHT), tap(GFXHOST_PAD_EAST);   // (#+=: symbols)
        CHECK(view_has("abc") && view_has("!  @  #"));
        tap(GFXHOST_PAD_DPAD_UP);   // (the key above #+= nearest its centre)
        CHECK(!strcmp(key_now(), " ? "));
        tap(GFXHOST_PAD_EAST);
        CHECK(!strcmp(text_now(), "QqQQ?"));
        taps(GFXHOST_PAD_DPAD_LEFT, 4);   // (wraps to the row's end)
        CHECK(!strcmp(key_now(), " , "));
        taps(GFXHOST_PAD_DPAD_UP, 4);   // (up past the top wraps to the special row)
        CHECK(!strcmp(key_now(), " OK "));
        // held right on the first row: 1 at once, then one each 110 ms after 400 ms
        gfxhost_text_cancel(NULL);
        CHECK(open_e("Name", "", 0, 20, 0) == 0);
        tap(GFXHOST_PAD_DPAD_UP);   // (the digits row, on 1)
        CHECK(!strcmp(key_now(), " 1 "));
        feed(GFXHOST_PAD_DPAD_RIGHT);
        for (int t = 16; t <= 640; t += 16) now_ms += 16, feed(GFXHOST_PAD_DPAD_RIGHT);
        now_ms += 16, feed(0), now_ms += 16;
        CHECK(!strcmp(key_now(), " 5 "));   // (0 ms, then the feeds at 400, 512 and 624 ms: 1 -> 5)
        // the left stick moves like the d-pad
        feed_s(0, 30000, 0), now_ms += 16, feed(0), now_ms += 16;
        CHECK(!strcmp(key_now(), " 6 "));
        gfxhost_text_cancel(NULL);
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- NXGLUE_DEBUG_SCRIPT=text_auto (scripted runs, no pad, no keyboard): the text at AUTO_MS, OK at twice that
    {
        nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:text_auto", "Akira"), nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:text_auto_ms", "0");
        CHECK(open_e("Name", "Mio", 0, 10, 0) == 0);
        CHECK(state_now() == GFXHOST_TEXT_OK && !strcmp(text_now(), "Akira"));
        nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:text_auto", NULL), nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:text_auto_ms", NULL);
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- the blocking run: the pump each turn, the present again while the game presents nothing, the result
    {
        gfxhost__text_represent = represent, gfxhost__text_last_present_ns = 0;
        pumps = represents = 0, pump_text = "\b\b\bYuna\r", pump_at = 5;
        pthread_t th;
        pthread_create(&th, NULL, run_thread, NULL);
        pthread_join(th, NULL);
        CHECK(run_rc == GFXHOST_TEXT_OK && run_out.state == GFXHOST_TEXT_OK && !strcmp(run_out.text, "Yuna"));
        CHECK(pumps == 5 && represents == 4);   // (the pump runs before the state is read: the 5th turn sees OK)
        // the quit sequence ends the wait as cancelled (the initial text), and later keyboards close at once
        pumps = represents = 0, pump_text = NULL;
        pthread_create(&th, NULL, run_thread, NULL);
        while (!gfxhost__text_visible) usleep(1000);
        usleep(50000);
        gfxhost__text_quit();
        pthread_join(th, NULL);
        CHECK(run_rc == GFXHOST_TEXT_CANCELLED && !strcmp(run_out.text, "Mio") && pumps >= 2);
        GfxhostTextEntry e = {.size = sizeof e};
        CHECK(gfxhost_text_open(NULL, &e) == 0 && state_now() == GFXHOST_TEXT_CANCELLED && !gfxhost__text_visible);
        gfxhost__text_represent = NULL;
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    // ---- the wrong thread: a menu row's callback (inside gfxhost_menu_pad) gets E_WRONG_LANE, nothing opens
    {
        GfxhostMenuRow r = {.size = sizeof r, .type = GFXHOST_MENU_ACTION, .id = 1, .label = "Rename", .apply = row_cb};
        CHECK(gfxhost_menu_add_page(NULL, "Port", &r, 1) == 0);
        tap(GFXHOST_PAD_GUIDE);   // (the menu; the port's page is a section of the Gameplay tab, its one row the cursor's)
        for (int i = 0; i < 8; i++) {
            MenuView mv;
            if (gfxhost__menu_view(&mv) && mv.tab >= 0 && mv.tab < mv.ntabs && !strcmp(mv.tabs[mv.tab], "Gameplay")) break;
            tap(GFXHOST_PAD_RSHOULDER);
        }
        tap(GFXHOST_PAD_DPAD_DOWN), tap(GFXHOST_PAD_EAST), tap(GFXHOST_PAD_EAST);
        CHECK(cb_rc == 0x10D && state_now() == 0x108u && !gfxhost__text_visible);
        tap(GFXHOST_PAD_GUIDE);
    }
    gfxhost__text_test_reset(), gfxhost__menu_test_reset();

    if (fails) { fprintf(stderr, "t_core_text: %d failure(s)\n", fails); return 1; }
    printf("t_core_text: ok\n");
    return 0;
}
