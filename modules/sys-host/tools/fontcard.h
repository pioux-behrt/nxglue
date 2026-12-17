// tools/fontcard.h: render a font test card and score a font per shared-font type. No sys-host dependency (the fontprobe
// tool and tests/unit/t_fontcard.c both use it). SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#define FC_MAXSETS 8
#define FC_MAXCP 128

typedef struct {
    const char *id;                  // "ascii", "latin", "hiragana", "katakana", "kanji", "hanzi-sc", "hanzi-tc", "hangul", "punct", "button-pua"
    int req, present, missing;       // code points asked / mapped by the cmap / not mapped
    int zero_adv;                    // present glyphs with a zero advance
    int overlap;                     // present glyphs whose ink pokes out of the advance box by more than 1/8 em
    int clipped;                     // present glyphs whose box leaves the hhea ascent/descent band
} FcSetStat;

typedef struct {
    int loaded;                      // the bytes were a usable sfnt
    int nsets;
    FcSetStat set[FC_MAXSETS];
    int upem, asc, desc, gap;        // font units (hhea)
    int red_boxes;                   // missing-glyph boxes drawn on the card
    int level;                       // 0 PASS, 1 WARN, 2 FAIL
    char verdict[320];               // "PASS", "WARN: ...", "FAIL: ..."
} FcResult;

// Code points of set `idx` of `type` (0..5): returns the count (0 past the last set); *id gets the set's name.
int fc_set_codepoints(int type, int idx, uint32_t *out, int max, const char **id);
// Score `font` for `type` (the rules are printed by fontprobe --rules) and, when `png`
// is not NULL, write the card. `standard_shared`: the type got Standard's font (matters for type 5 only). hdr1 / hdr2 are the two header
// lines (ASCII); `hdrfont` (may be NULL = use the font under test) draws them and the row labels. Returns 0, or -1 when
// the font is unusable (r->level = 2, verdict says why) or the PNG could not be written.
int fc_card(const uint8_t *font, size_t len, int type, int standard_shared, const char *hdr1, const char *hdr2,
            const uint8_t *hdrfont, size_t hdrlen, const char *png, FcResult *r);
const char *fc_level_name(int level);
