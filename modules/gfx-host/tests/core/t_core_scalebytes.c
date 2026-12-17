// The render-scale model's scalable-target bytes (game_size.c, scale-log-bytes): each target counts at its own allocation
// scale, so the "at 1080 lines" projection and the memory budget do not take a target made at 1x (before the first frame,
// or before a scale change makes it again) for one at the frame's E. No GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "game_size.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define MB (1024 * 1024)

int main(void) {
    gfxhost__gs_test_reset();
    CHECK(gfxhost__gs_scalable_bytes_1080(1080) == 0);
    // a 1920x1080 RGBA8 target made at scale 1 (before the first frame): 8 MB, 8 MB at scale 1
    gfxhost__gs_note_target(1920, 1080, 8 * MB, 8 * MB);
    CHECK(gfxhost__gs_scalable_bytes() == 8 * MB);
    CHECK(gfxhost__gs_scalable_bytes_1080(1080) == 8 * MB);       // (game 1080 lines: E 1080 = scale 1)
    CHECK(gfxhost__gs_scalable_bytes_1080(540) == 32 * MB);       // (game 540 lines: E 1080 = scale 2)
    // the same size made at scale 0.5 (E 540 on a 1080-line game): 2 MB allocated, 8 MB at scale 1
    gfxhost__gs_note_target(1920, 1080, 2 * MB, 8 * MB);
    CHECK(gfxhost__gs_scalable_bytes() == 10 * MB);
    CHECK(gfxhost__gs_scalable_bytes_1080(1080) == 16 * MB);      // (11-29 rule: 10 MB x (1080/540)^2 = 40 MB, 2.5x high)
    // freed: both counts drop by the target's own figures
    gfxhost__gs_note_target(0, 0, -8 * MB, -8 * MB);
    CHECK(gfxhost__gs_scalable_bytes() == 2 * MB && gfxhost__gs_scalable_bytes_1080(1080) == 8 * MB);
    CHECK(gfxhost__gs_scalable_bytes_1080(0) == 8 * MB);          // (no frame yet: the console lines, 1080)
    gfxhost__gs_test_reset();
    CHECK(gfxhost__gs_scalable_bytes() == 0 && gfxhost__gs_scalable_bytes_1080(1080) == 0);
    if (!fails) printf("PASS: scalable bytes - each target at its own allocation scale; projection at 1080 lines by game size\n");
    return fails != 0;
}
