// tests/core/t_core_utf8.c: the UI text path's UTF-8 (UI i18n M1 step 2): the decoder (valid, truncated, overlong,
// surrogate, 4-byte, NUL), codepoint counts and cuts, and that widths, fits and wraps count codepoints and never end
// inside a sequence, with ASCII text exactly as before (the byte-per-character results).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu.h"
#include "ui_font.h"
#include "utf8.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// every codepoint of s, then the number of bytes read; out[] gets them
static int decode(const char *s, uint32_t *out, int cap, int *bytes) {
    const char *p = s;
    int n = 0;
    for (uint32_t c; (c = gfxhost__utf8_next(&p)) && n < cap;) out[n++] = c;
    *bytes = (int)(p - s);
    return n;
}
// true when s is valid UTF-8 (no U+FFFD from a bad byte; the tests' strings hold no real U+FFFD)
static int valid(const char *s) {
    for (uint32_t c; (c = gfxhost__utf8_next(&s));) if (c == 0xFFFD) return 0;
    return 1;
}

int main(void) {
    uint32_t c[16];
    int b, n;
    // the decoder
    n = decode("Az~", c, 16, &b);
    CHECK(n == 3 && c[0] == 'A' && c[1] == 'z' && c[2] == '~' && b == 3);
    n = decode("\xC3\xA9", c, 16, &b);                       // é, 2 bytes
    CHECK(n == 1 && c[0] == 0xE9 && b == 2);
    n = decode("\xC5\x82\xE2\x80\xA6\xE2\x82\xAC", c, 16, &b);   // ł … €
    CHECK(n == 3 && c[0] == 0x142 && c[1] == 0x2026 && c[2] == 0x20AC && b == 8);
    n = decode("\xF0\x9F\x98\x80!", c, 16, &b);              // U+1F600, 4 bytes
    CHECK(n == 2 && c[0] == 0x1F600 && c[1] == '!' && b == 5);
    n = decode("\xF4\x8F\xBF\xBF", c, 16, &b);               // U+10FFFF, the last one
    CHECK(n == 1 && c[0] == 0x10FFFF);
    n = decode("\xF4\x90\x80\x80", c, 16, &b);               // past U+10FFFF: 4 bad bytes
    CHECK(n == 4 && c[0] == 0xFFFD && c[3] == 0xFFFD);
    n = decode("a\xC3", c, 16, &b);                          // truncated at the end: one bad byte, then the NUL
    CHECK(n == 2 && c[0] == 'a' && c[1] == 0xFFFD && b == 2);
    n = decode("\xE2\x82z", c, 16, &b);                      // truncated in the middle: the next byte is read again
    CHECK(n == 3 && c[0] == 0xFFFD && c[1] == 0xFFFD && c[2] == 'z');
    n = decode("\xC0\x80\xC1\xBF", c, 16, &b);               // overlong 2-byte forms
    CHECK(n == 4 && c[0] == 0xFFFD && c[1] == 0xFFFD && c[2] == 0xFFFD && c[3] == 0xFFFD);
    n = decode("\xE0\x80\xAF", c, 16, &b);                   // overlong 3-byte '/'
    CHECK(n == 3 && c[0] == 0xFFFD);
    n = decode("\xF0\x80\x80\xAF", c, 16, &b);               // overlong 4-byte '/'
    CHECK(n == 4 && c[0] == 0xFFFD);
    n = decode("\xED\xA0\x80", c, 16, &b);                   // a surrogate (U+D800)
    CHECK(n == 3 && c[0] == 0xFFFD);
    n = decode("\x80\xBFx\xF8\xFF", c, 16, &b);              // stray continuations, 0xF8, 0xFF
    CHECK(n == 5 && c[0] == 0xFFFD && c[1] == 0xFFFD && c[2] == 'x' && c[3] == 0xFFFD && c[4] == 0xFFFD);
    { const char *p = ""; CHECK(gfxhost__utf8_next(&p) == 0 && gfxhost__utf8_next(&p) == 0 && *p == 0); }   // NUL: stays
    // counts, prefixes, pads
    CHECK(gfxhost__utf8_len(NULL) == 0 && gfxhost__utf8_len("") == 0 && gfxhost__utf8_len("abc") == 3);
    CHECK(gfxhost__utf8_len("Fran\xC3\xA7" "ais") == 8 && gfxhost__utf8_len("\xC3") == 1);
    CHECK(gfxhost__utf8_prefix("abcdef", 3) == 3 && gfxhost__utf8_prefix("ab", 9) == 2 && gfxhost__utf8_prefix("x", 0) == 0);
    CHECK(gfxhost__utf8_prefix("\xC3\xA9\xC3\xA9z", 1) == 2 && gfxhost__utf8_prefix("\xC3\xA9\xC3\xA9z", 2) == 4);
    CHECK(gfxhost__utf8_pad("abc", 6) == 6 && gfxhost__utf8_pad("\xC3\xA9t\xC3\xA9", 6) == 8 && gfxhost__utf8_pad("\xC3\xA9t\xC3\xA9", 2) == 3);
    {   // the printf forms the menu uses: "%-*.*s" pads and cuts by codepoint
        char o[32];
        const char *s = "\xC3\xA9t\xC3\xA9";   // été
        snprintf(o, sizeof o, "[%-*.*s]", gfxhost__utf8_pad(s, 5), gfxhost__utf8_prefix(s, 5), s);
        CHECK(!strcmp(o, "[\xC3\xA9t\xC3\xA9  ]"));
        snprintf(o, sizeof o, "[%-*.*s]", gfxhost__utf8_pad(s, 2), gfxhost__utf8_prefix(s, 2), s);
        CHECK(!strcmp(o, "[\xC3\xA9t]"));
        snprintf(o, sizeof o, "[%-*.*s]", gfxhost__utf8_pad("abcdef", 4), gfxhost__utf8_prefix("abcdef", 4), "abcdef");
        CHECK(!strcmp(o, "[abcd]"));   // (ASCII: as "%-4.4s")
    }
    // widths: one codepoint, one glyph; a codepoint no face has (U+4E00, U+3042: CJK is M2) measures as its '?'
    for (int f = 0; f < UI_FACES; f++) {
        int wq = gfxhost__ui_text_w(f, 2, "a?b"), we = gfxhost__ui_text_w(f, 2, "a\xE4\xB8\x80" "b");
        CHECK(wq > 0 && we == wq);
        CHECK(gfxhost__ui_text_w(f, 2, "\xE3\x81\x82") == gfxhost__ui_text_w(f, 2, "?"));
        CHECK(gfxhost__ui_text_w(f, 4, "Fran\xE4\xB8\x80" "ais") == gfxhost__ui_text_w(f, 4, "Fran?ais"));
    }
    // fit: cuts whole codepoints; ASCII exactly as the byte loop did
    {
        char o[64], q[64];
        const char *s = "R\xE4\xB8\x80solution d'\xE4\xB8\x80" "cran";   // (a 3-byte stand-in the faces lack: measured as '?')
        int full = gfxhost__ui_text_w(UI_FACE_OVL_PO16, 2, s);
        for (int w = 0; w <= full; w++) {
            gfxhost__menu_fit(UI_FACE_OVL_PO16, s, w, o, sizeof o);
            CHECK(valid(o));
            CHECK(gfxhost__ui_text_w(UI_FACE_OVL_PO16, 2, o) <= w || !o[0]);
            // the same cut as the ASCII stand-in (é -> ?): the same number of codepoints kept
            gfxhost__menu_fit(UI_FACE_OVL_PO16, "R?solution d'?cran", w, q, sizeof q);
            CHECK(gfxhost__utf8_len(o) == gfxhost__utf8_len(q));
        }
        gfxhost__menu_fit(UI_FACE_OVL_PO16, s, full, o, sizeof o);
        CHECK(!strcmp(o, s));
        gfxhost__menu_fit(UI_FACE_OVL_PO16, "Resolution", gfxhost__ui_text_w(UI_FACE_OVL_PO16, 2, "Reso.."), o, sizeof o);
        CHECK(!strcmp(o, "Reso.."));
    }
    // wrap: lines end between codepoints, at the last space that fit
    {
        char L[4][128], A[4][128];
        const char *s = "L'\xE4\xB8\x80" "cran d\xE4\xB8\x80" "file \xE4\xB8\x80 l'envers pendant la pr\xE4\xB8\x80" "visualisation";
        char a[128];
        snprintf(a, sizeof a, "%s", s);
        for (char *p = a; *p; p++) if ((unsigned char)*p >= 0x80) { if (((unsigned char)*p & 0xC0) == 0xC0) *p = '?'; else memmove(p, p + 1, strlen(p)), p--; }
        for (int w = 40; w < 400; w += 7) {
            int n1 = gfxhost__menu_wrap(UI_FACE_OVL_PO16, s, w, L, 4), n2 = gfxhost__menu_wrap(UI_FACE_OVL_PO16, a, w, A, 4);
            CHECK(n1 == n2);
            for (int i = 0; i < n1 && i < n2; i++) {
                CHECK(valid(L[i]));
                CHECK(gfxhost__utf8_len(L[i]) == gfxhost__utf8_len(A[i]));
            }
        }
    }
    // the glyph cache (step 3): ASCII in its own slots; another codepoint baked into a free slot on first use (dirty),
    // the same slot after; '?' for one the face lacks; LRU reuse when the 161 free slots are taken; ASCII never moves
    {
        UiAtlas at;
        CHECK(gfxhost__ui_atlas_bake(UI_FACE_OVL_PO16, 2, &at) && at.bakes == 0 && !at.dirty[0] && !at.dirty[7]);
        CHECK(gfxhost__ui_atlas_slot(&at, 'A') == 'A' && gfxhost__ui_atlas_slot(&at, ' ') == ' ' && at.bakes == 0);
        int e = gfxhost__ui_atlas_slot(&at, 0xE9);   // é: Pixel Operator has it
        CHECK(e != '?' && (e < 32 || e > 126) && at.bakes == 1 && (at.dirty[e >> 5] >> (e & 31) & 1u));
        CHECK(gfxhost__ui_atlas_slot(&at, 0xE9) == e && at.bakes == 1 && at.cp[e] == 0xE9 && at.adv[e] > 0);
        int lit = 0;
        for (int y = 0; y < at.rh; y++)
            for (int x = 0; x < at.cw; x++) lit += at.px[(size_t)((e / UI_ATLAS_COLS) * at.rh + y) * (size_t)at.w + (size_t)((e % UI_ATLAS_COLS) * at.cw + x)] != 0;
        CHECK(lit > 0);
        CHECK(gfxhost__ui_text_w(UI_FACE_OVL_PO16, 2, "\xC3\xA9") == at.adv[e]);   // (widths use the glyph's own advance)
        CHECK(gfxhost__ui_text_w(UI_FACE_OVL_PO16, 4, "\xC3\xA9") == 2 * at.adv[e]);
        CHECK(gfxhost__ui_atlas_slot(&at, 0x4E00) == '?' && gfxhost__ui_atlas_slot(&at, 0) == '?' && at.bakes == 1);   // (no CJK in M1)
        gfxhost__ui_atlas_free(&at);
        CHECK(gfxhost__ui_atlas_bake(UI_FACE_OVERLAY, 2, &at));   // Tiny5: ASCII, the degree sign and arrows only
        CHECK(gfxhost__ui_atlas_slot(&at, 0xE9) == '?' && gfxhost__ui_atlas_slot(&at, 0xB0) != '?');
        CHECK(gfxhost__ui_text_w(UI_FACE_OVERLAY, 2, "\xC3\xA9") == gfxhost__ui_text_w(UI_FACE_OVERLAY, 2, "?"));
        gfxhost__ui_atlas_free(&at);
        // LRU: m5x7 has U+A1..U+17E; take 161 of them, then one more reuses the least recently used slot
        CHECK(gfxhost__ui_atlas_bake(UI_FACE_OVL_M5X7, 2, &at));
        uint32_t cps[200];
        int nc = 0, sl[200];
        for (uint32_t c = 0xA1; c <= 0x17E && nc < 162; c++) if (gfxhost__ui_atlas_slot(&at, c) != '?') cps[nc] = c, sl[nc++] = gfxhost__ui_atlas_slot(&at, c);
        CHECK(nc == 162);
        int dup = 0;
        for (int i = 0; i < 161; i++) for (int j = i + 1; j < 161; j++) dup += sl[i] == sl[j];
        CHECK(dup == 0 && sl[161] == sl[0] && at.cp[sl[0]] == cps[161]);   // (the first is the least recently used)
        for (int i = 0; i < 161; i++) CHECK(sl[i] < 32 || sl[i] > 126);
        CHECK(gfxhost__ui_atlas_slot(&at, 'A') == 'A');
        gfxhost__ui_atlas_free(&at);
    }
    // glyph sheets for the shots (I18N_SHEET_DIR=<dir>: one PGM a face, ASCII + Latin-1 + Latin Extended-A + the punctuation
    // the M1 languages use, the atlas cells as they are baked; no file without the variable)
    {
        const char *dir = getenv("I18N_SHEET_DIR");
        static const uint32_t punct[] = {0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E, 0x2026, 0x20AC};
        for (int f = 0; dir && f < UI_FACES; f++) {
            uint32_t list[400];
            int nl = 0;
            for (uint32_t c = 0xA0; c <= 0x17F; c++) list[nl++] = c;
            for (size_t i = 0; i < sizeof punct / sizeof punct[0]; i++) list[nl++] = punct[i];
            UiAtlas at;
            if (!gfxhost__ui_atlas_bake(f, 4, &at)) continue;
            int cols = 32, rows = (95 + nl + cols - 1) / cols, W = cols * at.cw, H = rows * at.rh;
            unsigned char *img = calloc((size_t)W * (size_t)H, 1);
            for (int i = 0; img && i < 95 + nl; i++) {
                int s = gfxhost__ui_atlas_slot(&at, i < 95 ? (uint32_t)(32 + i) : list[i - 95]);
                for (int y = 0; y < at.rh; y++)
                    memcpy(img + (size_t)((i / cols) * at.rh + y) * (size_t)W + (size_t)((i % cols) * at.cw),
                           at.px + (size_t)((s / UI_ATLAS_COLS) * at.rh + y) * (size_t)at.w + (size_t)((s % UI_ATLAS_COLS) * at.cw), (size_t)at.cw);
            }
            char path[512];
            snprintf(path, sizeof path, "%s/face%d.pgm", dir, f);
            FILE *o = img ? fopen(path, "wb") : NULL;
            if (o) { fprintf(o, "P5\n%d %d\n255\n", W, H); fwrite(img, 1, (size_t)W * (size_t)H, o); fclose(o); }
            free(img);
            gfxhost__ui_atlas_free(&at);
        }
    }
    if (fails) { fprintf(stderr, "t_core_utf8: %d failures\n", fails); return 1; }
    printf("t_core_utf8: PASS\n");
    return 0;
}
