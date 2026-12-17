// nxglue: the SDL3 window and what a Vulkan presenter asks of it. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <SDL3/SDL_vulkan.h>
#include "nxglue_int.h"

static NxglueErr sdl_fail(const char *what) {
    snprintf(nxglue__s.err, sizeof nxglue__s.err, "%s: %s", what, SDL_GetError());
    return NXGLUE_E_SDL;
}

// The window icon: the nxglue mark at 64 px, the fused favicon at 32 px as its small alternate (docs/logo/; the bytes from
// tools/art/mkwindowicon.py). No icon is not an error: the window opens without one.
#include "window_icon.inc"
static void window_icon(SDL_Window *w) {
    SDL_Surface *big = SDL_CreateSurfaceFrom(icon64_w, icon64_h, SDL_PIXELFORMAT_RGBA32, (void *)icon64_px, icon64_w * 4);
    SDL_Surface *small = SDL_CreateSurfaceFrom(icon32_w, icon32_h, SDL_PIXELFORMAT_RGBA32, (void *)icon32_px, icon32_w * 4);
    if (big && small) SDL_AddSurfaceAlternateImage(big, small);
    if (big) SDL_SetWindowIcon(w, big);
    SDL_DestroySurface(small);
    SDL_DestroySurface(big);
}

// Exclusive fullscreen (NXGLUE_WIN_EXCLUSIVE, the fullscreen_mode row): the window's fullscreen mode is the display's
// own desktop size and rate (the closest real mode), so SDL changes the output mode instead of covering it with a
// borderless window. Under a Wayland compositor SDL emulates it (the output mode stays the OS setting). No mode: the
// borderless default stays and is logged.
static void exclusive_mode(SDL_Window *w) {
    const SDL_DisplayID d = SDL_GetDisplayForWindow(w);
    const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(d);
    SDL_DisplayMode m;
    if (dm && SDL_GetClosestFullscreenDisplayMode(d, dm->w, dm->h, dm->refresh_rate, true, &m) && SDL_SetWindowFullscreenMode(w, &m))
        fprintf(stderr, "[window] fullscreen: exclusive %dx%d@%.2f\n", m.w, m.h, (double)m.refresh_rate);
    else fprintf(stderr, "[window] fullscreen: exclusive asked, no display mode (%s): borderless\n", SDL_GetError());
}

NxglueErr nxglue_window_open(const NxglueWindowConfig *win) {
    NxglueState *s = &nxglue__s;
    if (!s->inited) return NXGLUE_E_STATE;
    if (s->window) return NXGLUE_OK;
    if (win && win->size < sizeof *win) return NXGLUE_E_ARG;
    const uint32_t f = win ? win->flags : 0;
    const int ww = win && win->w > 0 && win->h > 0 ? win->w : 1280, wh = win && win->w > 0 && win->h > 0 ? win->h : 720;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (f & NXGLUE_WIN_NO_ACTIVATE) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    if (!SDL_Init(SDL_INIT_VIDEO | ((f & NXGLUE_WIN_NO_GAMEPAD) ? 0 : SDL_INIT_GAMEPAD))) return sdl_fail("SDL_Init");
    s->sdl_started = true;
    SDL_WindowFlags wf = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (!(f & NXGLUE_WIN_NO_VULKAN)) wf |= SDL_WINDOW_VULKAN;
    if (f & NXGLUE_WIN_HIDDEN) wf |= SDL_WINDOW_HIDDEN;
    s->window = SDL_CreateWindow(win && win->title ? win->title : s->cfg.app_name, ww, wh, wf);
    if (!s->window) return sdl_fail("SDL_CreateWindow");
    window_icon(s->window);
    s->window_flags = f;
    if ((f & NXGLUE_WIN_EXCLUSIVE) && !(f & NXGLUE_WIN_HIDDEN)) exclusive_mode(s->window);
    if ((f & NXGLUE_WIN_FULLSCREEN) && !(f & NXGLUE_WIN_HIDDEN)) SDL_SetWindowFullscreen(s->window, true);
    return NXGLUE_OK;
}
SDL_Window *nxglue_window(void) { return nxglue__s.window; }

// SDL_GetWindowSizeInPixels, except that a fullscreen window within 2 pixels of the display's native mode gets that
// mode's size. On Wayland with a fractional scale SDL computes pixels from the rounded logical size (KDE 1.95 on a
// 2560x1600 panel: 1313x821 logical -> 2560x1601), one row more than the output, which costs direct scanout. The
// native mode: the largest fullscreen mode of pixel density 1.
bool nxglue_pixel_size(int *w, int *h) {
    SDL_Window *win = nxglue__s.window;
    if (!win || !SDL_GetWindowSizeInPixels(win, w, h)) { *w = *h = 0; return false; }
    if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN) || *w <= 0 || *h <= 0) return false;
    int n = 0, bw = 0, bh = 0;
    SDL_DisplayMode **m = SDL_GetFullscreenDisplayModes(SDL_GetDisplayForWindow(win), &n);
    for (int i = 0; m && i < n; i++)
        if (m[i]->pixel_density == 1.0f && (long long)m[i]->w * m[i]->h > (long long)bw * bh) bw = m[i]->w, bh = m[i]->h;
    SDL_free(m);
    if (!bw || (bw == *w && bh == *h) || abs(*w - bw) > 2 || abs(*h - bh) > 2) return false;
    *w = bw, *h = bh;
    return true;
}
double nxglue_refresh_hz(uint32_t *display) {
    SDL_DisplayID did = nxglue__s.window ? SDL_GetDisplayForWindow(nxglue__s.window) : 0;
    const SDL_DisplayMode *dm = did ? SDL_GetCurrentDisplayMode(did) : NULL;
    if (display) *display = did;
    return dm && dm->refresh_rate > 0 ? dm->refresh_rate : 60.0;
}
const char *const *nxglue_vk_instance_extensions(uint32_t *n) {
    Uint32 k = 0;
    const char *const *e = SDL_Vulkan_GetInstanceExtensions(&k);
    *n = k;
    return e;
}
bool nxglue_vk_create_surface(void *vk_instance, uint64_t *surface, const char **why) {
    VkSurfaceKHR s = 0;
    bool ok = nxglue__s.window && SDL_Vulkan_CreateSurface(nxglue__s.window, (VkInstance)vk_instance, NULL, &s);
    *surface = (uint64_t)(uintptr_t)s;
    *why = ok ? "" : SDL_GetError();
    return ok;
}
bool nxglue_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)(uintptr_t)rgba, (int)w * 4);
    bool ok = s && SDL_SavePNG(s, path);
    *why = ok ? "" : SDL_GetError();
    SDL_DestroySurface(s);
    return ok;
}
