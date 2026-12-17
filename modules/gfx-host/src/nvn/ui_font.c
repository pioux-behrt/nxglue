// The UI fonts: see ui_font.h.
// SPDX-License-Identifier: MIT
#include "ui_font.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// stb_truetype (public domain / MIT, the copy Dear ImGui vendors), private to this file
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#endif
#include "../../third_party/imgui/imstb_truetype.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// The embedded faces (build/gen/ui_font_*.c, tools/bin2c from third_party/fonts/)
extern const unsigned char gfxhost__ui_font_tiny5[], gfxhost__ui_font_inconsolata[], gfxhost__ui_font_barlow[], gfxhost__ui_font_m5x7[], gfxhost__ui_font_pixop16[], gfxhost__ui_font_barlow_med[];
extern const unsigned long gfxhost__ui_font_tiny5_size, gfxhost__ui_font_inconsolata_size, gfxhost__ui_font_barlow_size, gfxhost__ui_font_m5x7_size, gfxhost__ui_font_pixop16_size, gfxhost__ui_font_barlow_med_size;

const unsigned char *gfxhost__ui_font_data(int face, size_t *len) {
    switch (face) {
    case UI_FACE_OVERLAY: *len = gfxhost__ui_font_tiny5_size; return gfxhost__ui_font_tiny5;
    case UI_FACE_BODY: *len = gfxhost__ui_font_inconsolata_size; return gfxhost__ui_font_inconsolata;
    case UI_FACE_TITLE: *len = gfxhost__ui_font_barlow_size; return gfxhost__ui_font_barlow;
    case UI_FACE_OVL_M5X7: *len = gfxhost__ui_font_m5x7_size; return gfxhost__ui_font_m5x7;
    case UI_FACE_OVL_PO16: *len = gfxhost__ui_font_pixop16_size; return gfxhost__ui_font_pixop16;
    case UI_FACE_BARLOW_MED: *len = gfxhost__ui_font_barlow_med_size; return gfxhost__ui_font_barlow_med;
    default: *len = 0; return NULL;
    }
}

// A face once parsed: its em fraction of the row and its widths in em (the fonts are fixed: these are the same every run)
typedef struct {
    bool ok, tried;
    stbtt_fontinfo f;
    int upem;
    float ink_top, ink_bot;   // the ASCII ink's top and bottom, in em, above / below the baseline (bottom < 0)
    float adv_max;            // the widest advance, in em
    int cell1;                // the pixel faces: the grid cell at 1x, the widest ink of a letter or digit
    bool markless_done;       // the pixel faces: the recipes (below) whose letter the face draws as its bare base letter
    uint32_t markless;
} Face;
static Face faces[UI_FACES];

// The pixel faces: the native em in pixels (one font pixel = one screen pixel at 1x) and the 1x row height (the ink band, the
// capitals to the descenders, and a blank row above and below)
static const struct { int em, rh1; } pix_tab[UI_FACES] = {[UI_FACE_OVERLAY] = {8, 9}, [UI_FACE_OVL_M5X7] = {16, 11}, [UI_FACE_OVL_PO16] = {16, 13}};

static Face *face_get(int face) {
    if (face < 0 || face >= UI_FACES) return NULL;
    Face *F = &faces[face];
    if (F->tried) return F->ok ? F : NULL;
    F->tried = true;
    size_t len;
    const unsigned char *d = gfxhost__ui_font_data(face, &len);
    if (!d || len < 12 || !stbtt_InitFont(&F->f, d, stbtt_GetFontOffsetForIndex(d, 0))) return NULL;
    int x0, y0, x1, y1;
    stbtt_GetFontBoundingBox(&F->f, &x0, &y0, &x1, &y1);
    // units per em: the head table's (stbtt keeps it private; ScaleForMappingEmToPixels(1) is 1 / upem)
    F->upem = (int)lroundf(1.0f / stbtt_ScaleForMappingEmToPixels(&F->f, 1.0f));
    int top = 0, bot = 0, adv = 0;
    for (int c = 32; c <= 126; c++) {
        int a, lsb, bx0, by0, bx1, by1;
        stbtt_GetCodepointHMetrics(&F->f, c, &a, &lsb);
        if (a > adv) adv = a;
        if (stbtt_GetCodepointBox(&F->f, c, &bx0, &by0, &bx1, &by1)) {
            // (the rows' ink: letters and digits; brackets and | run past them by design and may touch the row's edge)
            bool body = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            if (body && by1 > top) top = by1;
            if (body && by0 < bot) bot = by0;
        }
    }
    if (gfxhost__ui_pixel(face)) {   // (the grid cell: the widest letter's or digit's ink, so M W m w fit and nothing is clipped)
        float sc1 = (float)pix_tab[face].em / (float)F->upem;
        for (int c = 32; c <= 126; c++) {
            bool body = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            int x0, y0, x1, y1;
            if (!body) continue;
            stbtt_GetCodepointBitmapBox(&F->f, c, sc1, sc1, &x0, &y0, &x1, &y1);
            if (x1 > F->cell1) F->cell1 = x1;
        }
    }
    F->ink_top = (float)top / (float)F->upem, F->ink_bot = (float)bot / (float)F->upem, F->adv_max = (float)adv / (float)F->upem;
    F->ok = F->upem > 0 && top > bot && adv > 0;
    return F->ok ? F : NULL;
}

int gfxhost__ui_s2(int face, int s2) {
    if (s2 < 2) s2 = 2;
    return gfxhost__ui_pixel(face) ? (s2 + 1) & ~1 : s2;
}
int gfxhost__ui_rh(int face, int s2) {
    s2 = gfxhost__ui_s2(face, s2);
    return gfxhost__ui_pixel(face) ? pix_tab[face].rh1 * (s2 / 2) : (9 * s2 + 1) / 2;
}

// The em in pixels at s2. OVERLAY: Tiny5's native 8 px em at 1x (one font pixel = 125 units = one screen pixel). BODY:
// the letters' ink fills 8/9 of the row, as the 8x8 font did. TITLE: the same em as the body
// at that row (Barlow is drawn a row of its own).
static float em_px(const Face *F, int face, int s2) {
    float row = 9.0f * (float)s2 / 2.0f;
    if (gfxhost__ui_pixel(face)) return (float)pix_tab[face].em;
    return row * 8.0f / 9.0f / (F->ink_top - F->ink_bot);
}
// The pixel faces are proportional (Tiny5's advances run 2 to 6 px at 1x: ink plus one blank column). The overlay's grid
// cell is the widest letter's or digit's ink (Tiny5 5, m5x7 7, Pixel Operator 8): M W m w fill it, the rest sit loose in it
// by a pixel or two. Glyphs start at the cell's left edge; the toasts use the glyphs' own advances.
int gfxhost__ui_cw(int face, int s2) {
    Face *F = face_get(face);
    s2 = gfxhost__ui_s2(face, s2);
    if (!F) return 4 * s2;
    if (gfxhost__ui_pixel(face)) return F->cell1 * (s2 / 2);
    return (int)lroundf(F->adv_max * em_px(F, face, s2));
}

static uint32_t ui_metric(Face *F, int face, uint32_t cp);
int gfxhost__ui_text_w(int face, int s2, const char *s) {
    if (!s) return 0;
    if (!gfxhost__ui_prop(face) && !gfxhost__ui_pixel(face)) return gfxhost__utf8_len(s) * gfxhost__ui_cw(face, s2);
    Face *F = face_get(face);
    if (!F) return gfxhost__utf8_len(s) * 4 * s2;
    s2 = gfxhost__ui_s2(face, s2);
    int k = gfxhost__ui_pixel(face) ? s2 / 2 : 1;   // (the pixel faces: their 1x advances times the whole scale)
    float sc = em_px(F, face, gfxhost__ui_pixel(face) ? 2 : s2) / (float)F->upem, w = 0;
    for (const char *p = s; *p;) {   // (a codepoint the face lacks measures as what it draws as: its base letter, its ASCII fold or '?')
        uint32_t cp = gfxhost__utf8_next(&p);
        int a, lsb, c = (int)ui_metric(F, face, cp);
        stbtt_GetCodepointHMetrics(&F->f, c, &a, &lsb);
        w += roundf((float)a * sc);
    }
    return (int)w * k;
}

// The glyph cache (UI i18n M1 step 3): an atlas has 256 slots; ASCII sits in slots 32..126 from the bake, any other
// codepoint is baked into a free slot (0..31, 127..255) on its first use and marked dirty for the GPU copy; when all 161
// are taken, the least recently used one is baked over. A codepoint the face cannot draw (below) draws as '?'.
static int ui_glyph(Face *F, uint32_t cp) { return cp >= 32 && cp <= 126 ? 1 : stbtt_FindGlyphIndex(&F->f, (int)cp) != 0; }

// UI i18n M1 step 4: a letter a pixel face lacks is composed at the bake from the face's own glyphs, a base letter plus a
// mark: the 16 Polish letters Pixel Operator 16 has no glyph for (m5x7 has them all; Tiny5 has no donor marks, so it
// composes none). ACUTE is the mark of the face's own o-acute (U+F3 less 'o'), DOT the dot of its 'i' (less the dotless i,
// U+131); each sits as far above the base's ink as above the donor's. OGONEK and STROKE are a few pixels drawn here
// (pix_compose; our own, MIT). A face that has the codepoint draws its own glyph, unless that glyph is its bare base letter
// (m5x7's C-acute is its C).
enum { MK_ACUTE, MK_DOT, MK_OGONEK, MK_STROKE };
static const struct { uint16_t cp; uint8_t base, mark; } recipes[] = {
    {0x104, 'A', MK_OGONEK}, {0x105, 'a', MK_OGONEK}, {0x106, 'C', MK_ACUTE}, {0x107, 'c', MK_ACUTE}, {0x118, 'E', MK_OGONEK},
    {0x119, 'e', MK_OGONEK}, {0x141, 'L', MK_STROKE}, {0x142, 'l', MK_STROKE}, {0x143, 'N', MK_ACUTE}, {0x144, 'n', MK_ACUTE},
    {0x15A, 'S', MK_ACUTE}, {0x15B, 's', MK_ACUTE}, {0x179, 'Z', MK_ACUTE}, {0x17A, 'z', MK_ACUTE}, {0x17B, 'Z', MK_DOT},
    {0x17C, 'z', MK_DOT}};
#define N_RECIPES (int)(sizeof recipes / sizeof recipes[0])
static bool same_bitmap(Face *F, float sc, int c1, int c2) {
    int w1, h1, w2, h2, x1, y1, x2, y2;
    unsigned char *b1 = stbtt_GetCodepointBitmap(&F->f, sc, sc, c1, &w1, &h1, &x1, &y1);
    unsigned char *b2 = stbtt_GetCodepointBitmap(&F->f, sc, sc, c2, &w2, &h2, &x2, &y2);
    bool same = b1 && b2 && w1 == w2 && h1 == h2 && x1 == x2 && y1 == y2;
    for (int i = 0; same && i < w1 * h1; i++) same = (b1[i] >= 128) == (b2[i] >= 128);
    stbtt_FreeBitmap(b1, NULL), stbtt_FreeBitmap(b2, NULL);
    return same;
}
static uint32_t markless(Face *F, int face) {   // (once per face)
    if (!F->markless_done) {
        F->markless_done = true;
        float sc1 = (float)pix_tab[face].em / (float)F->upem;
        for (int i = 0; i < N_RECIPES; i++)
            if (ui_glyph(F, recipes[i].cp) && same_bitmap(F, sc1, recipes[i].cp, recipes[i].base)) F->markless |= 1u << i;
    }
    return F->markless;
}
static int recipe_of(Face *F, int face, uint32_t cp) {
    if (!gfxhost__ui_pixel(face) || cp < 0x104 || cp > 0x17C) return -1;
    for (int i = 0; i < N_RECIPES; i++) {
        if (recipes[i].cp != cp) continue;
        if (ui_glyph(F, cp) && !(markless(F, face) >> i & 1u)) return -1;
        if (recipes[i].mark == MK_ACUTE && !ui_glyph(F, 0xF3)) return -1;
        if (recipes[i].mark == MK_DOT && !ui_glyph(F, 0x131)) return -1;
        return i;
    }
    return -1;
}
// Typographic marks a face lacks (m5x7 has no curly quotes or dashes) draw as their ASCII forms. The ellipsis has none:
// the strings use "..." (tests/core/t_core_fontcov.c checks every string's codepoints against every face).
static uint32_t ascii_fold(uint32_t cp) {
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: return '\'';
    case 0x201C: case 0x201D: case 0x201E: return '"';
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: return '-';
    case 0xA0: return ' ';
    default: return 0;
    }
}
// The codepoint whose glyph draws `cp` (its advance, and its ink but for a composed letter): its own, a composed letter's
// base, an ASCII fold, else '?'
static uint32_t ui_metric(Face *F, int face, uint32_t cp) {
    int r = recipe_of(F, face, cp);
    if (r >= 0) return recipes[r].base;
    if (cp && ui_glyph(F, cp)) return cp;
    uint32_t a = ascii_fold(cp);
    return a ? a : '?';
}
static int ui_has(Face *F, int face, uint32_t cp) { return cp && (cp == '?' || ui_metric(F, face, cp) != '?'); }
bool gfxhost__ui_has(int face, uint32_t cp) {
    Face *F = face_get(face);
    return F && ui_has(F, face, cp);
}
// Tiny5 (the overlay's smallest rung) is ASCII plus the degree sign and arrows: a box whose text needs another letter is
// drawn with m5x7, the next rung, instead (plan 2.2 option b); every other face is its own
int gfxhost__ui_face_for(int face, const char *s) {
    if (face != UI_FACE_OVERLAY || !s) return face;
    Face *F = face_get(face);
    if (!F) return face;
    for (const char *p = s; *p;)
        if (!ui_has(F, face, gfxhost__utf8_next(&p))) return UI_FACE_OVL_M5X7;
    return face;
}

// ---- the pixel faces' glyphs (step 4): drawn into a canvas taller than the row (PIX_UP rows above it, PIX_DN below), so the
// marks above accented capitals are kept; composed there (recipes), fitted into the row (pix_fit), then copied in
#define PIX_UP 8
#define PIX_DN 4
#define PIX_W 16
#define PIX_H (13 + PIX_UP + PIX_DN)   // (13: Pixel Operator's row, the tallest pixel face)
typedef uint8_t PixCanvas[PIX_H][PIX_W];

static void pix_draw(Face *F, const UiAtlas *a, uint32_t c, PixCanvas cv) {
    memset(cv, 0, sizeof(PixCanvas));
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&F->f, (int)c, a->sc, a->sc, &x0, &y0, &x1, &y1);
    int gw = x1 - x0, gh = y1 - y0;
    if (gw <= 0 || gh <= 0) return;
    uint8_t *tmp = malloc((size_t)gw * (size_t)gh);
    if (!tmp) return;
    stbtt_MakeCodepointBitmap(&F->f, tmp, gw, gh, gw, a->sc, a->sc, (int)c);
    for (int y = 0; y < gh; y++) {
        int py = PIX_UP + a->base + y0 + y;
        if (py < 0 || py >= PIX_H) continue;
        for (int x = 0; x < gw; x++) {
            int px = x0 + x;   // (glyphs start at the cell's left edge, as before)
            if (px >= 0 && px < PIX_W && tmp[y * gw + x] >= 128) cv[py][px] = 255;   // (a pixel font at its native size: whole pixels)
        }
    }
    free(tmp);
}
static bool pix_row_blank(PixCanvas cv, int y) {
    for (int x = 0; x < PIX_W; x++)
        if (cv[y][x]) return false;
    return true;
}
static bool pix_box(PixCanvas cv, int *t, int *b, int *l, int *r) {   // the ink's rows and columns; false: no ink
    *t = PIX_H, *b = -1, *l = PIX_W, *r = -1;
    for (int y = 0; y < PIX_H; y++)
        for (int x = 0; x < PIX_W; x++)
            if (cv[y][x]) {
                if (y < *t) *t = y;
                if (y > *b) *b = y;
                if (x < *l) *l = x;
                if (x > *r) *r = x;
            }
    return *b >= 0;
}
static void pix_set(PixCanvas cv, int x, int y) {
    if (x >= 0 && x < PIX_W && y >= 0 && y < PIX_H) cv[y][x] = 255;
}

// A recipe: the base letter, then its mark. ACUTE / DOT: the donor's mark (the donor less its base), as far above the base's
// ink top as it sits above the donor base's, and as far from the base's ink centre. OGONEK: a 3-row hook below the baseline
// under the right end of the base's last row. STROKE: a slash across the stem (the column with the most ink), one pixel
// each side of it, at mid height.
static void pix_compose(Face *F, const UiAtlas *a, int ri, PixCanvas cv) {
    pix_draw(F, a, recipes[ri].base, cv);
    int t, b, l, r;
    if (!pix_box(cv, &t, &b, &l, &r)) return;
    int base = PIX_UP + a->base;   // (the first row below the baseline)
    switch (recipes[ri].mark) {
    case MK_ACUTE: case MK_DOT: {
        static PixCanvas dm, db;
        pix_draw(F, a, recipes[ri].mark == MK_ACUTE ? 0xF3 : 'i', dm);
        pix_draw(F, a, recipes[ri].mark == MK_ACUTE ? 'o' : 0x131, db);
        int dt, dbt, dl, dr, mb = -1;
        if (!pix_box(db, &dt, &dbt, &dl, &dr)) return;
        for (int y = 0; y < PIX_H; y++)
            for (int x = 0; x < PIX_W; x++) {
                if (db[y][x]) dm[y][x] = 0;
                if (dm[y][x] && y > mb) mb = y;
            }
        if (mb < 0 || mb >= dt) return;   // (no mark above the donor's base)
        int dy = t - dt, dx = ((l + r) - (dl + dr)) / 2;
        for (int y = 0; y <= mb; y++)
            for (int x = 0; x < PIX_W; x++)
                if (dm[y][x]) pix_set(cv, x + dx, y + dy);
        break;
    }
    case MK_OGONEK: {
        int rx = -1;
        for (int x = PIX_W - 1; x >= 0 && rx < 0; x--)
            if (cv[base - 1][x]) rx = x;
        if (rx < 0) return;
        pix_set(cv, rx - 1, base), pix_set(cv, rx - 2, base + 1), pix_set(cv, rx - 1, base + 2), pix_set(cv, rx, base + 2);
        break;
    }
    case MK_STROKE: {
        int sx = l, most = -1;
        for (int x = l; x <= r; x++) {
            int n = 0;
            for (int y = t; y <= b; y++) n += cv[y][x] != 0;
            if (n > most) most = n, sx = x;
        }
        int m = (t + base - 1) / 2;
        pix_set(cv, sx - 1, m + 1), pix_set(cv, sx + 1, m - 1);
        break;
    }
    }
}

// Fit a glyph whose ink runs above the row (an accented capital: the pixel rows have no room above the capitals, and the
// row height stays, plan 2.2) by taking rows out one at a time, each shifting the rows above it down: first a second blank
// row between the mark and the letter, or the one over a letter shorter than the row (x-height: the mark then sits on it,
// as the faces' own small accented letters do), then a row of the letter identical to the one above it (of those the one in the
// longest run, so the two halves of an E or an A lose one each; the letter's first and last rows stay), then the one blank
// row between them (the mark then touches the letter), last the letter's row most like the one above it. The capital comes
// out shorter, its mark whole, on the baseline.
// Ink above the row with no letter below it (quotes, brackets) is left as it was (clipped by the row).
static bool pix_over(PixCanvas cv) {   // ink above the row
    for (int y = 0; y < PIX_UP; y++)
        if (!pix_row_blank(cv, y)) return true;
    return false;
}
static void pix_fit(PixCanvas cv, int base) {
    int y = 0;
    while (y < PIX_H && pix_row_blank(cv, y)) y++;    // (the mark's top)
    while (y < PIX_H && !pix_row_blank(cv, y)) y++;   // (below the mark: the first gap row)
    int g0 = y;
    while (y < PIX_H && pix_row_blank(cv, y)) y++;
    int b0 = y;   // (the letter's first row)
    if (g0 >= base || b0 >= base) return;
    bool small = b0 > PIX_UP;   // (a letter below the row's top: lower case)
    for (int guard = 0; guard < PIX_UP && pix_over(cv); guard++) {
        int cut = -1, best = 1 << 30;   // (a row of the letter: identical to the one above first, of those the longest run)
        for (int r = b0 + 1; r <= base - 2; r++) {
            int d = 0, run = 1;
            for (int x = 0; x < PIX_W; x++) d += cv[r][x] != cv[r - 1][x];
            for (int k = r + 1; k < base && !memcmp(cv[k], cv[r], PIX_W); k++) run++;
            for (int k = r - 1; k >= b0 && !memcmp(cv[k], cv[r], PIX_W); k--) run++;
            if (d * 64 - run < best) best = d * 64 - run, cut = r;
        }
        // (a gap row: a spare one; the one over a short letter (the face's own small accented letters sit on theirs); else the
        // last one before changing the letter)
        if (b0 - g0 >= 2 || (b0 - g0 == 1 && (small || cut < 0 || best >= 0))) cut = g0, g0++;
        else if (cut < 0) return;
        else g0++, b0++;
        memmove(cv[1], cv[0], (size_t)cut * PIX_W);
        memset(cv[0], 0, PIX_W);
    }
}

static void bake_slot(Face *F, UiAtlas *a, int slot, uint32_t c) {
    int adv, lsb, x0, y0, x1, y1, cw = a->cw, rh = a->rh, face = a->face;
    float sc = a->sc;
    int cx = (slot % UI_ATLAS_COLS) * cw, cy = (slot / UI_ATLAS_COLS) * rh;
    for (int y = 0; y < rh; y++) memset(a->px + (size_t)(cy + y) * (size_t)a->w + (size_t)cx, 0, (size_t)cw);
    a->cp[slot] = c;
    if (gfxhost__ui_pixel(face)) {   // (the pixel faces: drawn whole, composed and fitted into the row, step 4)
        static PixCanvas cv;
        uint32_t m = ui_metric(F, face, c);
        int ri = recipe_of(F, face, c);
        stbtt_GetCodepointHMetrics(&F->f, (int)m, &adv, &lsb);
        a->adv[slot] = (uint8_t)lroundf((float)adv * sc);
        if (ri >= 0) pix_compose(F, a, ri, cv);
        else pix_draw(F, a, m, cv);
        pix_fit(cv, PIX_UP + a->base);
        for (int y = 0; y < rh; y++)
            for (int x = 0; x < cw && x < PIX_W; x++) a->px[(size_t)(cy + y) * (size_t)a->w + (size_t)(cx + x)] = cv[PIX_UP + y][x];
        return;
    }
    stbtt_GetCodepointHMetrics(&F->f, (int)c, &adv, &lsb);
    a->adv[slot] = (uint8_t)(gfxhost__ui_prop(face) || gfxhost__ui_pixel(face) ? lroundf((float)adv * sc) : cw);   // (the proportional faces: their own advances)
    stbtt_GetCodepointBitmapBox(&F->f, (int)c, sc, sc, &x0, &y0, &x1, &y1);
    int gw = x1 - x0, gh = y1 - y0;
    if (gw <= 0 || gh <= 0) return;
    // the glyph's origin in its cell: monospaced faces centre the advance in the cell (Tiny5 is proportional: its
    // narrow glyphs sit in the middle of the overlay's fixed cell); the title keeps its own bearing, 1 px in
    int ox = gfxhost__ui_prop(face) ? 1 : gfxhost__ui_pixel(face) ? 0 : (int)floorf(((float)cw - (float)adv * sc) / 2.0f + 0.5f);
    uint8_t *tmp = malloc((size_t)gw * (size_t)gh);
    if (!tmp) return;
    stbtt_MakeCodepointBitmap(&F->f, tmp, gw, gh, gw, sc, sc, (int)c);
    for (int y = 0; y < gh; y++) {
        int py = a->base + y0 + y;
        if (py < 0 || py >= rh) continue;
        for (int x = 0; x < gw; x++) {
            int px = ox + x0 + x;
            if (px < 0 || px >= cw) continue;
            uint8_t v = tmp[y * gw + x];
            if (gfxhost__ui_pixel(face)) v = v >= 128 ? 255 : 0;   // (a pixel font at its native size: whole pixels)
            a->px[(size_t)(cy + py) * (size_t)a->w + (size_t)(cx + px)] = v;
        }
    }
    free(tmp);
}

bool gfxhost__ui_atlas_bake(int face, int s2, UiAtlas *a) {
    memset(a, 0, sizeof *a);
    Face *F = face_get(face);
    if (!F) return false;
    int bs2 = gfxhost__ui_pixel(face) ? 2 : gfxhost__ui_s2(face, s2);   // (the pixel faces: baked at 1x)
    float em = em_px(F, face, bs2), sc = em / (float)F->upem;
    int rh = gfxhost__ui_rh(face, bs2);
    int cw = gfxhost__ui_pixel(face) ? gfxhost__ui_cw(face, 2) : gfxhost__ui_prop(face) ? (int)ceilf(F->adv_max * em) + 2 : gfxhost__ui_cw(face, bs2);
    a->face = face, a->s2 = bs2, a->cw = cw, a->rh = rh, a->sc = sc;
    a->w = UI_ATLAS_COLS * cw, a->h = UI_ATLAS_ROWS * rh;
    a->px = calloc((size_t)a->w * (size_t)a->h, 1);
    if (!a->px) return false;
    // the baseline: the ink band centred in the row (OVERLAY: whole pixels, one blank row at the bottom as the 8x8 font had)
    float band = (F->ink_top - F->ink_bot) * em;
    a->base = gfxhost__ui_pixel(face) ? (int)lroundf(F->ink_top * em) + (rh - 1 - (int)lroundf(band)) / 2
                                      : (int)lroundf(((float)rh - band) / 2.0f + F->ink_top * em);
    for (uint32_t c = 32; c <= 126; c++) bake_slot(F, a, (int)c, c);
    return true;
}

int gfxhost__ui_atlas_slot(UiAtlas *a, uint32_t cp) {
    if (cp >= 32 && cp <= 126) return (int)cp;
    Face *F = a->px ? face_get(a->face) : NULL;
    if (!F || cp == 0 || !ui_has(F, a->face, cp)) return '?';
    uint32_t now = ++a->clock;
    int lru = -1;
    for (int s = 0; s < UI_SLOTS; s++) {
        if (s == 32) s = 127;   // (the ASCII slots are fixed)
        if (a->cp[s] == cp) { a->used[s] = now; return s; }
        if (lru < 0 || a->used[s] < a->used[lru]) lru = s;   // (a free slot has used 0: taken first)
    }
    bake_slot(F, a, lru, cp);
    a->used[lru] = now;
    a->dirty[lru >> 5] |= 1u << (lru & 31);
    a->bakes++;
    return lru;
}

void gfxhost__ui_atlas_free(UiAtlas *a) {
    free(a->px);
    a->px = NULL;
}
