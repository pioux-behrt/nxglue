// SPDX-License-Identifier: MIT
// gfxhost_game_size_pick / _gen in the B2 library (CONTRACTS §1.29). The B2 library has no Resolution choice of its
// own: pick keeps the game's request (0: no ladder) and the generation never changes. They exist so the B2 library
// defines every call gfxhost_next.h declares (symcheck --complete); the stage-A core (src/nvn/game_size.c) does the
// real work.
#include <stdint.h>
#include "api.h"

uint32_t gfxhost_game_size_pick(uint32_t req_w, uint32_t req_h, uint32_t *w, uint32_t *h) {
    if (w) *w = req_w;
    if (h) *h = req_h;
    return 0;
}
uint32_t gfxhost_game_size_gen(void) { return 1; }
