// tests/core/t_core_valuefit.c: the menu's value overflow ladder (UI i18n M1 step 8, plan 4): grow into the label column,
// marquee on the selected row, the short form, the ".." cut; on the 480p / 720p / 1080p canvases at Auto, Large and Small,
// with English and long pseudo-language texts. Every row either fits its column or takes a defined fallback, the column
// never runs into the label (gap and mark room kept), and the marquee's clock pauses, scrolls 1 cell a step and loops.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu.h"
#include "ui_font.h"
#include "utf8.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define F UI_FACE_OVL_PO16
static int w(const char *s) { return gfxhost__ui_text_w(F, 2, s); }

static const char *labels[] = {"Vsync", "Resolution", "Frame rate", "Menu size", "Language",
                               "Résolution de rendu", "Bildwiederholrate (Ziel)", "Fréquence d’images cible"};
static const char *values[] = {"On", "Auto (Mailbox)", "Match the display (1080p)", "Native (60)",
                               "An die Anzeige anpassen (1080p)", "Adapter à l’écran (1080p)",
                               "[Àüx dé l’écran «1080p» très long, encore plus long]"};
static const char *shorts[] = {"", "Anzeige (1080p)", "Écran (1080p)", "A very long short form that still does not fit"};

int main(void) {
    // the marquee clock: still for the pause, then 1 cell each MENU_MARQUEE_CELL_MS, still at the end, then from the start
    CHECK(gfxhost__menu_marquee(0, 5000) == 0);
    CHECK(gfxhost__menu_marquee(30, 0) == 0);
    CHECK(gfxhost__menu_marquee(30, MENU_MARQUEE_PAUSE_MS - 1) == 0);
    CHECK(gfxhost__menu_marquee(30, MENU_MARQUEE_PAUSE_MS + MENU_MARQUEE_CELL_MS) == 1);
    CHECK(gfxhost__menu_marquee(30, MENU_MARQUEE_PAUSE_MS + 10 * MENU_MARQUEE_CELL_MS) == 10);
    CHECK(gfxhost__menu_marquee(30, MENU_MARQUEE_PAUSE_MS + 30 * MENU_MARQUEE_CELL_MS) == 30);
    CHECK(gfxhost__menu_marquee(30, MENU_MARQUEE_PAUSE_MS + 30 * MENU_MARQUEE_CELL_MS + MENU_MARQUEE_PAUSE_MS - 1) == 30);
    uint32_t cyc = 2 * MENU_MARQUEE_PAUSE_MS + 30 * MENU_MARQUEE_CELL_MS;
    CHECK(gfxhost__menu_marquee(30, cyc) == 0 && gfxhost__menu_marquee(30, cyc + MENU_MARQUEE_PAUSE_MS + 3 * MENU_MARQUEE_CELL_MS) == 3);
    for (uint32_t t = 0, last = 0; t < cyc; t += 7) {   // (monotone through one cycle, never past the end)
        int o = gfxhost__menu_marquee(30, t);
        CHECK(o >= (int)last && o <= 30);
        last = (uint32_t)o;
    }

    // the ladder on each canvas the plan names (plan 7.8: 854x480 Auto, 800x480 Large, 1280x720, 1920x1080; Small too)
    struct { int w, h, pref; } cv[] = {{854, 480, MENU_SIZE_AUTO}, {800, 480, MENU_SIZE_LARGE}, {1280, 720, MENU_SIZE_AUTO},
                                       {1920, 1080, MENU_SIZE_AUTO}, {1920, 1080, MENU_SIZE_SMALL}, {1280, 720, MENU_SIZE_LARGE}};
    int seen[5] = {0};
    for (size_t c = 0; c < sizeof cv / sizeof cv[0]; c++) {
        MenuLayout L;
        gfxhost__menu_layout(NULL, cv[c].w, cv[c].h, cv[c].pref, &L);
        int room = L.value_w - MENU_VALUE_ARROWS;
        CHECK(room > 0);
        for (size_t li = 0; li < sizeof labels / sizeof labels[0]; li++)
            for (size_t vi = 0; vi < sizeof values / sizeof values[0]; vi++)
                for (size_t si = 0; si < sizeof shorts / sizeof shorts[0]; si++)
                    for (int mr = 8; mr <= 40; mr += 32)
                        for (int sel = 0; sel < 2; sel++) {
                            MenuValueFit f;
                            int lw = w(labels[li]), lcol = L.value_x - 4 - L.label_x;
                            if (lw > lcol) lw = lcol;   // (the label is drawn cut to its column)
                            gfxhost__menu_value_fit(F, &L, lw, mr, values[vi], shorts[si], sel, 2500, &f);
                            seen[f.mode]++;
                            // the column: the standard one, or grown left, never into the label, the gap and the marks
                            CHECK(f.x <= L.value_x && f.x + f.w == L.value_x + L.value_w);
                            if (f.x < L.value_x) CHECK(f.x >= L.label_x + lw + MENU_VALUE_GAP + mr);
                            CHECK(f.tx == f.x + MENU_VALUE_ARROWS / 2 && f.tw == f.w - MENU_VALUE_ARROWS);
                            int tw = w(f.text);
                            switch (f.mode) {
                            case MENU_FIT_FULL: CHECK(f.x == L.value_x && !strcmp(f.text, values[vi]) && tw <= room); break;
                            case MENU_FIT_GROWN: CHECK(f.x < L.value_x && !strcmp(f.text, values[vi]) && tw <= f.tw && tw > room); break;
                            case MENU_FIT_MARQUEE:   // (selected only; the whole text, moved 0 .. its overflow)
                                CHECK(sel && !strcmp(f.text, values[vi]) && w(values[vi]) > f.tw);
                                CHECK(f.scroll >= 0 && f.scroll <= w(values[vi]) - f.tw);
                                break;
                            case MENU_FIT_SHORT:   // (unselected, the full text did not fit, the short form does)
                                CHECK(!sel && shorts[si][0] && !strcmp(f.text, shorts[si]) && tw <= f.tw && w(values[vi]) > f.tw);
                                break;
                            case MENU_FIT_CUT:   // (unselected, no short form that fits: the full text cut on a codepoint)
                                CHECK(!sel && tw <= f.tw && gfxhost__utf8_len(f.text) >= 0);
                                CHECK(!f.text[0] || strstr(f.text, ".."));
                                break;
                            default: CHECK(!"mode");
                            }
                        }
        // a short English value at the standard column: unchanged from before step 8 (same text, same place)
        MenuValueFit f;
        gfxhost__menu_value_fit(F, &L, w("Vsync"), 8, "On", "", true, 0, &f);
        CHECK(f.mode == MENU_FIT_FULL && f.x == L.value_x && f.w == L.value_w && !strcmp(f.text, "On"));
    }
    for (int m = 0; m < 5; m++) CHECK(seen[m] > 0);   // (the sets reach every rung of the ladder)
    printf("t_core_valuefit: modes full %d grown %d marquee %d short %d cut %d\n", seen[0], seen[1], seen[2], seen[3], seen[4]);
    if (fails) { fprintf(stderr, "t_core_valuefit: %d failures\n", fails); return 1; }
    printf("t_core_valuefit: PASS\n");
    return 0;
}
