// HUD text lines (gfxhost_hud.h gfxhost_hud_text, CONTRACTS §1.33, HOST_ABI 29): a port's (or a mod's) text drawn with
// the overlay pixel face onto a HUD layer. Each line is rendered here on the CPU into an RGBA image (white text on a
// translucent box) and handed to the HUD layers (hud_layers.c) like any port image; a layer that holds text lines
// gets one sprite per line, stacked from its anchor. Nothing here touches the GPU.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "hud_layers.h"
#include "ui_font.h"

#define GFXHOST_OK          0u
#define GFXHOST_E_INVALID   0x100u
#define GFXHOST_E_NO_MEMORY 0x103u
#define GFXHOST_E_LIMIT     0x113u

#define PAD 2           // box padding around the text, image pixels
#define GAP 1           // between two stacked lines, image pixels
#define MARGIN 8        // from the viewport edge, 720-line units
#define SCALE 2.0f      // window pixels per image pixel at 720 lines (the overlay face is 9 px a row at 1x)
static const uint8_t BOX[4] = {0, 0, 0, 160};

typedef struct { uint32_t image, w, h, anchor; } Line;
static pthread_mutex_t tmu = PTHREAD_MUTEX_INITIALIZER;
static Line lines[GFXHOST_HUD_LAYERS][GFXHOST_HUD_TEXT_LINES];
static UiAtlas atlases[2];   // Tiny5; m5x7 for a line with a letter Tiny5 cannot draw (UI i18n M1 step 4)
static int atlas_state[2];   // 0 not baked yet, 1 baked, -1 the face could not be read

// the RGBA image of one line (malloc'd), w x h; NULL: no memory or no face
static uint8_t *render(const char *text, uint32_t *w, uint32_t *h) {
    int fi = gfxhost__ui_face_for(UI_FACE_OVERLAY, text) == UI_FACE_OVERLAY ? 0 : 1;
    UiAtlas *A = &atlases[fi];
    if (atlas_state[fi] == 0) atlas_state[fi] = gfxhost__ui_atlas_bake(fi ? UI_FACE_OVL_M5X7 : UI_FACE_OVERLAY, 2, A) ? 1 : -1;
    if (atlas_state[fi] < 0) return NULL;
    uint32_t tw = 0, n = 0;
    for (const char *p = text; *p; n++) {   // (cut at the image width limit; n counts codepoints)
        uint32_t a = A->adv[gfxhost__ui_atlas_slot(A, gfxhost__utf8_next(&p))];
        if (tw + a + 2 * PAD > GFXHOST_HUD_IMAGE_MAX) break;
        tw += a;
    }
    *w = tw + 2 * PAD, *h = (uint32_t)A->rh + 2 * PAD;
    uint8_t *px = malloc((size_t)*w * *h * 4);
    if (!px) return NULL;
    for (size_t i = 0; i < (size_t)*w * *h; i++) memcpy(px + 4 * i, BOX, 4);
    uint32_t pen = PAD;
    const char *q = text;
    for (uint32_t k = 0; k < n; k++) {
        int g = gfxhost__ui_atlas_slot(A, gfxhost__utf8_next(&q));
        int cx = (g % UI_ATLAS_COLS) * A->cw, cy = (g / UI_ATLAS_COLS) * A->rh;
        int adv = A->adv[g] < A->cw ? A->adv[g] : A->cw;
        for (int y = 0; y < A->rh; y++)
            for (int x = 0; x < adv; x++)
                if (A->px[(size_t)(cy + y) * (size_t)A->w + (size_t)(cx + x)] >= 128)
                    memset(px + 4 * ((size_t)(PAD + y) * *w + pen + (uint32_t)x), 255, 4);
        pen += A->adv[g];
    }
    return px;
}

// the layer's sprites from its lines (under tmu)
static uint32_t relayout(uint32_t layer) {
    GfxhostHudSprite s[GFXHOST_HUD_TEXT_LINES];
    uint32_t n = 0;
    float off[5] = {MARGIN, MARGIN, MARGIN, MARGIN, 0};   // per anchor: the next line's distance from the edge
    for (uint32_t i = 0; i < GFXHOST_HUD_TEXT_LINES; i++) {
        const Line *l = &lines[layer][i];
        if (!l->image) continue;
        uint32_t a = l->anchor;
        bool right = a == GFXHOST_HUD_ANCHOR_TOP_RIGHT || a == GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT;
        bool bottom = a == GFXHOST_HUD_ANCHOR_BOTTOM_LEFT || a == GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT;
        s[n] = (GfxhostHudSprite){.size = sizeof(GfxhostHudSprite), .image = l->image, .anchor = a | GFXHOST_HUD_ANCHOR_SCALED,
                                  .x = a == GFXHOST_HUD_ANCHOR_CENTRE ? 0 : right ? -MARGIN : MARGIN,
                                  .y = (int32_t)(bottom ? -off[a] : off[a]), .scale = SCALE, .alpha = 1};
        off[a] += ((float)l->h + GAP) * SCALE;
        n++;
    }
    return gfxhost_hud_layer_set(NULL, layer, n ? s : NULL, n);
}

uint32_t gfxhost_hud_text(struct GfxhostInstance *inst, uint32_t layer, uint32_t line, const char *text, uint32_t anchor) {
    (void)inst;
    if (layer >= GFXHOST_HUD_LAYERS || line >= GFXHOST_HUD_TEXT_LINES || anchor > GFXHOST_HUD_ANCHOR_CENTRE) return GFXHOST_E_INVALID;
    if (text && strlen(text) > GFXHOST_HUD_TEXT_MAX) return GFXHOST_E_LIMIT;
    pthread_mutex_lock(&tmu);
    Line *l = &lines[layer][line];
    uint32_t r = GFXHOST_OK;
    if (!text || !*text) {   // the line goes
        if (l->image) gfxhost_hud_image_free(NULL, l->image);
        *l = (Line){0};
    } else {
        uint32_t w, h;
        uint8_t *px = render(text, &w, &h);
        if (!px) r = GFXHOST_E_NO_MEMORY;
        else {
            uint32_t id = l->image;   // (a live line keeps its image id: the pixels are replaced)
            r = gfxhost_hud_image(NULL, px, w, h, &id);
            free(px);
            if (r == GFXHOST_OK) l->image = id, l->w = w, l->h = h, l->anchor = anchor;
        }
    }
    if (r == GFXHOST_OK) r = relayout(layer);
    pthread_mutex_unlock(&tmu);
    return r;
}

void gfxhost__hud_text_reset(void) {
    pthread_mutex_lock(&tmu);
    memset(lines, 0, sizeof lines);
    pthread_mutex_unlock(&tmu);
}
