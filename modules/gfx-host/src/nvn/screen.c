// gfx-host: the screen view's calls (include/gfxhost_screen.h, CONTRACTS §1.27): the page under a lock (show from
// any thread), navigation and layout from screen_core.c, the frame drawn by device.c (gfxhost__screen_draw: the
// background blit, then rects and text with the HUD's pipelines). Also gfxhost_prepare_run (shader_prep_run).
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "menu.h"
#include "gfxhost_screen.h"
#include "screen_core.h"
#include "shader_prep.h"

// (gfxhost_next.h's numbers: that header clashes with gfxhost.h, which host.h pulls in; tests/core/t_core_screen.c
// checks them against it)
#define GFXHOST_OK            0u
#define GFXHOST_E_INVALID     0x100u
#define GFXHOST_E_UNSUPPORTED 0x102u
#define GFXHOST_E_NO_MEMORY   0x103u
#define GFXHOST_E_DEVICE      0x104u
#define GFXHOST_E_BUSY        0x10Bu

// device.c: one window frame (false: nothing drawn: no device, no window, minimised). bg_px: n_frames frames of w x h
// RGBA stacked top to bottom (NULL: no art); bg_gen changes when the pixels do; frame: the one to show.
// st: the video background (NULL: none), drawn in place of the art. img: the row images by slot (n_img of them; the
// layout's IMAGE ops name slot + 1), smooth: filtered (the AAA theme) rather than nearest-neighbour
bool gfxhost__screen_draw(const uint8_t *bg_px, uint32_t bg_w, uint32_t bg_h, uint32_t bg_frames, uint64_t bg_gen,
                          uint32_t frame, const ScrStream *st, const ScrImage *img, uint32_t n_img, bool smooth,
                          const ScrLayout *lay, const char *shot, int *win_w, int *win_h);
void gfxhost__screen_release(void);   // device.c: the art's image, after the GPU is done with it
bool gfxhost__screen_window_size(int *w, int *h);   // device.c: the swapchain's size (false: none yet)

typedef struct {
    pthread_mutex_t mu;
    bool begun;
    uint32_t flags;
    // the art
    uint8_t *px;
    ScrBgGeom geom;
    uint32_t n_frames, frame_ms, scrim;
    uint64_t gen;
    uint64_t t0;
    // the video background (gfxhost_screen_bg_stream): the newest frame, tightly packed in st_px (st_cap bytes)
    uint8_t *st_px;
    size_t st_cap;
    uint32_t st_w, st_h;
    uint64_t st_seq, st_gen;
    bool st_on;
    // the row images (gfxhost_screen_image): slot k keeps id img_id[k] (0: free), its pixels tightly packed in img[k]
    int32_t img_id[GFXHOST_SCREEN_IMAGE_MAX];
    ScrImage img[GFXHOST_SCREEN_IMAGE_MAX];
    uint64_t img_gen;
    // the page shown (copied by show), the one being laid out (copied from it by frame / input)
    ScrPage shown;
    bool have_shown, dirty;
    ScrPage cur;
    ScrNav nav;
    ScrLayout lay;              // the last frame's (input's hit-test)
    bool have_lay;
    uint32_t logged_page;       // ([screen] lines: once per page)
    int logged_cursor;
    bool logged;
} Screen;
static Screen S = {.mu = PTHREAD_MUTEX_INITIALIZER};

// (locked) every row image goes (a new begin, end)
static void images_free(void) {
    for (uint32_t k = 0; k < GFXHOST_SCREEN_IMAGE_MAX; k++) free((void *)S.img[k].px), S.img[k] = (ScrImage){0}, S.img_id[k] = 0;
}

static bool bg_ok(const GfxhostScreenBg *b) {
    if (!b) return true;
    if (b->size < sizeof *b || !b->w || !b->h || b->w > GFXHOST_SCREEN_BG_MAX_SIDE || b->h > GFXHOST_SCREEN_BG_MAX_SIDE) return false;
    if (!b->n_frames || b->n_frames > GFXHOST_SCREEN_BG_MAX_FRAMES || !b->frames) return false;
    for (uint32_t i = 0; i < b->n_frames; i++) if (!b->frames[i]) return false;
    if (b->n_frames * (uint64_t)b->h > GFXHOST_SCREEN_BG_MAX_SIDE * 4ull) return false;   // (stacked in one image)
    return true;
}

uint32_t gfxhost_screen_begin(struct GfxhostInstance *inst, const GfxhostScreenCfg *cfg) {
    (void)inst;
    if (!cfg || cfg->size < sizeof *cfg || !bg_ok(cfg->bg)) return GFXHOST_E_INVALID;
    uint8_t *px = NULL;
    const GfxhostScreenBg *b = cfg->bg;
    if (b) {
        size_t fb = (size_t)b->w * b->h * 4;
        px = malloc(fb * b->n_frames);
        if (!px) return GFXHOST_E_NO_MEMORY;
        for (uint32_t i = 0; i < b->n_frames; i++) memcpy(px + fb * i, b->frames[i], fb);
    }
    pthread_mutex_lock(&S.mu);
    free(S.px);
    S.px = px;
    S.flags = cfg->flags;
    memset(&S.geom, 0, sizeof S.geom);
    S.n_frames = S.frame_ms = S.scrim = 0;
    if (b) {
        S.geom = (ScrBgGeom){b->w, b->h, b->safe, b->crop43_x0, b->crop43_x1};
        S.n_frames = b->n_frames, S.frame_ms = b->frame_ms, S.scrim = b->scrim_permille;
    }
    S.gen++;
    S.t0 = gfxhost__now_ns();
    S.st_on = false;   // (a stream belongs to one begin)
    images_free();     // (and so do the row images)
    scr_nav_reset(&S.nav, cfg->flags);
    S.have_lay = false, S.logged = false;
    S.begun = true;
    pthread_mutex_unlock(&S.mu);
    if (!b) LOG("[screen] begin: no art\n");
    else LOG("[screen] begin: art %ux%u, %u frame(s) of %u ms, safe %d,%d %dx%d, 4:3 crop %d..%d\n", b->w, b->h, b->n_frames, b->frame_ms,
               b->safe.x, b->safe.y, b->safe.w, b->safe.h, b->crop43_x0, b->crop43_x1);
    return GFXHOST_OK;
}

uint32_t gfxhost_screen_show(struct GfxhostInstance *inst, const GfxhostScreenView *view) {
    (void)inst;
    if (!view || view->size < GFXHOST_SCREEN_VIEW_SIZE_V22 || view->layout > GFXHOST_SCREEN_FULL) return GFXHOST_E_INVALID;
    pthread_mutex_lock(&S.mu);
    if (!S.begun) { pthread_mutex_unlock(&S.mu); return GFXHOST_E_BUSY; }
    scr_page_copy(&S.shown, view);
    bool cut = S.shown.cut;
    S.have_shown = true, S.dirty = true;
    pthread_mutex_unlock(&S.mu);
    return cut ? GFXHOST_E_NO_MEMORY : GFXHOST_OK;
}

// (locked) the shown page becomes the current one; the cursor follows it
static void take_page(void) {
    if (!S.dirty) return;
    memcpy(&S.cur, &S.shown, sizeof S.cur);
    // (the copy's strings point into S.shown's arena: rebase them into S.cur's)
    ptrdiff_t d = S.cur.arena - S.shown.arena;
#define REB(f) do { if ((f) && (f) >= S.shown.arena && (f) < S.shown.arena + SCR_ARENA) (f) += d; } while (0)
    REB(S.cur.title); REB(S.cur.path); REB(S.cur.footer);
    for (uint32_t i = 0; i < S.cur.n_body; i++) REB(S.cur.body[i]);
    for (uint32_t i = 0; i < S.cur.n_tail; i++) REB(S.cur.tail[i]);
    for (uint32_t i = 0; i < S.cur.n_items; i++) { REB(S.cur.items[i].label); REB(S.cur.items[i].value); REB(S.cur.items[i].help); }
    REB(S.cur.progress.phase_label); REB(S.cur.progress.count); REB(S.cur.progress.eta);
#undef REB
    S.dirty = false;
    scr_nav_page(&S.nav, &S.cur);
}

uint32_t gfxhost_screen_input(struct GfxhostInstance *inst, const GfxhostPadState *pad, uint32_t keys,
                              const GfxhostScreenPointer *mouse, GfxhostScreenOut *out) {
    (void)inst;
    if (!out || out->size < sizeof *out) return GFXHOST_E_INVALID;
    pthread_mutex_lock(&S.mu);
    if (!S.begun) { pthread_mutex_unlock(&S.mu); return GFXHOST_E_BUSY; }
    take_page();
    uint64_t now = pad && pad->size >= sizeof *pad && pad->t_ns ? pad->t_ns : gfxhost__now_ns();
    scr_nav_input(&S.nav, &S.cur, S.have_lay ? &S.lay : NULL, pad && pad->size >= sizeof *pad ? pad : NULL, keys,
                  mouse, now, out);
    pthread_mutex_unlock(&S.mu);
    static const char *const ev[] = {"none", "activate", "change", "back", "details", "x", "y", "quit", "text", "move"};
    if (out->event && out->event != GFXHOST_SCREEN_EV_MOVE)
        LOG("[screen] event %s item %d index %d delta %d cursor %d\n", out->event < 10 ? ev[out->event] : "?", out->item,
            out->index, out->delta, out->cursor);
    return GFXHOST_OK;
}

uint32_t gfxhost_screen_frame(struct GfxhostInstance *inst, const char *shot_path) {
    (void)inst;
    pthread_mutex_lock(&S.mu);
    if (!S.begun) { pthread_mutex_unlock(&S.mu); return GFXHOST_E_BUSY; }
    take_page();
    int w = 0, h = 0;
    bool have_win = gfxhost__screen_window_size(&w, &h);
    if (!have_win || !w || !h) { pthread_mutex_unlock(&S.mu); return GFXHOST_E_DEVICE; }
    if (!S.have_shown) memset(&S.cur, 0, sizeof S.cur);
    for (uint32_t i = 0; i < S.cur.n_items; i++) {   // (the rows' image ids to the slots kept now: an id with no image draws its icon)
        ScrItem *it = &S.cur.items[i];
        it->image_slot = 0;
        for (uint32_t k = 0; it->image && k < GFXHOST_SCREEN_IMAGE_MAX && !it->image_slot; k++)
            if (S.img_id[k] == it->image) it->image_slot = (int)k + 1;
    }
    scr_layout(&S.cur, &S.nav, S.px ? &S.geom : NULL, S.scrim, w, h, &S.lay);
    if (!S.have_shown) S.lay.nops = S.lay.nhits = S.lay.nlog = 0;   // (no page yet: the art alone)
    S.have_lay = true;
    uint32_t frame = 0;
    if (S.n_frames > 1 && S.frame_ms) frame = (uint32_t)(((gfxhost__now_ns() - S.t0) / 1000000ull / S.frame_ms) % S.n_frames);
    // the page in the log once per page (and when the cursor moves), as `[screen] |` rows
    if (S.have_shown && (!S.logged || S.logged_page != S.cur.page || S.logged_cursor != S.nav.cursor)) {
        if (!S.logged || S.logged_page != S.cur.page)
            LOG("[screen] page %u: %s, %dx%d, text scale %d.%d, %d x %d cells, art scale %d\n", S.cur.page,
                S.lay.layout == GFXHOST_SCREEN_FULL ? (S.cur.layout == GFXHOST_SCREEN_FULL ? "full" : "full (panel did not fit)") : "panel",
                w, h, S.lay.s2 / 2, S.lay.s2 & 1 ? 5 : 0, S.lay.cols, S.lay.rows, S.lay.bg.scale);
        for (int r = 0; r < S.lay.nlog; r++) LOG("[screen] |%s\n", S.lay.log[r]);
        S.logged = true, S.logged_page = S.cur.page, S.logged_cursor = S.nav.cursor;
    }
    // (drawn outside the lock would need a copy of the layout and the art; the frame is short and show only copies)
    const ScrStream st = {S.st_px, S.st_w, S.st_h, S.st_gen};
    bool drawn = gfxhost__screen_draw(S.px, S.geom.w, S.geom.h, S.n_frames, S.gen, frame, S.st_on ? &st : NULL, S.img,
                                      GFXHOST_SCREEN_IMAGE_MAX, gfxhost_screen_theme(inst) == GFXHOST_SCREEN_THEME_AAA, &S.lay,
                                      shot_path, &w, &h);
    pthread_mutex_unlock(&S.mu);
    return drawn ? GFXHOST_OK : GFXHOST_E_DEVICE;
}

uint32_t gfxhost_screen_end(struct GfxhostInstance *inst) {
    (void)inst;
    pthread_mutex_lock(&S.mu);
    bool was = S.begun;
    S.begun = false;
    free(S.px);
    S.px = NULL;
    S.gen++;
    free(S.st_px);
    S.st_px = NULL, S.st_cap = 0, S.st_on = false;
    images_free();
    S.have_shown = S.dirty = S.have_lay = false;
    pthread_mutex_unlock(&S.mu);
    if (was) gfxhost__screen_release(), LOG("[screen] end\n");
    return GFXHOST_OK;
}

uint32_t gfxhost_screen_bg_stream(struct GfxhostInstance *inst, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride,
                                  uint64_t seq) {
    (void)inst;
    if (rgba && (!w || !h || w > GFXHOST_SCREEN_BG_MAX_SIDE || h > GFXHOST_SCREEN_BG_MAX_SIDE || stride < w * 4u)) return GFXHOST_E_INVALID;
    pthread_mutex_lock(&S.mu);
    if (!S.begun) { pthread_mutex_unlock(&S.mu); return GFXHOST_E_BUSY; }
    if (!rgba) {
        bool was = S.st_on;
        S.st_on = false;
        pthread_mutex_unlock(&S.mu);
        if (was) LOG("[screen] video background off: the art\n");
        return GFXHOST_OK;
    }
    if (S.st_on && seq == S.st_seq && w == S.st_w && h == S.st_h) { pthread_mutex_unlock(&S.mu); return GFXHOST_OK; }
    size_t row = (size_t)w * 4, need = row * h;
    if (need > S.st_cap) {   // (the first frame, or a bigger one: never per frame)
        uint8_t *n = realloc(S.st_px, need);
        if (!n) { pthread_mutex_unlock(&S.mu); return GFXHOST_E_NO_MEMORY; }
        S.st_px = n, S.st_cap = need;
    }
    if (stride == row) memcpy(S.st_px, rgba, need);
    else for (uint32_t y = 0; y < h; y++) memcpy(S.st_px + row * y, rgba + (size_t)stride * y, row);
    bool first = !S.st_on || w != S.st_w || h != S.st_h;
    S.st_w = w, S.st_h = h, S.st_seq = seq, S.st_gen++, S.st_on = true;
    pthread_mutex_unlock(&S.mu);
    if (first) LOG("[screen] video background: %ux%u\n", w, h);
    return GFXHOST_OK;
}

uint32_t gfxhost_screen_image(struct GfxhostInstance *inst, int32_t id, const uint8_t *rgba, uint32_t w, uint32_t h,
                              uint32_t stride) {
    (void)inst;
    if (id <= 0) return GFXHOST_E_INVALID;
    if (rgba && (!w || !h || w > GFXHOST_SCREEN_IMAGE_MAX_SIDE || h > GFXHOST_SCREEN_IMAGE_MAX_SIDE || stride < w * 4u))
        return GFXHOST_E_INVALID;
    uint8_t *px = NULL;
    if (rgba) {   // (copied outside the lock: a frame may be drawing)
        size_t row = (size_t)w * 4;
        px = malloc(row * h);
        if (!px) return GFXHOST_E_NO_MEMORY;
        if (stride == row) memcpy(px, rgba, row * h);
        else for (uint32_t y = 0; y < h; y++) memcpy(px + row * y, rgba + (size_t)stride * y, row);
    }
    pthread_mutex_lock(&S.mu);
    if (!S.begun) { pthread_mutex_unlock(&S.mu); free(px); return GFXHOST_E_BUSY; }
    int slot = -1, free_slot = -1;
    for (int k = 0; k < (int)GFXHOST_SCREEN_IMAGE_MAX; k++) {
        if (S.img_id[k] == id) { slot = k; break; }
        if (!S.img_id[k] && free_slot < 0) free_slot = k;
    }
    if (!px) {   // (free it; an id not kept is fine)
        if (slot >= 0) free((void *)S.img[slot].px), S.img[slot] = (ScrImage){0}, S.img_id[slot] = 0;
        pthread_mutex_unlock(&S.mu);
        return GFXHOST_OK;
    }
    if (slot < 0) slot = free_slot;
    if (slot < 0) { pthread_mutex_unlock(&S.mu); free(px); return GFXHOST_E_NO_MEMORY; }
    bool first = !S.img_id[slot];
    free((void *)S.img[slot].px);
    S.img[slot] = (ScrImage){px, w, h, ++S.img_gen};
    S.img_id[slot] = id;
    pthread_mutex_unlock(&S.mu);
    if (first) LOG("[screen] image %d: %ux%u (slot %d)\n", id, w, h, slot);
    return GFXHOST_OK;
}

uint32_t gfxhost_screen_theme(struct GfxhostInstance *inst) {
    (void)inst;
    return gfxhost__menu_theme_now() == MENU_THEME_AAA ? GFXHOST_SCREEN_THEME_AAA : GFXHOST_SCREEN_THEME_PIXEL;
}

// ---- gfxhost_prepare_run
static pthread_mutex_t prep_mu = PTHREAD_MUTEX_INITIALIZER;
static GfxhostPrepareProgress prep_cb;
static void *prep_ctx;
static void prep_progress(int done, int total) {
    if (prep_cb) prep_cb(prep_ctx, done > 0 ? (uint64_t)done : 0, total > 0 ? (uint64_t)total : 0);
}
// (the install step) the status on the calling thread, as the public struct, and as progress too
typedef struct { const GfxhostPrepareReq *req; GfxhostPrepareProgress progress; } PrepInst;
static void prep_inst_status(void *u, const ShaderPrepStatus *s) {
    const PrepInst *pi = u;
    GfxhostPrepareStatus o = {sizeof o, (uint32_t)(s->done > 0 ? s->done : 0), (uint32_t)(s->total > 0 ? s->total : 0),
                              (uint32_t)s->missing, (uint32_t)s->failed, (uint32_t)s->builders, s->cache_bytes,
                              s->archive ? s->archive : ""};
    if (pi->progress) pi->progress(pi->req->ctx, o.done, o.total);
    if (pi->req->status) pi->req->status(pi->req->ctx, &o);
}
static int prep_inst_cancelled(void *u) {
    const PrepInst *pi = u;
    return pi->req->cancelled ? pi->req->cancelled(pi->req->ctx) : 0;
}
#define PREP_REQ_V1 (offsetof(GfxhostPrepareReq, reserved) + sizeof(uint32_t))   // (the first six fields: no install step)
uint32_t gfxhost_prepare_run(struct GfxhostInstance *inst, const GfxhostPrepareReq *req, GfxhostPrepareProgress progress,
                             const volatile int *cancel) {
    (void)inst;
    if (!req || req->size < PREP_REQ_V1 || !req->kind) return GFXHOST_E_INVALID;
    if (req->kind == GFXHOST_PREPARE_PIPELINES || req->kind == GFXHOST_PREPARE_TEXTURES) return GFXHOST_E_UNSUPPORTED;
    if (req->kind != GFXHOST_PREPARE_SHADERS || !req->romfs || !*req->romfs) return GFXHOST_E_INVALID;
    bool install = (req->flags & GFXHOST_PREPARE_F_INSTALL) != 0;
    if (install && req->size < sizeof *req) return GFXHOST_E_INVALID;
    if (pthread_mutex_trylock(&prep_mu) != 0) return GFXHOST_E_BUSY;
    LOG("[screen] prepare shaders from %s%s\n", req->romfs, install ? " (the install step)" : "");
    uint32_t r;
    if (install) {
        PrepInst pi = {req, progress};
        int rc = shader_prep_install(req->romfs, (int)req->builders, prep_inst_status, prep_inst_cancelled, &pi, cancel);
        r = rc < 0 ? GFXHOST_E_DEVICE : GFXHOST_OK;
    } else {
        prep_cb = progress, prep_ctx = req->ctx;
        bool ok = shader_prep_run(req->romfs, progress ? prep_progress : NULL, cancel);
        prep_cb = NULL, prep_ctx = NULL;
        r = ok ? GFXHOST_OK : GFXHOST_E_DEVICE;
    }
    pthread_mutex_unlock(&prep_mu);
    return r;
}
uint32_t gfxhost_prepare_needed(struct GfxhostInstance *inst) {
    (void)inst;
    int n = shader_prep_needed();
    return n < 0 ? GFXHOST_E_DEVICE : (uint32_t)n;
}
