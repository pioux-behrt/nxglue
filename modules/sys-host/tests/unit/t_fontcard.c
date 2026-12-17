// tests/unit/t_fontcard.c: the font test card (tools/fontcard.c) on a synthetic font with a known missing set. No OS font,
// no console data: the TrueType file is built here (square glyphs, a format-12 cmap). SPDX-License-Identifier: MIT
#include "../th.h"
#include "fontcard.h"

static void be16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v) { be16(p, v >> 16), be16(p + 2, v & 0xFFFF); }

// A font whose cmap maps exactly the code points in cp[0..n) to glyphs 1..n. adv_of(i) gives each advance (units, em 1000).
typedef struct { const uint32_t *cp; int n; int zero_idx, narrow_idx; } Spec;

static int cmp_u32(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }

static uint8_t *make_font(const Spec *sp0, size_t *len) {
    // cmap groups must be sorted and unique: sort a copy (sets share a few code points)
    uint32_t *cps = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)sp0->n);
    memcpy(cps, sp0->cp, sizeof(uint32_t) * (size_t)sp0->n);
    qsort(cps, (size_t)sp0->n, sizeof *cps, cmp_u32);
    int m = 0;
    for (int i = 0; i < sp0->n; i++) if (!i || cps[i] != cps[i - 1]) cps[m++] = cps[i];
    Spec spv = {cps, m, sp0->zero_idx, sp0->narrow_idx}, *sp = &spv;
    int ng = sp->n + 1;
    // tables: cmap head hhea hmtx loca glyf maxp
    size_t l_cmap = 16 + 12 + 12 * (size_t)sp->n, l_head = 54, l_hhea = 36, l_hmtx = 4 * (size_t)ng, l_loca = 4 * ((size_t)ng + 1), l_glyf = 36 * (size_t)sp->n, l_maxp = 6;
    size_t lens[7] = {l_cmap, l_glyf, l_head, l_hhea, l_hmtx, l_loca, l_maxp};   // tag order
    const char *tags[7] = {"cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp"};   // sorted by tag
    size_t total = 12 + 16 * 7;
    size_t off[7];
    for (int i = 0; i < 7; i++) { off[i] = total; total += (lens[i] + 3) & ~(size_t)3; }
    uint8_t *f = (uint8_t *)calloc(1, total);
    be32(f, 0x00010000), be16(f + 4, 7);
    for (int i = 0; i < 7; i++) {
        uint8_t *d = f + 12 + 16 * i;
        memcpy(d, tags[i], 4);
        be32(d + 8, (uint32_t)off[i]), be32(d + 12, (uint32_t)lens[i]);
    }
    uint8_t *t;
    t = f + off[0];   // cmap: one subtable, platform 3 encoding 10, format 12
    be16(t, 0), be16(t + 2, 1), be16(t + 4, 3), be16(t + 6, 10), be32(t + 8, 12);
    t += 12;
    be16(t, 12), be32(t + 4, (uint32_t)(16 + 12 * sp->n)), be32(t + 12, (uint32_t)sp->n);
    for (int i = 0; i < sp->n; i++) be32(t + 16 + 12 * i, sp->cp[i]), be32(t + 20 + 12 * i, sp->cp[i]), be32(t + 24 + 12 * i, (uint32_t)i + 1);
    t = f + off[2];   // head
    be32(t, 0x00010000), be32(t + 12, 0x5F0F3CF5), be16(t + 18, 1000), be16(t + 36, 0), be16(t + 38, 0), be16(t + 40, 1000), be16(t + 42, 1000);
    be16(t + 50, 1);  // long loca
    t = f + off[3];   // hhea: ascent 880, descent -120, numberOfHMetrics = ng
    be32(t, 0x00010000), be16(t + 4, 880), be16(t + 6, (unsigned)(65536 - 120)), be16(t + 34, (unsigned)ng);
    t = f + off[4];   // hmtx
    for (int i = 0; i < ng; i++) {
        unsigned adv = 600;
        if (i == sp->zero_idx + 1) adv = 0;
        if (i == sp->narrow_idx + 1) adv = 200;
        be16(t + 4 * i, adv), be16(t + 4 * i + 2, 100);
    }
    t = f + off[5];   // loca (long): glyph 0 empty, glyph i at 36*(i-1)
    for (int i = 0; i <= ng; i++) be32(t + 4 * i, i == 0 ? 0 : (uint32_t)(36 * (i - 1)));
    for (int i = 1; i < ng; i++) {   // one square contour, on-curve int16 deltas
        uint8_t *g = f + off[1] + 36 * (size_t)(i - 1);
        be16(g, 1), be16(g + 2, 100), be16(g + 4, 0), be16(g + 6, 500), be16(g + 8, 700);
        be16(g + 10, 3), be16(g + 12, 0);
        g[14] = g[15] = g[16] = g[17] = 1;
        be16(g + 18, 100), be16(g + 20, 400), be16(g + 22, 0), be16(g + 24, (unsigned)(65536 - 400));
        be16(g + 26, 0), be16(g + 28, 0), be16(g + 30, 700), be16(g + 32, 0);   // y deltas
    }
    t = f + off[6];   // maxp
    be32(t, 0x00005000), be16(t + 4, (unsigned)ng);
    *len = total;
    free(cps);
    return f;
}

static int collect(int type, uint32_t *all, int max, int *first_of_set, const char **ids) {
    int n = 0;
    for (int s = 0;; s++) {
        const char *id = NULL;
        int c = fc_set_codepoints(type, s, all + n, max - n, &id);
        if (!c) return n + (first_of_set[s] = -1, 0);
        first_of_set[s] = n, ids[s] = id, n += c;
    }
}

// Standard font with every code point except every 3rd kanji
static void t_card_standard_missing_kanji(void) {
    uint32_t all[1024], keep[1024];
    int first[FC_MAXSETS + 1], nk = 0;
    const char *ids[FC_MAXSETS];
    int n = collect(0, all, 1024, first, ids);
    int ns = 0;
    while (first[ns] >= 0) ns++;
    int kanji = -1;
    for (int s = 0; s < ns; s++) if (!strcmp(ids[s], "kanji")) kanji = s;
    CHECK(kanji >= 0);
    int kb = first[kanji], ke = kanji + 1 < ns ? first[kanji + 1] : n, miss = 0;
    for (int i = 0; i < n; i++) {
        if (i >= kb && i < ke && (i - kb) % 3 == 0) { miss++; continue; }
        keep[nk++] = all[i];
    }
    Spec sp = {keep, nk, -1, -1};
    size_t len;
    uint8_t *f = make_font(&sp, &len);
    char png[1100];
    snprintf(png, sizeof png, "%s/card.png", th_tmpdir());
    FcResult r;
    CHECK(fc_card(f, len, 0, 0, "type 0 Standard (synthetic)", "source: test", NULL, 0, png, &r) == 0);
    CHECK(r.loaded);
    int found = 0;
    for (int i = 0; i < r.nsets; i++) {
        const FcSetStat *s = &r.set[i];
        if (strcmp(s->id, "kanji")) { EXPECT(s->missing == 0); EXPECT(s->present == s->req); continue; }
        found = 1;
        EXPECT(s->req == ke - kb);
        EXPECT(s->missing == miss);
        EXPECT(s->present == s->req - miss);
    }
    CHECK(found);
    EXPECT(r.level == 2);                       // 33% of the kanji missing: FAIL
    EXPECT(strstr(r.verdict, "kanji") != NULL);
    EXPECT(r.red_boxes == miss);                // one red box per missing glyph
    FILE *fp = fopen(png, "rb");
    CHECK(fp != NULL);
    unsigned char magic[8] = {0};
    CHECK(fread(magic, 1, 8, fp) == 8);
    fclose(fp);
    EXPECT(!memcmp(magic, "\x89PNG\r\n\x1a\n", 8));
    free(f);
}

static void t_card_complete_font_passes(void) {
    for (int type = 0; type <= 4; type++) {
        uint32_t all[1024];
        int first[FC_MAXSETS + 1];
        const char *ids[FC_MAXSETS];
        int n = collect(type, all, 1024, first, ids);
        Spec sp = {all, n, -1, -1};
        size_t len;
        uint8_t *f = make_font(&sp, &len);
        FcResult r;
        CHECK(fc_card(f, len, type, 0, "t", "s", NULL, 0, NULL, &r) == 0);
        EXPECT(r.level == 0);
        EXPECT(r.red_boxes == 0);
        free(f);
    }
}

static void t_card_zero_and_overlap(void) {
    uint32_t all[1024];
    int first[FC_MAXSETS + 1];
    const char *ids[FC_MAXSETS];
    int n = collect(4, all, 1024, first, ids);   // Korean: ASCII + Hangul + punct
    FcResult r;
    size_t len;
    Spec z = {all, n, 5, -1};
    uint8_t *f = make_font(&z, &len);
    CHECK(fc_card(f, len, 4, 0, "t", "s", NULL, 0, NULL, &r) == 0);
    EXPECT(r.level == 2 && strstr(r.verdict, "zero-advance") != NULL);
    free(f);
    Spec o = {all, n, -1, 5};   // one narrow glyph: 1 overlap of ~150 is under the 10% limit: still PASS
    f = make_font(&o, &len);
    CHECK(fc_card(f, len, 4, 0, "t", "s", NULL, 0, NULL, &r) == 0);
    int ov = 0;
    for (int i = 0; i < r.nsets; i++) ov += r.set[i].overlap;
    EXPECT(ov == 1);
    EXPECT(r.level == 0);
    free(f);
}

static void t_card_garbage_never_crashes(void) {
    FcResult r;
    uint8_t junk[64] = {1, 2, 3};
    EXPECT(fc_card(junk, sizeof junk, 0, 0, "t", "s", NULL, 0, NULL, &r) == -1);
    EXPECT(r.level == 2 && !r.loaded);
    EXPECT(fc_card(NULL, 0, 0, 0, "t", "s", NULL, 0, NULL, &r) == -1);
    EXPECT(fc_card(junk, sizeof junk, 9, 0, "t", "s", NULL, 0, NULL, &r) == -1);
}

static void t_card_ext_font_rules(void) {
    uint32_t all[1024];
    int first[FC_MAXSETS + 1];
    const char *ids[FC_MAXSETS];
    int n = collect(5, all, 1024, first, ids);
    Spec sp = {all, n, -1, -1};
    size_t len;
    uint8_t *f = make_font(&sp, &len);
    FcResult r;
    CHECK(fc_card(f, len, 5, 0, "t", "s", NULL, 0, NULL, &r) == 0);
    EXPECT(r.level == 0);                     // own font with the button code points
    CHECK(fc_card(f, len, 5, 1, "t", "s", NULL, 0, NULL, &r) == 0);
    EXPECT(r.level == 1);                     // shared with Standard: WARN, not FAIL
    Spec few = {all, 3, -1, -1};
    free(f);
    f = make_font(&few, &len);
    CHECK(fc_card(f, len, 5, 0, "t", "s", NULL, 0, NULL, &r) == 0);
    EXPECT(r.level == 2);                     // own font with 3 of 34 button code points
    free(f);
}

static const th_case cases[] = {
    TH_CASE(t_card_standard_missing_kanji, "fontprobe --card"),
    TH_CASE(t_card_complete_font_passes, "fontprobe --card"),
    TH_CASE(t_card_zero_and_overlap, "fontprobe --card"),
    TH_CASE(t_card_garbage_never_crashes, "fontprobe --card"),
    TH_CASE(t_card_ext_font_rules, "fontprobe --card"),
};
TH_MAIN(cases)
