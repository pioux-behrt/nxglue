// tools/replay/null_port.c: a port that does nothing, so the stage-A core (libgfxhost.a) links into a standalone
// program: the capture replayer (tools/replay) and the synthetic capture tests (tests/capture). It gives the core a
// hidden window and nothing else: no game plugin, so every hook keeps the core's "off" answer.
// SPDX-License-Identifier: MIT
#include "../../src/nvn/nxglue_envbool.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#include "gfxhost_entry.h"
#include "../../src/nvn/nxglue_debug.h"

// ---------------------------------------------------------------- the port's window (rows B1-B8: was the core's)
// A hidden SDL window (SDL's offscreen driver in the tests) of NXGLUE_DEBUG_TEST=replay_window's size, the core's swapchain in it, and
// a loop that only pumps events. null_port_run() (main thread) returns once null_port_quit is nonzero: the program's way out.
volatile int null_port_quit;
static SDL_Window *np_win;
static const char *const *np_inst_ext(uint32_t *n) { Uint32 k = 0; const char *const *e = SDL_Vulkan_GetInstanceExtensions(&k); *n = k; return e; }
static bool np_surface(void *inst, uint64_t *surface, const char **why) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    bool ok = SDL_Vulkan_CreateSurface(np_win, (VkInstance)inst, NULL, &s);
    *surface = (uint64_t)(uintptr_t)s, *why = ok ? "" : SDL_GetError();
    return ok;
}
static void np_pixel_size(int *w, int *h) { SDL_GetWindowSizeInPixels(np_win, w, h); }
static double np_refresh(uint32_t *display) {
    SDL_DisplayID did = SDL_GetDisplayForWindow(np_win);
    const SDL_DisplayMode *dm = did ? SDL_GetCurrentDisplayMode(did) : NULL;
    *display = did;
    return dm ? dm->refresh_rate : 0;
}
static void np_overlay(void *cmd, uint32_t w, uint32_t h, int64_t frame) { (void)cmd, (void)w, (void)h, (void)frame; }
static void np_presented(uint64_t frames) { (void)frames; }
static bool np_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
    bool ok = s && SDL_SavePNG(s, path);
    *why = ok ? "" : SDL_GetError();
    SDL_DestroySurface(s);
    return ok;
}
static const GfxhostWindow np_window = {
    .size = sizeof np_window, .instance_extensions = np_inst_ext, .create_surface = np_surface, .pixel_size = np_pixel_size,
    .refresh_hz = np_refresh, .overlay = np_overlay, .presented = np_presented, .save_png = np_save_png,
};
void gfxhost__core_window_open(const GfxhostWindow *w);   // (the core's; the testing library has no stage-A names)
void gfxhost__core_window_ready(void);
void backend_quit(void);
// NXGLUE_DEBUG_TEST=replay_window=<w>x<h> (default 1280x720) and NXGLUE_DEBUG_TEST=replay_hidden (set: hidden).
static void null_port_window(void) {
    if (np_win) return;
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "null port: SDL_Init: %s\n", SDL_GetError()); exit(1); }
    int w = 1280, h = 720;
    const char *ws = nxglue_getenv("NXGLUE_DEBUG_TEST:replay_window");
    if (ws) sscanf(ws, "%dx%d", &w, &h);
    SDL_WindowFlags fl = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (nxglue_env_bool(nxglue_getenv("NXGLUE_DEBUG_TEST:replay_hidden"), 0)) fl |= SDL_WINDOW_HIDDEN;
    np_win = SDL_CreateWindow("gfx-host", w, h, fl);
    if (!np_win) { fprintf(stderr, "null port: SDL_CreateWindow: %s\n", SDL_GetError()); exit(1); }
    gfxhost__core_window_open(&np_window);
}
int null_port_run(void) {
    null_port_window();
    gfxhost__core_window_ready();
    for (;;) {
        if (__atomic_load_n(&null_port_quit, __ATOMIC_ACQUIRE)) return null_port_quit;
        SDL_Event e;
        while (SDL_WaitEventTimeout(&e, 16))
            if (e.type == SDL_EVENT_QUIT) { backend_quit(); exit(0); }
    }
}
