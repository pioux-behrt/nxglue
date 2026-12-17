// Sense aid (gfxhost_sense.h, CONTRACTS §1.43): the target list, the warm-cold bands, the chime cue and the sprites.
// The port's thread copies its list in under `smu`; the render thread (hud_layers.c, already holding the HUD lock)
// takes `smu` once a present to place the sprites. Lock order: HUD lock, then smu; nothing here calls a HUD function
// while holding smu. The look is our own: round glows and a ring drawn here at run time.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "sense.h"

#define GFXHOST_OK        0u
#define GFXHOST_E_INVALID 0x100u

_Atomic int gfxhost__sense_level = -1;

static pthread_mutex_t smu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int have;                        // a list was given
    uint64_t t_ns;                   // when
    GfxhostSenseView v;
    uint32_t n;                      // targets kept (in range, nearest first)
    float pos[GFXHOST_SENSE_TARGETS][3], rad[GFXHOST_SENSE_TARGETS], dist[GFXHOST_SENSE_TARGETS];
    int band_last;                   // the nearest target's band at the last call (-1: none)
    uint64_t chime_ns;               // the last chime cue
    uint32_t atlas;                  // the HUD image id of the atlas (0: none)
    float range, alpha;              // profile values, read when the atlas is made
    uint32_t base;
} S = {.band_last = -1};

int gfxhost__sense_parse(const char *s) {
    if (!s || !*s) return -1;
    static const char *const names[] = {"off", "chime", "markers", "view"};
    for (int i = 0; i < 4; i++)
        if (!strcmp(s, names[i])) return i;
    if (s[0] >= '0' && s[0] <= '3' && !s[1]) return s[0] - '0';
    return -1;
}
uint32_t gfxhost__sense_level_now(void) {
    int l = gfxhost__sense_level;
    if (l >= 0 && l <= 3) return (uint32_t)l;
    l = gfxhost__sense_parse(gfxhost__getenv("NXGLUE_SENSE"));
    if (l < 0) l = 0;
    gfxhost__sense_level = l;
    return (uint32_t)l;
}

int gfxhost__sense_band(float dist, float range) {
    if (!(range > 0) || !(dist >= 0) || dist > range) return -1;
    float f = dist / range;          // 0 near .. 1 far
    return f < 0.15f ? 3 : f < 0.35f ? 2 : f < 0.65f ? 1 : 0;
}

static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void clip_of(const GfxhostSenseView *v, const float p[3], float c[4]) {
    const float *m = v->view_proj;   // column-major
    for (int r = 0; r < 4; r++) c[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
}

int gfxhost__sense_project(const GfxhostSenseView *v, const float p[3], float vw, float vh, float inset, float xy[2],
                           float *w_out) {
    float c[4];
    clip_of(v, p, c);
    float ydir = (v->flags & GFXHOST_SENSE_VIEW_Y_DOWN) ? 1.0f : -1.0f;  // screen y grows down
    if (w_out) *w_out = c[3];
    if (c[3] > 1e-6f && fabsf(c[0]) <= c[3] && fabsf(c[1]) <= c[3]) {
        xy[0] = (c[0] / c[3] * 0.5f + 0.5f) * vw;
        xy[1] = (ydir * c[1] / c[3] * 0.5f + 0.5f) * vh;
        return 1;
    }
    // out of view: the direction from the centre (clip x, y before the divide: their signs stay right behind the
    // camera too, where dividing by w < 0 would mirror them), pushed to the inset edge
    float dx = c[0], dy = ydir * c[1];
    if (fabsf(dx) < 1e-9f && fabsf(dy) < 1e-9f) dy = 1;  // (straight behind: bottom centre)
    float hx = vw * 0.5f - inset, hy = vh * 0.5f - inset;
    if (hx < 1) hx = 1;
    if (hy < 1) hy = 1;
    float sx = fabsf(dx) > 0 ? hx / fabsf(dx) : 1e30f, sy = fabsf(dy) > 0 ? hy / fabsf(dy) : 1e30f;
    float s = sx < sy ? sx : sy;
    xy[0] = vw * 0.5f + dx * s, xy[1] = vh * 0.5f + dy * s;
    return c[3] > 1e-6f ? 0 : -1;
}

float gfxhost__sense_bearing(const GfxhostSenseView *v, const float p[3]) {
    float up[3] = {v->up[0], v->up[1], v->up[2]}, f[3] = {v->fwd[0], v->fwd[1], v->fwd[2]};
    float ul = sqrtf(dot3(up, up));
    if (!(ul > 0)) return 0;
    for (int i = 0; i < 3; i++) up[i] /= ul;
    float d[3] = {p[0] - v->eye[0], p[1] - v->eye[1], p[2] - v->eye[2]};
    float fu = dot3(f, up), du = dot3(d, up);
    for (int i = 0; i < 3; i++) f[i] -= fu * up[i], d[i] -= du * up[i];  // both flat on the ground plane
    // right = fwd x up
    float r[3] = {f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0]};
    float x = dot3(d, r), y = dot3(d, f);
    if (x == 0 && y == 0) return 0;
    return atan2f(x, y);
}

static const uint32_t warmth[SENSE_BANDS] = {0x4a7dffu, 0x6fd3ffu, 0xffb347u, 0xfff0b0u};  // cold blue .. hot white-gold
void gfxhost__sense_atlas(uint8_t *px, uint32_t base) {
    for (uint32_t y = 0; y < SENSE_ATLAS_H; y++)
        for (uint32_t x = 0; x < SENSE_ATLAS_W; x++) {
            uint32_t cell = x / 64u;
            float fx = ((float)(x % 64u) + 0.5f - 32.0f) / 32.0f, fy = ((float)y + 0.5f - 32.0f) / 32.0f;
            float r = sqrtf(fx * fx + fy * fy), a, white;
            uint32_t rgb = cell < SENSE_BANDS ? warmth[cell] : base;
            if (cell < SENSE_BANDS) {    // a soft glow with a bright core
                float g = r < 1 ? (1 - r) * (1 - r) : 0;
                a = 0.9f * g + (r < 0.3f ? 0.1f * (1 - r / 0.3f) : 0);
                white = r < 0.3f ? 0.6f * (1 - r / 0.3f) : 0;
            } else {                     // a thin ring
                float e = (r - 0.78f) / 0.09f;
                a = r < 1 ? expf(-e * e) : 0;
                white = 0.2f * a;
            }
            if (a > 1) a = 1;
            uint8_t *o = px + 4u * (y * SENSE_ATLAS_W + x);
            for (int k = 0; k < 3; k++) {
                float c = (float)((rgb >> (16 - 8 * k)) & 0xFFu) / 255.0f;
                c += (1 - c) * white;
                o[k] = (uint8_t)(c * 255.0f + 0.5f);
            }
            o[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
}

static float env_f(const char *e, float def, float lo, float hi) {
    if (!e || !*e) return def;
    char *end;
    float f = strtof(e, &end);
    return end != e && isfinite(f) && f >= lo && f <= hi ? f : def;
}
static uint32_t env_rgb(const char *e, uint32_t def) {
    if (!e || !*e) return def;
    if (*e == '#') e++;
    char *end;
    unsigned long v = strtoul(e, &end, 16);
    return end - e == 6 && !*end ? (uint32_t)v : def;
}

static int finite_n(const float *f, int n) {
    for (int i = 0; i < n; i++)
        if (!isfinite(f[i])) return 0;
    return 1;
}

uint32_t gfxhost__sense_frame_at(const GfxhostSenseView *view, const GfxhostSenseTarget *t, uint32_t n, uint32_t *cue,
                                 uint64_t now_ns) {
    if (cue) *cue = 0;
    if (!view || view->size < sizeof(GfxhostSenseView) || (n && (!t || t->size < sizeof(GfxhostSenseTarget))))
        return GFXHOST_E_INVALID;
    if (!finite_n(view->view_proj, 16) || !finite_n(view->eye, 3) || !finite_n(view->fwd, 3) || !finite_n(view->up, 3))
        return GFXHOST_E_INVALID;
    uint32_t level = gfxhost__sense_level_now();
    if (level == GFXHOST_SENSE_OFF) {    // nothing drawn; the atlas goes (made again when the player turns it on)
        pthread_mutex_lock(&smu);
        uint32_t img = S.atlas;
        S.atlas = 0, S.have = 0, S.n = 0, S.band_last = -1;
        pthread_mutex_unlock(&smu);
        if (img) gfxhost_hud_image_free(NULL, img);
        return GFXHOST_OK;
    }
    pthread_mutex_lock(&smu);
    uint32_t have_atlas = S.atlas;
    pthread_mutex_unlock(&smu);
    if (!have_atlas) {                   // (outside smu: the HUD call takes the HUD lock)
        float range = env_f(gfxhost__getenv("NXGLUE_DEBUG_TUNE:sense_range"), 60.0f, 1.0f, 100000.0f);
        float alpha = env_f(gfxhost__getenv("NXGLUE_DEBUG_TUNE:sense_alpha"), 0.85f, 0.05f, 1.0f);
        uint32_t base = env_rgb(gfxhost__getenv("NXGLUE_DEBUG_TEST:sense_color"), 0x7ff0d0u);
        uint8_t *px = malloc(SENSE_ATLAS_W * SENSE_ATLAS_H * 4u);
        uint32_t id = 0;
        if (px) {
            gfxhost__sense_atlas(px, base);
            if (gfxhost_hud_image(NULL, px, SENSE_ATLAS_W, SENSE_ATLAS_H, &id) != GFXHOST_OK) id = 0;
            free(px);
        }
        pthread_mutex_lock(&smu);
        if (S.atlas) {                   // (another thread made one meanwhile: keep that)
            pthread_mutex_unlock(&smu);
            if (id) gfxhost_hud_image_free(NULL, id);
            pthread_mutex_lock(&smu);
        } else {
            S.atlas = id, S.range = range, S.alpha = alpha, S.base = base;
        }
        pthread_mutex_unlock(&smu);
    }
    pthread_mutex_lock(&smu);
    S.v = *view, S.v.size = sizeof S.v;
    S.n = 0;
    const uint8_t *tp = (const uint8_t *)t;
    for (uint32_t i = 0; i < n; i++, tp += t->size) {
        const GfxhostSenseTarget *e = (const GfxhostSenseTarget *)tp;
        if (!finite_n(e->pos, 3) || !isfinite(e->radius)) continue;
        float d[3] = {e->pos[0] - view->eye[0], e->pos[1] - view->eye[1], e->pos[2] - view->eye[2]};
        float dist = sqrtf(dot3(d, d));
        if (dist > S.range) continue;
        // insert by distance, keeping the nearest GFXHOST_SENSE_TARGETS
        uint32_t k = S.n < GFXHOST_SENSE_TARGETS ? S.n++ : GFXHOST_SENSE_TARGETS;
        if (k == GFXHOST_SENSE_TARGETS) {
            if (dist >= S.dist[k - 1]) continue;
            k--;
        }
        while (k > 0 && S.dist[k - 1] > dist) {
            memcpy(S.pos[k], S.pos[k - 1], sizeof S.pos[k]), S.rad[k] = S.rad[k - 1], S.dist[k] = S.dist[k - 1];
            k--;
        }
        memcpy(S.pos[k], e->pos, sizeof S.pos[k]), S.rad[k] = e->radius > 0 ? e->radius : 0, S.dist[k] = dist;
    }
    S.have = 1, S.t_ns = now_ns;
    int band = S.n ? gfxhost__sense_band(S.dist[0], S.range) : -1;
    if (band > S.band_last && cue && now_ns - S.chime_ns >= 1500000000ull) *cue |= GFXHOST_SENSE_CUE_CHIME, S.chime_ns = now_ns;
    S.band_last = band;
    pthread_mutex_unlock(&smu);
    return GFXHOST_OK;
}

uint32_t gfxhost_sense_frame(struct GfxhostInstance *inst, const GfxhostSenseView *view, const GfxhostSenseTarget *t,
                             uint32_t n, uint32_t *cue) {
    (void)inst;
    return gfxhost__sense_frame_at(view, t, n, cue, gfxhost__now_ns());
}
uint32_t gfxhost_sense_level(struct GfxhostInstance *inst) {
    (void)inst;
    return gfxhost__sense_level_now();
}

static void put(GfxhostHudSprite *o, uint32_t atlas, uint32_t cell, float cx, float cy, float px, float alpha) {
    // a 64 x 64 cell centred on (cx, cy), px pixels across
    float sc = px / 64.0f;
    *o = (GfxhostHudSprite){.size = sizeof *o, .image = atlas, .anchor = GFXHOST_HUD_ANCHOR_TOP_LEFT,
                            .x = (int32_t)floorf(cx - px * 0.5f + 0.5f), .y = (int32_t)floorf(cy - px * 0.5f + 0.5f),
                            .scale = sc > 64 ? 64 : sc, .alpha = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha,
                            .src_x = cell * 64u, .src_y = 0, .src_w = 64, .src_h = 64};
}

uint32_t gfxhost__sense_sprites(uint64_t now_ns, float vw, float vh, GfxhostHudSprite *out, uint32_t max) {
    uint32_t level = (uint32_t)(gfxhost__sense_level >= 0 ? gfxhost__sense_level : 0);
    if (level == GFXHOST_SENSE_OFF || max < 2 || !(vw > 0) || !(vh > 0)) return 0;
    pthread_mutex_lock(&smu);
    uint32_t m = 0;
    if (!S.have || !S.atlas || now_ns - S.t_ns > SENSE_STALE_NS || now_ns < S.t_ns) goto done;
    float k = vh / 720.0f, t = (float)(now_ns % 60000000000ull) * 1e-9f;
    // the compass: a dim ring at the top centre (straight ahead), the nearest target's glow at its bearing
    float cx = vw * 0.5f, cy = 28.0f * k, span = 140.0f * k;
    put(&out[m++], S.atlas, SENSE_BANDS, cx, cy, 22.0f * k, 0.35f * S.alpha);
    if (S.n) {
        int band = gfxhost__sense_band(S.dist[0], S.range);
        if (band < 0) band = 0;
        static const float hz[SENSE_BANDS] = {0.5f, 0.9f, 1.6f, 2.6f};
        float pulse = 0.75f + 0.25f * sinf(6.2831853f * hz[band] * t);
        float b = gfxhost__sense_bearing(&S.v, S.pos[0]), f = b / 1.5707963f;
        float behind = fabsf(f) > 1 ? 0.6f : 1.0f;
        if (f > 1) f = 1;
        if (f < -1) f = -1;
        put(&out[m++], S.atlas, (uint32_t)band, cx + f * span, cy, (26.0f + 6.0f * band) * k * pulse, S.alpha * behind);
    }
    if (level >= GFXHOST_SENSE_MARKERS) {
        float fy = sqrtf(S.v.view_proj[1] * S.v.view_proj[1] + S.v.view_proj[5] * S.v.view_proj[5] +
                         S.v.view_proj[9] * S.v.view_proj[9]);  // the projection's vertical scale
        uint32_t markers = 0;
        for (uint32_t i = 0; i < S.n && m < max; i++) {
            float xy[2], w, near = 1.0f - S.dist[i] / S.range;  // 1 near .. 0 at the range
            int in = gfxhost__sense_project(&S.v, S.pos[i], vw, vh, 18.0f * k, xy, &w);
            float pulse = 0.85f + 0.15f * sinf(6.2831853f * 1.1f * t + (float)i * 1.7f);
            if (in == 1) {
                if (markers >= SENSE_MARKERS) continue;
                float px = (14.0f + 22.0f * near) * k;
                float obj = w > 1e-6f ? 2.0f * S.rad[i] * fy * vh * 0.5f / w : 0;  // the thing's own size on screen
                if (obj > px) px = obj;
                if (px > 160.0f * k) px = 160.0f * k;
                put(&out[m++], S.atlas, (uint32_t)(near > 0.85f ? 3 : near > 0.5f ? 2 : 1), xy[0], xy[1], px,
                    S.alpha * (0.45f + 0.55f * near) * pulse);
                if (m < max) put(&out[m++], S.atlas, SENSE_BANDS, xy[0], xy[1], px * 0.8f, S.alpha * 0.6f * pulse);
                markers++;
            } else {
                put(&out[m++], S.atlas, 1, xy[0], xy[1], 12.0f * k, S.alpha * (0.35f + 0.4f * near));
            }
        }
    }
done:
    pthread_mutex_unlock(&smu);
    return m;
}

void gfxhost__sense_reset(void) {
    pthread_mutex_lock(&smu);
    memset(&S, 0, sizeof S);
    S.band_last = -1;
    pthread_mutex_unlock(&smu);
    gfxhost__sense_level = -1;
}
