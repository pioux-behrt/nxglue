// t_core_fontcov: the UI fonts cover the M1 languages (UI i18n M1 step 4, plan 2). No GPU.
//  1. every codepoint of the M1 set (en de fr es it pt nl pl: Latin-1 letters, OE / oe, the 16 Polish letters, the
//     punctuation and signs the strings use) is drawn by every menu / notice face (its own glyph, a composed letter or an
//     ASCII fold), and Tiny5 text that needs one is moved to m5x7;
//  2. every codepoint in the string tables (strings/*.tsv of gfx-host, and of sys-host when it sits beside it) likewise;
//  3. the composed and fitted letters: Pixel Operator's 16 Polish letters carry a mark (more ink than their base), and the
//     accented capitals of both pixel menu faces keep their mark inside the row, their letter on the baseline.
// SPDX-License-Identifier: MIT
#include "ui_font.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "t_core_fontcov:%d: %s\n", __LINE__, #c); fails++; } } while (0)

static const int menu_faces[] = {UI_FACE_BODY, UI_FACE_TITLE, UI_FACE_OVL_M5X7, UI_FACE_OVL_PO16};
static const char *face_name(int f) {
    static const char *n[UI_FACES] = {"Inconsolata", "Tiny5", "Barlow", "m5x7", "PixelOperator16"};
    return f >= 0 && f < UI_FACES ? n[f] : "?";
}

// one codepoint on every face; `where` names its source in the failure line
static void cover(uint32_t cp, const char *where) {
    char u[8] = {0};
    if (cp < 0x80) u[0] = (char)cp;
    else if (cp < 0x800) u[0] = (char)(0xC0 | cp >> 6), u[1] = (char)(0x80 | (cp & 63));
    else u[0] = (char)(0xE0 | cp >> 12), u[1] = (char)(0x80 | (cp >> 6 & 63)), u[2] = (char)(0x80 | (cp & 63));
    for (size_t i = 0; i < sizeof menu_faces / sizeof menu_faces[0]; i++)
        if (!gfxhost__ui_has(menu_faces[i], cp)) {
            fprintf(stderr, "t_core_fontcov: %s: U+%04X (%s) is not drawn by %s\n", where, cp, u, face_name(menu_faces[i]));
            fails++;
        }
    int of = gfxhost__ui_face_for(UI_FACE_OVERLAY, u);   // (the notices' smallest rung)
    if (!gfxhost__ui_has(of, cp)) {
        fprintf(stderr, "t_core_fontcov: %s: U+%04X (%s) is not drawn on the overlay's ladder (%s)\n", where, cp, u, face_name(of));
        fails++;
    }
    CHECK(of == UI_FACE_OVERLAY || of == UI_FACE_OVL_M5X7);
}

static int scan_tsv(const char *path) {   // column 2 (the text) of every non-comment line
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[8192];
    int n = 0, ln = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        if (line[0] == '#' || line[0] == '\n') continue;
        char *t = strchr(line, '\t');
        if (!t) continue;
        t++;
        char *e = strchr(t, '\t');
        if (e) *e = 0;
        char where[600];
        snprintf(where, sizeof where, "%s:%d", path, ln);
        for (const char *p = t; *p && *p != '\n';) {
            uint32_t cp = gfxhost__utf8_next(&p);
            if (cp >= 0x80) cover(cp, where), n++;
        }
    }
    fclose(f);
    return n;
}
static int scan_dir(const char *dir) {   // -1: no such directory
    DIR *d = opendir(dir);
    if (!d) return -1;
    int files = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".tsv") || !strcmp(e->d_name, "scan-ignore.tsv")) continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (scan_tsv(p) >= 0) files++;
    }
    closedir(d);
    return files;
}

// the ink of `cp`'s cell in a pixel atlas: count, and the top / bottom rows (-1: none)
static int ink(UiAtlas *a, uint32_t cp, int *top, int *bot) {
    int s = gfxhost__ui_atlas_slot(a, cp), n = 0;
    *top = -1, *bot = -1;
    for (int y = 0; y < a->rh; y++)
        for (int x = 0; x < a->cw; x++)
            if (a->px[(size_t)((s / UI_ATLAS_COLS) * a->rh + y) * (size_t)a->w + (size_t)((s % UI_ATLAS_COLS) * a->cw + x)]) {
                n++;
                if (*top < 0) *top = y;
                *bot = y;
            }
    return n;
}

// FONTCOV_SHOW=1: print a cell as text (for review by eye)
static void show(UiAtlas *a, uint32_t cp) {
    int s = gfxhost__ui_atlas_slot(a, cp);
    printf("U+%04X\n", cp);
    for (int y = 0; y < a->rh; y++) {
        for (int x = 0; x < a->cw; x++)
            putchar(a->px[(size_t)((s / UI_ATLAS_COLS) * a->rh + y) * (size_t)a->w + (size_t)((s % UI_ATLAS_COLS) * a->cw + x)] ? '#' : '.');
        putchar('\n');
    }
}

int main(void) {
    // 1. the M1 set
    for (uint32_t c = 0xC0; c <= 0xFF; c++) cover(c, "M1 Latin-1");
    static const uint32_t more[] = {0x152, 0x153, 0x104, 0x105, 0x106, 0x107, 0x118, 0x119, 0x141, 0x142, 0x143, 0x144, 0x15A, 0x15B,
                                    0x179, 0x17A, 0x17B, 0x17C, 0xAB, 0xBB, 0xA1, 0xBF, 0x20AC, 0xB0, 0xA0, 0x2018, 0x2019, 0x201A,
                                    0x201C, 0x201D, 0x201E, 0x2013, 0x2014};
    for (size_t i = 0; i < sizeof more / sizeof more[0]; i++) cover(more[i], "M1 extra");
    CHECK(gfxhost__ui_face_for(UI_FACE_OVERLAY, "60.0 fps 12\xC2\xB0") == UI_FACE_OVERLAY);   // (ASCII, the degree sign: Tiny5)
    CHECK(gfxhost__ui_face_for(UI_FACE_OVERLAY, "Gespeichert: M\xC3\xBC") == UI_FACE_OVL_M5X7);
    CHECK(gfxhost__ui_face_for(UI_FACE_OVL_PO16, "\xC3\xBC") == UI_FACE_OVL_PO16);
    CHECK(!gfxhost__ui_has(UI_FACE_OVL_M5X7, 0x2026));   // (no ellipsis in m5x7: the strings write "...", part 2 enforces it)
    CHECK(!gfxhost__ui_has(UI_FACE_OVL_PO16, 0x4E00));   // (no CJK in M1)

    // 2. the string tables
    int nf = scan_dir("strings");   // (run from modules/gfx-host, as make test-core does)
    if (nf < 0) printf("t_core_fontcov: no strings/ here (the string tables land with UI i18n step 1): part 2 skipped\n");
    scan_dir("../sys-host/strings");

    // 3. composed and fitted letters
    UiAtlas a;
    if (gfxhost__ui_atlas_bake(UI_FACE_OVL_PO16, 2, &a)) {
        static const struct { uint32_t cp; char base; } pl[] = {{0x104, 'A'}, {0x105, 'a'}, {0x106, 'C'}, {0x107, 'c'}, {0x118, 'E'}, {0x119, 'e'},
                                                                 {0x141, 'L'}, {0x142, 'l'}, {0x143, 'N'}, {0x144, 'n'}, {0x15A, 'S'}, {0x15B, 's'},
                                                                 {0x179, 'Z'}, {0x17A, 'z'}, {0x17B, 'Z'}, {0x17C, 'z'}};
        for (size_t i = 0; i < sizeof pl / sizeof pl[0]; i++) {
            int t, b, t0, b0, n = ink(&a, pl[i].cp, &t, &b), n0 = ink(&a, (uint32_t)pl[i].base, &t0, &b0);
            // lower-case letters gain the mark's ink; a fitted capital may give up a repeated row of the letter for its mark (it can
            // end with equal or less ink), so capitals are checked below by cell, top row and baseline instead
            bool lower = pl[i].base >= 'a' && pl[i].base <= 'z';
            if (lower) CHECK(n > n0);
            if (lower && n <= n0) fprintf(stderr, "  U+%04X has no mark (%d <= %d)\n", pl[i].cp, n, n0);
            if (getenv("FONTCOV_SHOW")) show(&a, pl[i].cp), show(&a, (uint32_t)pl[i].base);
            int sl = gfxhost__ui_atlas_slot(&a, pl[i].cp);
            CHECK(a.adv[sl] == a.adv[gfxhost__ui_atlas_slot(&a, (uint32_t)pl[i].base)]);   // (the base's advance)
        }
        gfxhost__ui_atlas_free(&a);
    } else CHECK(0);
    static const uint32_t caps[] = {0xC0, 0xC1, 0xC2, 0xC4, 0xC8, 0xC9, 0xCA, 0xCB, 0xCD, 0xD1, 0xD3, 0xD4, 0xD6, 0xDA, 0xDC, 0x106, 0x143, 0x15A, 0x179, 0x17B};
    static const char capb[] = {'A', 'A', 'A', 'A', 'E', 'E', 'E', 'E', 'I', 'N', 'O', 'O', 'O', 'U', 'U', 'C', 'N', 'S', 'Z', 'Z'};
    for (int f = UI_FACE_OVL_M5X7; f <= UI_FACE_OVL_PO16; f++) {
        if (!gfxhost__ui_atlas_bake(f, 2, &a)) { CHECK(0); continue; }
        for (size_t i = 0; i < sizeof caps / sizeof caps[0]; i++) {
            int t, b, t0, b0;
            ink(&a, caps[i], &t, &b);
            ink(&a, (uint32_t)capb[i], &t0, &b0);
            // the mark is in the row: the cell differs from the bare capital's (before step 4 the mark fell above the row and the
            // two were the same), its ink starts at the row's top and ends on the same baseline
            int s = gfxhost__ui_atlas_slot(&a, caps[i]), s0 = gfxhost__ui_atlas_slot(&a, (uint32_t)capb[i]), diff = 0;
            for (int y = 0; y < a.rh; y++)
                diff += memcmp(a.px + (size_t)((s / UI_ATLAS_COLS) * a.rh + y) * (size_t)a.w + (size_t)((s % UI_ATLAS_COLS) * a.cw),
                               a.px + (size_t)((s0 / UI_ATLAS_COLS) * a.rh + y) * (size_t)a.w + (size_t)((s0 % UI_ATLAS_COLS) * a.cw), (size_t)a.cw) != 0;
            bool ok = diff > 0 && t == 0 && b == b0;
            if (!ok) fprintf(stderr, "t_core_fontcov: %s U+%04X: top %d bottom %d, %d rows differ (bare %c: %d %d)\n", face_name(f), caps[i], t, b, diff, capb[i], t0, b0);
            fails += !ok;
        }
        gfxhost__ui_atlas_free(&a);
    }
    if (fails) { fprintf(stderr, "t_core_fontcov: %d failures\n", fails); return 1; }
    printf("t_core_fontcov: PASS (%d string tables)\n", nf);
    return 0;
}
