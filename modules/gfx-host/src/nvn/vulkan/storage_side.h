// gfx-host: storage views of resolution-scaled textures (SUST.B into a scalable render target; textures.c
// vk_storage_view, exec_compute.c dispatch_compute). Pure geometry, no Vulkan: tests/core/t_core_scaledstore.c.
// A compute shader's imageStore / imageLoad coordinates are the game's texels. A scalable texture's image is the game
// size times its allocation scale (ax, ay) and its contents cover the game size times its contents scale (sx, sy). At
// exactly 1x (all four 1) the image is the game's: a direct view. Otherwise the dispatch stores through a game-size side
// image: the scaled contents are blitted into it before the dispatch (a store may write part of it, a load reads it),
// and it is blitted back onto the contents' region after. Graphics stages store inside a render pass, where no blit can
// be recorded: they keep the 1x1 dummy (stores go nowhere) as before.
// SPDX-License-Identifier: MIT
#ifndef GFXHOST_STORAGE_SIDE_H
#define GFXHOST_STORAGE_SIDE_H
#include <stdbool.h>
#include <stdint.h>
#include <math.h>

enum { SSIDE_DIRECT = 0, SSIDE_SIDE = 1, SSIDE_NONE = 2 };

// which storage path a texture gets: a non-scalable texture, or a scalable one at exactly 1x, a direct view; a scaled
// one in a compute dispatch a side image; a scaled one in a graphics stage none (the dummy)
static inline int sside_path(bool scalable, float sx, float sy, float ax, float ay, bool compute) {
    if (!scalable || (sx == 1 && sy == 1 && ax == 1 && ay == 1)) return SSIDE_DIRECT;
    return compute ? SSIDE_SIDE : SSIDE_NONE;
}

// One mip level's two rectangles (from 0,0): the side image's (the game's level size gw x gh >> level) and the scaled
// contents' in the image (that times sx, sy, rounded, at least 1, at most the image's level size iw x ih >> level).
typedef struct { int32_t side_w, side_h, img_w, img_h; } SsideRect;
static inline SsideRect sside_rect(uint32_t gw, uint32_t gh, uint32_t iw, uint32_t ih, uint32_t level, float sx, float sy) {
    SsideRect r;
    uint32_t lw = gw >> level, lh = gh >> level, liw = iw >> level, lih = ih >> level;
    if (lw < 1) lw = 1;
    if (lh < 1) lh = 1;
    if (liw < 1) liw = 1;
    if (lih < 1) lih = 1;
    r.side_w = (int32_t)lw, r.side_h = (int32_t)lh;
    int32_t x = (int32_t)lroundf((float)lw * sx), y = (int32_t)lroundf((float)lh * sy);
    if (x < 1) x = 1;
    if (y < 1) y = 1;
    if (x > (int32_t)liw) x = (int32_t)liw;
    if (y > (int32_t)lih) y = (int32_t)lih;
    r.img_w = x, r.img_h = y;
    return r;
}
#endif
