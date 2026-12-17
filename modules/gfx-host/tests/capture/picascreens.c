// tests/capture/picascreens.c: the PICA200 renderer on the library's device and its two screens (include/gfxhost_pica.h
// G4, CONTRACTS §1.48 r95) on lavapipe, through the outside-renderer screens (gfxhost_vk_external.h §1.40):
//   - gfxhost_pica_setup before the window (refusals; the device want; config: cache id, the renderer's pipeline key),
//     gfxhost_pica_renderer after it (refusals, busy), gfxhost_pica_frame without a renderer: unsupported;
//   - frames of two CPU-written buffers (top RGBA8 in four quadrant colours, bottom RGB565 one colour) presented each
//     frame: the window shot of frame SHOT_FRAME by pixel (each quadrant of the top screen where the panel shows it,
//     the bottom screen's colour), the rects (two, both drawn), map_point at the bottom screen's centre (screen 1,
//     the touch screen, its centre pixel at the render scale);
//   - the render scale from the main screen's place: 1x in the stacked default (320 x 180 window), 2x in main-only
//     at 960 x 540 (picascreens.sh), the frames' images at that size;
//   - -wide: the port's default for the Widescreen row on (GFXHOST_PICA_SETUP_WIDESCREEN): the top screen 426 x
//     240 (16:9), the CPU-written buffer in its centre 400 columns, black sides; -wide -narrow: the player's row off
//     (NXGLUE_WIDESCREEN=0, picascreens.sh) wins over the port's default: 5:3 as without it;
//   - gfxhost_pica_destroy, then gfxhost_quit: the pipeline cache saved with the renderer's key in its tag.
//   picascreens [-v] [-scale N] [-win WxH] [-wide [-narrow]]   exit 0: as expected; anything else: failed
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "gfxhost_vk_external.h"
#include "gfxhost_pica.h"

#define SHOT_FRAME 6       // NXGLUE_DEBUG_SHOT=window_shot (picascreens.sh): the window image as frame index 5 is presented
#define FRAMES 12
#define HEAP_LEN (16ull << 20)
#define MAX_PX (1024 * 640)

static GfxhostInstance *inst;
static int verbose, fails, result = 1, want_scale = 1, win_w = 320, win_h = 180, port_wide, want_wide;
static _Atomic int quit_flag;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } \
                           else if (verbose) { fprintf(stderr, "ok: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

// ---- the port's window (as tests/capture/extpresent.c)
static SDL_Window *win;
static const char *const *w_inst_ext(uint32_t *n) { Uint32 k = 0; const char *const *e = SDL_Vulkan_GetInstanceExtensions(&k); *n = k; return e; }
static bool w_surface(void *vi, uint64_t *surface, const char **why) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    bool ok = SDL_Vulkan_CreateSurface(win, (VkInstance)vi, NULL, &s);
    *surface = (uint64_t)(uintptr_t)s, *why = ok ? "" : SDL_GetError();
    return ok;
}
static void w_pixel_size(int *w, int *h) { SDL_GetWindowSizeInPixels(win, w, h); }
static double w_refresh(uint32_t *display) { *display = 0; return 60.0; }
static void w_overlay(void *cmd, uint32_t w, uint32_t h, int64_t frame) { (void)cmd, (void)w, (void)h, (void)frame; }
static void w_presented(uint64_t frames) { (void)frames; }
static uint8_t shot_px[MAX_PX * 4];
static uint32_t shot_w, shot_h;
static _Atomic int shot_done;
static bool w_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why) {
    (void)path;
    *why = "";
    if ((size_t)w * h <= MAX_PX) memcpy(shot_px, rgba, (size_t)w * h * 4), shot_w = w, shot_h = h;
    atomic_store(&shot_done, 1);
    return true;
}
static const GfxhostWindow window = {
    .size = sizeof window, .instance_extensions = w_inst_ext, .create_surface = w_surface, .pixel_size = w_pixel_size,
    .refresh_hz = w_refresh, .overlay = w_overlay, .presented = w_presented, .save_png = w_save_png,
};

// ---- the guest's memory: VRAM 0x18000000 (6 MB)
enum { VRAM = 0x18000000u, VRAM_SIZE = 6u << 20, FB_TOP = VRAM + 0x100000, FB_BOT = VRAM + 0x200000 };
static uint8_t vram[VRAM_SIZE];
static uint8_t *G(uint32_t a, uint32_t len) { return a >= VRAM && a - VRAM + (uint64_t)len <= VRAM_SIZE ? vram + (a - VRAM) : NULL; }
static uint8_t *m_span(void *u, uint32_t a, uint32_t len) { (void)u; return G(a, len); }
static void m_read(void *u, uint32_t a, void *dst, uint32_t len) { (void)u; uint8_t *p = G(a, len); if (p) memcpy(dst, p, len); else memset(dst, 0, len); }
static void m_write(void *u, uint32_t a, const void *src, uint32_t len) { (void)u; uint8_t *p = G(a, len); if (p) memcpy(p, src, len); }

// the top screen's quadrants (screen x < 200, y < 120), RGBA8 in memory as A B G R bytes; the bottom's RGB565 colour
static const uint8_t quad_rgb[4][3] = {{220, 40, 40}, {40, 200, 60}, {50, 70, 230}, {230, 210, 40}};
static const uint16_t bot565 = (uint16_t)(20u << 11 | 40u << 5 | 25u);   // r 165, g 162, b 206
static void buffers(void) {
    for (uint32_t x = 0; x < 400; x++)       // (a buffer row is a screen column; column c shows at y = 239 - c)
        for (uint32_t c = 0; c < 240; c++) {
            const uint8_t *q = quad_rgb[(x >= 200) + 2 * (239 - c >= 120)];
            uint8_t *p = vram + (FB_TOP - VRAM) + (x * 240 + c) * 4;
            p[0] = 255, p[1] = q[2], p[2] = q[1], p[3] = q[0];
        }
    for (uint32_t i = 0; i < 240 * 320; i++)
        vram[FB_BOT - VRAM + i * 2] = (uint8_t)bot565, vram[FB_BOT - VRAM + i * 2 + 1] = (uint8_t)(bot565 >> 8);
}
static bool near(const uint8_t *p, const uint8_t *c, int tol) {
    return abs(p[0] - c[0]) <= tol && abs(p[1] - c[1]) <= tol && abs(p[2] - c[2]) <= tol;
}
static const uint8_t *px_at(float x, float y) { return shot_px + ((size_t)(int)y * shot_w + (size_t)(int)x) * 4; }

static void *renderer(void *arg) {
    (void)arg;
    gfxhost_pica_desc d = {.size = sizeof d, .mem = {.size = sizeof d.mem, .span = m_span, .read = m_read,
                                                     .write = m_write}};
    gfxhost_pica *p = gfxhost_pica_create(&d);
    CHECK(p != NULL, "gfxhost_pica_create");
    if (!p) goto end;
    CHECK(gfxhost_pica_frame(p) == GFXHOST_E_UNSUPPORTED, "frame without a renderer: unsupported");
    CHECK(gfxhost_pica_renderer(NULL, inst) == GFXHOST_E_INVALID, "renderer: NULL");
    uint32_t r = gfxhost_pica_renderer(p, inst);
    CHECK(r == GFXHOST_OK, "gfxhost_pica_renderer: %#x", r);
    if (r != GFXHOST_OK) goto end;
    CHECK(gfxhost_pica_renderer(p, inst) == GFXHOST_E_BUSY, "renderer again: busy");
    buffers();
    gfxhost_pica_set_framebuffer(p, 0, 0, FB_TOP, FB_TOP, 240 * 4, 0);   // RGBA8
    gfxhost_pica_set_framebuffer(p, 1, 0, FB_BOT, FB_BOT, 240 * 2, 2);   // RGB565
    int bad = 0;
    for (int f = 0; f < FRAMES; f++) {
        r = gfxhost_pica_frame(p);
        if (r != GFXHOST_OK && bad++ < 3) fprintf(stderr, "FAIL: frame %d: %#x\n", f, r);
        usleep(16000);
    }
    CHECK(!bad, "%d frames presented", FRAMES);
    gfxhost_pica_stats st = {.size = sizeof st};
    gfxhost_pica_get_stats(p, &st);
    CHECK(st.frames == FRAMES, "stats: frames %llu", (unsigned long long)st.frames);
    CHECK(st.scale == (uint32_t)want_scale, "render scale %u from the render size hint (want %d)", st.scale, want_scale);
    CHECK(st.wide == (want_wide ? 426u : 0u), "widescreen: the top screen's columns %u (want %u)", st.wide,
          want_wide ? 426u : 0u);
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);
    CHECK(atomic_load(&shot_done) && shot_w == (uint32_t)win_w && shot_h == (uint32_t)win_h, "the window shot (%ux%u)",
          shot_w, shot_h);
    GfxhostScreenRect rc[2];
    uint32_t n = 0;
    CHECK(gfxhost_vk_external_screen_rects(inst, rc, 2, &n) == GFXHOST_OK && n == 2, "rects: two screens (%u)", n);
    if (atomic_load(&shot_done) && n == 2) {
        if (verbose)
            fprintf(stderr, "picascreens: top %.0f,%.0f %.0fx%.0f vis %u; bottom %.0f,%.0f %.0fx%.0f vis %u\n", rc[0].x,
                    rc[0].y, rc[0].w, rc[0].h, rc[0].visible, rc[1].x, rc[1].y, rc[1].w, rc[1].h, rc[1].visible);
        float cols = want_wide ? 426.0f : 400.0f, m = (cols - 400.0f) / 2.0f;
        CHECK(rc[0].visible && rc[0].w > 0 && fabsf(rc[0].w / rc[0].h - cols / 240.0f) < 0.05f, "top: drawn, %s",
              want_wide ? "16:9" : "5:3");
        if (want_wide) {   // the sides: no buffer there (the CPU wrote it), black
            for (int sd = 0; sd < 2; sd++) {
                const uint8_t blk[3] = {0, 0, 0};
                float x = rc[0].x + rc[0].w * (sd ? cols - 6.0f : 6.0f) / cols, y = rc[0].y + rc[0].h / 2;
                const uint8_t *g = px_at(x, y);
                CHECK(near(g, blk, 3), "top %s side at %.0f,%.0f: black (%d %d %d)", sd ? "right" : "left", x, y, g[0],
                      g[1], g[2]);
            }
        }
        for (int qd = 0; qd < 4; qd++) {   // each quadrant's centre where the panel shows it (left / right, upper / lower)
            float x = rc[0].x + rc[0].w * (m + ((qd & 1) ? 300.0f : 100.0f)) / cols,
                  y = rc[0].y + rc[0].h * ((qd & 2) ? 0.75f : 0.25f);
            const uint8_t *g = px_at(x, y);
            CHECK(near(g, quad_rgb[qd], 3), "top quadrant %d at %.0f,%.0f: %d %d %d, want %d %d %d", qd, x, y, g[0], g[1],
                  g[2], quad_rgb[qd][0], quad_rgb[qd][1], quad_rgb[qd][2]);
        }
        if (rc[1].visible) {
            const uint8_t want[3] = {165, 162, 206};
            const uint8_t *g = px_at(rc[1].x + rc[1].w / 2, rc[1].y + rc[1].h / 2);
            CHECK(fabsf(rc[1].w / rc[1].h - 4.0f / 3.0f) < 0.05f && near(g, want, 2),
                  "bottom: 4:3, colour %d %d %d (RGB565 165 162 206)", g[0], g[1], g[2]);
            GfxhostScreenPoint pt = {.size = sizeof pt};
            uint32_t mr = gfxhost_vk_external_map_point(inst, rc[1].x + rc[1].w / 2, rc[1].y + rc[1].h / 2, &pt);
            CHECK(mr == GFXHOST_OK && pt.screen == GFXHOST_PICA_SCREEN_BOTTOM && pt.inside && !pt.hidden &&
                  fabsf(pt.x / (float)want_scale - 160) < 2 && fabsf(pt.y / (float)want_scale - 120) < 2,
                  "map: the bottom screen's centre is the touch screen's pixel %.1f,%.1f (scale %d)", pt.x, pt.y, want_scale);
        } else {
            CHECK(want_scale > 1, "bottom not drawn only in the main-only run");
        }
    }
    gfxhost_pica_destroy(p);
    if (!fails)
        fprintf(stderr, "ok: picascreens scale %d%s: frames, screens by pixel, rects, map, render scale\n", want_scale,
                want_wide ? " widescreen" : "");
end:
    gfxhost_quit(inst);
    {   // the pipeline cache, saved at quit with the renderer's key in its tag
        FILE *tf = fopen("cache/ext_pipelines.bin.tag", "rb");
        char tag[1024] = "";
        if (tf) { size_t k = fread(tag, 1, sizeof tag - 1, tf); tag[k] = 0; fclose(tf); }
        CHECK(strstr(tag, "| ext test-pica.1 | key gfxhost-pica 1") != NULL, "pipeline cache tag: %s", tag);
    }
    result = fails ? 1 : 0;
    atomic_store(&quit_flag, 1);
    return NULL;
}

static uint8_t heap[HEAP_LEN] __attribute__((aligned(4096)));
static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) { (void)hc; if (level <= 2 || verbose) fputs(m, stderr); }

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        if (!strcmp(argv[i], "-scale") && i + 1 < argc) want_scale = atoi(argv[++i]);
        if (!strcmp(argv[i], "-win") && i + 1 < argc && sscanf(argv[++i], "%dx%d", &win_w, &win_h) != 2) return 2;
        if (!strcmp(argv[i], "-wide")) port_wide = want_wide = 1;
        if (!strcmp(argv[i], "-narrow")) want_wide = 0;   // (with NXGLUE_WIDESCREEN=0: the player's choice wins)
    }
    if (win_w * win_h > MAX_PX) return 2;
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size, .terminate = terminate};
    GfxhostGuestRegion rg = {.size = sizeof rg, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = (uint64_t)(uintptr_t)heap,
                             .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = heap};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &rg});
    CHECK(inst != NULL, "gfxhost_create");
    gfxhost_pica_setup_info s = {.size = sizeof s, .flags = port_wide ? GFXHOST_PICA_SETUP_WIDESCREEN : 0,
                                 .cache_id = "test-pica.1"}, b;
    CHECK(gfxhost_pica_setup(inst, NULL) == GFXHOST_E_INVALID, "setup: NULL");
    b = s, b.size = 8;          CHECK(gfxhost_pica_setup(inst, &b) == GFXHOST_E_INVALID, "setup: size");
    b = s, b.flags = 2;         CHECK(gfxhost_pica_setup(inst, &b) == GFXHOST_E_INVALID, "setup: flags");
    b = s, b.cache_id = "a/b";  CHECK(gfxhost_pica_setup(inst, &b) == GFXHOST_E_INVALID, "setup: a / in the cache id");
    CHECK(gfxhost_pica_setup(inst, &s) == GFXHOST_OK, "gfxhost_pica_setup");
    GfxhostVkExternalLayouts l = {.size = sizeof l, .dflt = GFXHOST_SCREEN_LAYOUT_STACKED};   // (the port's own call)
    CHECK(gfxhost_vk_external_layouts(inst, &l) == GFXHOST_OK, "layouts: stacked by default");
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "FAIL: SDL_Init: %s\n", SDL_GetError()); return 1; }
    win = SDL_CreateWindow("picascreens", win_w, win_h, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
    if (!win) { fprintf(stderr, "FAIL: SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    gfxhost_window_open(inst, &window);
    gfxhost_window_ready(inst);
    CHECK(gfxhost_pica_setup(inst, &s) == GFXHOST_E_BUSY, "setup after the window: busy");
    pthread_t t;
    pthread_create(&t, NULL, renderer, NULL);
    while (!atomic_load(&quit_flag)) {
        SDL_Event e;
        while (SDL_WaitEventTimeout(&e, 16)) {}
    }
    pthread_join(t, NULL);
    fflush(stderr);
    _exit(result);
}
