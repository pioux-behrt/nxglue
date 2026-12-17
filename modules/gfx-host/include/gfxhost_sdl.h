// gfx-host helpers for ports whose window is an SDL3 window (header only: no library code, no ABI). Include it after
// <SDL3/SDL.h>.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdlib.h>

// The drawable size for the port's GfxhostWindow.pixel_size: SDL_GetWindowSizeInPixels, except that a fullscreen
// window whose size is within 2 pixels of the display's native mode gets exactly the native mode's size.
// Why: on Wayland with a fractional scale SDL computes the pixel size from the rounded logical size (KDE 1.95 on a
// 2560x1600 panel: logical 1313x821 -> 2560.35x1600.95 -> 2560x1601), so the swapchain was one row taller than the output.
// A full-output buffer of the output's own size is the case compositors handle directly (direct scanout); the odd size
// is not. The native mode is the largest mode of SDL_GetFullscreenDisplayModes
// with density 1 (SDL's Wayland backend lists the output's own pixel mode that way, first). Returns true when it changed the size.
static inline bool gfxhost_sdl_pixel_size(SDL_Window *window, int *w, int *h) {
    if (!SDL_GetWindowSizeInPixels(window, w, h)) { *w = *h = 0; return false; }
    if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) || *w <= 0 || *h <= 0) return false;
    int n = 0, bw = 0, bh = 0;
    SDL_DisplayMode **m = SDL_GetFullscreenDisplayModes(SDL_GetDisplayForWindow(window), &n);
    for (int i = 0; m && i < n; i++)   // (pixel modes only: the scaled desktop mode, 1313x821 at 1.9497, gives 1601 again)
        if (m[i]->pixel_density == 1.0f && (long long)m[i]->w * m[i]->h > (long long)bw * bh) bw = m[i]->w, bh = m[i]->h;
    SDL_free(m);
    if (!bw || (bw == *w && bh == *h) || abs(*w - bw) > 2 || abs(*h - bh) > 2) return false;
    *w = bw, *h = bh;
    return true;
}
