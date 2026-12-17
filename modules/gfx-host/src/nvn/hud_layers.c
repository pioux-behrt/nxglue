// HUD layers (gfxhost_hud.h, CONTRACTS §1.32): the calls, the image table, the layers and the fades (hud_layers.h).
// Callers (any thread) take `mu` for a few hundred bytes of copying (an image's pixels are copied before it is taken);
// the render thread takes it once a frame for the snapshot.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "hud_layers.h"

#define GFXHOST_OK         0u
#define GFXHOST_E_INVALID  0x100u
#define GFXHOST_E_NO_MEMORY 0x103u
#define GFXHOST_E_LIMIT    0x113u

typedef struct {
    uint32_t id;                 // 0: a free slot; else (generation << 8) | (slot + 1)
    uint32_t w, h;
    uint64_t ver;                // bumped by every upload
    uint8_t *px;                 // pixels not yet taken by the render thread (NULL: taken)
} HlImage;
typedef struct {
    uint32_t n;
    GfxhostHudSprite s[GFXHOST_HUD_SPRITES];
    float a0, a1;                // the fade: from a0 at t0 to a1 at t0 + dur
    uint64_t t0, dur;
} HlLayer;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static HlImage img[GFXHOST_HUD_IMAGES];
static HlLayer lay[GFXHOST_HUD_LAYERS] = {
    {.a0 = 1, .a1 = 1}, {.a0 = 1, .a1 = 1}, {.a0 = 1, .a1 = 1}, {.a0 = 1, .a1 = 1},
    {.a0 = 1, .a1 = 1}, {.a0 = 1, .a1 = 1}, {.a0 = 1, .a1 = 1}, {.a0 = 1, .a1 = 1}};
static uint32_t gen = 1;         // the next id's generation (24 bits, never 0)
static uint64_t ver_next = 1;
static bool freed_unseen;        // an image went since the last frame: its GPU copy must go
int gfxhost__hud_layers_live;

static void live_update(void) {  // (under mu)
    int live = freed_unseen;
    for (uint32_t i = 0; i < GFXHOST_HUD_IMAGES && !live; i++) live = img[i].id != 0;
    for (uint32_t l = 0; l < GFXHOST_HUD_LAYERS && !live; l++) live = lay[l].n != 0;
    __atomic_store_n(&gfxhost__hud_layers_live, live, __ATOMIC_RELAXED);
}
static HlImage *find(uint32_t id) {  // (under mu) the live image of this id, else NULL
    uint32_t s = (id & 0xFFu) - 1u;
    return id && s < GFXHOST_HUD_IMAGES && img[s].id == id ? &img[s] : NULL;
}

uint32_t gfxhost_hud_image(struct GfxhostInstance *inst, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t *image) {
    (void)inst;
    if (!rgba || !image || !w || !h) return GFXHOST_E_INVALID;
    if (w > GFXHOST_HUD_IMAGE_MAX || h > GFXHOST_HUD_IMAGE_MAX) return GFXHOST_E_LIMIT;
    size_t bytes = (size_t)w * h * 4;
    uint8_t *px = malloc(bytes);
    if (!px) return GFXHOST_E_NO_MEMORY;
    memcpy(px, rgba, bytes);
    pthread_mutex_lock(&mu);
    HlImage *m = NULL;
    if (*image) {
        m = find(*image);
        if (!m) { pthread_mutex_unlock(&mu); free(px); return GFXHOST_E_INVALID; }
    } else {
        for (uint32_t s = 0; s < GFXHOST_HUD_IMAGES && !m; s++)
            if (!img[s].id) m = &img[s], m->id = (gen << 8) | (s + 1u), gen = gen >= 0xFFFFFFu ? 1u : gen + 1u;
        if (!m) { pthread_mutex_unlock(&mu); free(px); return GFXHOST_E_LIMIT; }
    }
    free(m->px);                 // (a replacement the render thread had not taken yet)
    m->px = px, m->w = w, m->h = h, m->ver = ver_next++;
    *image = m->id;
    live_update();
    pthread_mutex_unlock(&mu);
    return GFXHOST_OK;
}

uint32_t gfxhost_hud_image_free(struct GfxhostInstance *inst, uint32_t image) {
    (void)inst;
    pthread_mutex_lock(&mu);
    HlImage *m = find(image);
    if (!m) { pthread_mutex_unlock(&mu); return GFXHOST_E_INVALID; }
    free(m->px);
    memset(m, 0, sizeof *m);
    freed_unseen = true;
    live_update();
    pthread_mutex_unlock(&mu);
    return GFXHOST_OK;
}

static bool sprite_ok(const GfxhostHudSprite *s) {  // (under mu)
    if (s->size != sizeof *s) return false;
    if ((s->anchor & ~GFXHOST_HUD_ANCHOR_SCALED) > GFXHOST_HUD_ANCHOR_CENTRE) return false;
    if (!isfinite(s->scale) || !(s->scale > 0) || s->scale > 64) return false;
    if (!isfinite(s->alpha) || s->alpha < 0 || s->alpha > 1) return false;
    const HlImage *m = find(s->image);
    if (!m) return false;
    if (!s->src_w || !s->src_h) return true;
    return s->src_x < m->w && s->src_y < m->h && s->src_w <= m->w - s->src_x && s->src_h <= m->h - s->src_y;
}

uint32_t gfxhost_hud_layer_set(struct GfxhostInstance *inst, uint32_t layer, const GfxhostHudSprite *sprites, uint32_t n) {
    (void)inst;
    if (layer >= GFXHOST_HUD_LAYERS || (n && !sprites)) return GFXHOST_E_INVALID;
    if (n > GFXHOST_HUD_SPRITES) return GFXHOST_E_LIMIT;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < n; i++)
        if (!sprite_ok(&sprites[i])) { pthread_mutex_unlock(&mu); return GFXHOST_E_INVALID; }
    if (n) memcpy(lay[layer].s, sprites, n * sizeof *sprites);
    lay[layer].n = n;
    live_update();
    pthread_mutex_unlock(&mu);
    return GFXHOST_OK;
}

static float alpha_at(const HlLayer *l, uint64_t now) {  // (under mu)
    if (!l->dur || now >= l->t0 + l->dur) return l->a1;
    if (now <= l->t0) return l->a0;
    return l->a0 + (l->a1 - l->a0) * (float)((double)(now - l->t0) / (double)l->dur);
}
uint32_t gfxhost__hud_layer_fade_at(uint32_t layer, float to_alpha, uint32_t ms, uint64_t now) {
    if (layer >= GFXHOST_HUD_LAYERS || !isfinite(to_alpha) || to_alpha < 0 || to_alpha > 1) return GFXHOST_E_INVALID;
    pthread_mutex_lock(&mu);
    HlLayer *l = &lay[layer];
    l->a0 = alpha_at(l, now), l->a1 = to_alpha, l->t0 = now, l->dur = (uint64_t)ms * 1000000ull;
    pthread_mutex_unlock(&mu);
    return GFXHOST_OK;
}
uint32_t gfxhost_hud_layer_fade(struct GfxhostInstance *inst, uint32_t layer, float to_alpha, uint32_t ms) {
    (void)inst;
    return gfxhost__hud_layer_fade_at(layer, to_alpha, ms, gfxhost__now_ns());
}
float gfxhost__hud_layer_alpha_at(uint32_t layer, uint64_t now) {
    if (layer >= GFXHOST_HUD_LAYERS) return 0;
    pthread_mutex_lock(&mu);
    float a = alpha_at(&lay[layer], now);
    pthread_mutex_unlock(&mu);
    return a;
}

void gfxhost__hud_place(const GfxhostHudSprite *s, uint32_t src_w, uint32_t src_h, float vx, float vy, float vw, float vh,
                        float out[4]) {
    float k = (s->anchor & GFXHOST_HUD_ANCHOR_SCALED) && vh > 0 ? vh / 720.0f : 1.0f;
    float sw = (float)src_w * s->scale * k, sh = (float)src_h * s->scale * k;
    float x = vx + (float)s->x * k, y = vy + (float)s->y * k;
    switch (s->anchor & ~GFXHOST_HUD_ANCHOR_SCALED) {
    case GFXHOST_HUD_ANCHOR_TOP_RIGHT: x += vw - sw; break;
    case GFXHOST_HUD_ANCHOR_BOTTOM_LEFT: y += vh - sh; break;
    case GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT: x += vw - sw, y += vh - sh; break;
    case GFXHOST_HUD_ANCHOR_CENTRE: x += (vw - sw) * 0.5f, y += (vh - sh) * 0.5f; break;
    default: break;
    }
    x = floorf(x + 0.5f), y = floorf(y + 0.5f);  // (whole pixels: at scale 1 every texel lands on one pixel)
    out[0] = x, out[1] = y, out[2] = x + sw, out[3] = y + sh;
}

static void quad_add(HudLayerSnap *snap, const GfxhostHudSprite *sp, float la, float vx, float vy, float vw, float vh) {
    const HlImage *m = find(sp->image);   // (under mu)
    float a = sp->alpha * la;
    if (!m || a < 1.0f / 512.0f) return;  // (freed since; or invisible)
    uint32_t sx = sp->src_x, sy = sp->src_y, sw = sp->src_w, sh = sp->src_h;
    if (!sw || !sh) sx = sy = 0, sw = m->w, sh = m->h;
    if (sx >= m->w || sy >= m->h) return;  // (the image was replaced by a smaller one: cut to it)
    if (sw > m->w - sx) sw = m->w - sx;
    if (sh > m->h - sy) sh = m->h - sy;
    HudQuad *q = &snap->q[snap->n++];
    float r[4];
    gfxhost__hud_place(sp, sw, sh, vx, vy, vw, vh, r);
    *q = (HudQuad){.slot = (m->id & 0xFFu) - 1u, .ver = m->ver, .x0 = r[0], .y0 = r[1], .x1 = r[2], .y1 = r[3],
                   .u0 = (float)sx, .v0 = (float)sy, .u1 = (float)(sx + sw), .v1 = (float)(sy + sh), .alpha = a};
}

void gfxhost__hud_layers_frame(uint64_t now, float vx, float vy, float vw, float vh, HudLayerSnap *snap) {
    snap->n = 0, snap->nup = 0;
    pthread_mutex_lock(&mu);
    for (uint32_t s = 0; s < GFXHOST_HUD_IMAGES; s++) {
        HlImage *m = &img[s];
        snap->ver[s] = m->id ? m->ver : 0;
        if (m->id && m->px) {
            snap->up[snap->nup++] = (HudUpload){.slot = s, .w = m->w, .h = m->h, .ver = m->ver, .px = m->px};
            m->px = NULL;
        }
    }
    // the sense aid first (sense.c; its atlas is an image of this table): under the port's layers
    GfxhostHudSprite ss[SENSE_SPRITES];
    uint32_t sn = gfxhost__sense_sprites(now, vw, vh, ss, SENSE_SPRITES);
    for (uint32_t i = 0; i < sn; i++) quad_add(snap, &ss[i], 1.0f, vx, vy, vw, vh);
    for (uint32_t l = 0; l < GFXHOST_HUD_LAYERS; l++) {
        const HlLayer *ly = &lay[l];
        float la = alpha_at(ly, now);
        if (!(la > 0)) continue;
        for (uint32_t i = 0; i < ly->n; i++) quad_add(snap, &ly->s[i], la, vx, vy, vw, vh);
    }
    freed_unseen = false;
    live_update();
    pthread_mutex_unlock(&mu);
}

void gfxhost__hud_layers_reset(void) {
    pthread_mutex_lock(&mu);
    for (uint32_t s = 0; s < GFXHOST_HUD_IMAGES; s++) free(img[s].px), memset(&img[s], 0, sizeof img[s]);
    for (uint32_t l = 0; l < GFXHOST_HUD_LAYERS; l++) memset(&lay[l], 0, sizeof lay[l]), lay[l].a0 = lay[l].a1 = 1;
    gen = 1, ver_next = 1, freed_unseen = false;
    live_update();
    pthread_mutex_unlock(&mu);
}
