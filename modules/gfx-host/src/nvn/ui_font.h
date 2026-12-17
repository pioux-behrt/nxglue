// The UI fonts (11-19 font census Q3): Tiny5 for the debug overlay and the toasts, Inconsolata
// Medium for the menu and the setup / screen view text, Barlow Bold for titles. All three are SIL OFL 1.1 (no Reserved
// Font Name): Tiny5 instanced and cut to ASCII by tools/fonts/mkfonts.py, Inconsolata Medium and Barlow Bold the upstream
// static files unmodified (UI i18n M1 step 4: Latin-1 and Latin Extended-A); the licence texts travel in LICENSES/.
// The CPU part only (no Vulkan, tested by tests/core/t_core_hud.c): where a face's bytes come from, its cell metrics at
// a text scale, and the A8 atlas of its glyphs that vulkan/hud.c uploads.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "utf8.h"

// The overlay's pixel faces (the font ladder): OVERLAY = Tiny5 (OFL), OVL_M5X7 = m5x7 (CC0, Daniel Linssen),
// OVL_PO16 = Pixel Operator 16 px grid (CC0, Jayvee Enaguas). Each is baked once at its native pixel size and drawn at whole multiples.
enum { UI_FACE_BODY = 0, UI_FACE_OVERLAY = 1, UI_FACE_TITLE = 2, UI_FACE_OVL_M5X7 = 3, UI_FACE_OVL_PO16 = 4, UI_FACE_BARLOW_MED = 5, UI_FACES = 6 };   // (BODY first: a zeroed HudTextBox draws the menu face)
// BARLOW_MED: Barlow Medium (OFL), the AAA menu theme's text (menu redesign stage 1); proportional like TITLE
static inline bool gfxhost__ui_prop(int face) { return face == UI_FACE_TITLE || face == UI_FACE_BARLOW_MED; }
static inline bool gfxhost__ui_pixel(int face) { return face == UI_FACE_OVERLAY || face == UI_FACE_OVL_M5X7 || face == UI_FACE_OVL_PO16; }
#define UI_GLYPHS 95       // ASCII 32..126: always in the atlas (slots 32..126); other codepoints (the text is UTF-8) are cached
#define UI_SLOTS 256       // the atlas: 16 x 16 cells, one a glyph slot, slot s at (s % 16, s / 16); a text cell's byte is its slot
#define UI_ATLAS_COLS 16
#define UI_ATLAS_ROWS 16

// The one place a face's TTF bytes come from (font census Q3, embedded C arrays, made by tools/bin2c at build
// time from third_party/fonts/). Shipping them as files instead would change only this function. NULL: no such face.
const unsigned char *gfxhost__ui_font_data(int face, size_t *len);

// Text scale `s2` is in half steps, as everywhere in the HUD (2 = 1x); a row is 9 * s2 / 2 pixels (rounded) as before.
// The overlay faces are pixel fonts: each is baked once at 1x (whole pixels, no antialiasing) and drawn at whole multiples,
// so its s2 is rounded up to an even step. The body and title faces are baked per s2 (antialiased).
int gfxhost__ui_s2(int face, int s2);   // the s2 the face is really drawn at
int gfxhost__ui_cw(int face, int s2);   // a cell's width in pixels (BODY, pixel faces: a grid cell, the widest letter's ink at 1x; TITLE: its widest glyph)
int gfxhost__ui_rh(int face, int s2);   // a row's height in pixels: 9 * s2 / 2, rounded up (pixel faces: their 1x row (Tiny5 9, m5x7 11, PO16 13) times the whole scale)

typedef struct {
    int face, s2;          // the bake's face and scale (OVERLAY: always 2, drawn at k x)
    int cw, rh;            // the atlas cell, pixels
    int w, h;              // the atlas: UI_ATLAS_COLS * cw x UI_ATLAS_ROWS * rh, one byte (coverage) a pixel
    uint8_t *px;           // malloc'd; gfxhost__ui_atlas_free
    uint8_t adv[UI_SLOTS]; // TITLE, pixel faces: each slot's glyph advance in pixels at the bake (the others: cw)
    // the glyph cache (UI i18n M1 step 3): the codepoint in each slot (0: free), its last use, the slots baked since
    // the GPU copy was last brought up to date (vulkan/hud.c clears them), and the bake's scale and baseline
    uint32_t cp[UI_SLOTS], used[UI_SLOTS], clock, dirty[UI_SLOTS / 32], bakes;
    float sc;
    int base;
} UiAtlas;

// Bake the face's ASCII glyphs at `s2` (slots 32..126). false: the face could not be read (logged by the caller)
bool gfxhost__ui_atlas_bake(int face, int s2, UiAtlas *a);
void gfxhost__ui_atlas_free(UiAtlas *a);
// The slot of a codepoint in the atlas: ASCII its own; any other is baked into a free slot on first use (its dirty bit
// set), the least recently used one when all are taken; '?' when the face has no glyph for it
int gfxhost__ui_atlas_slot(UiAtlas *a, uint32_t cp);
// TITLE and the pixel faces: a UTF-8 string's width in pixels at s2 (the sum of the advances); BODY: its codepoints x cw
int gfxhost__ui_text_w(int face, int s2, const char *s);
// UI i18n M1 step 4: whether the face draws `cp` (its own glyph, a letter composed from its glyphs, or an ASCII fold of a
// typographic mark); false: it draws '?'. And the face a text is drawn with: Tiny5's text with a codepoint Tiny5 cannot
// draw goes to m5x7 (the next rung of the overlay's ladder); any other face is its own.
bool gfxhost__ui_has(int face, uint32_t cp);
int gfxhost__ui_face_for(int face, const char *s);
