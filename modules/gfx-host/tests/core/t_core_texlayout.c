// tests/core/t_core_texlayout.c: texture storage as the console's driver lays it out - size, alignment, block height
// and depth - per texture flag bit, shape and sample count. The expected values were measured on synthetic textures by
// calling a game's own NVN texture builder; they are the driver's behaviour, no game
// data. No GPU: tegra.c + formats.c and the nvn.h helpers, the way objects.c's texture builder uses them.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "nvn.h"

// objects.c builder_layout + builder_storage_size, for a 2D (target 1), 2D array (4) or 3D (2) texture
static TexLayout lay(uint32_t target, uint32_t fmt, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t flags) {
    TexLayout t = {.fmt = nvn_format_info(fmt), .width = w, .height = h, .depth = target == 2 ? d : 1,
                   .layers = target == 4 ? d : 1, .levels = levels, .three_d = target == 2};
    tegra_layout_init(&t);
    nvn_flags_layout(&t, flags);
    return t;
}
static uint64_t size_of(uint32_t target, uint32_t fmt, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t flags,
                        uint32_t samples) {
    TexLayout t = lay(target, fmt, w, h, d, levels, flags);
    return nvn_tex_storage_size(&t, samples, (flags & (GFXHOST_TEXFLAG_BH2 | GFXHOST_TEXFLAG_NOPAD)) != 0);
}
#define RGBA8 0x25
#define BC1 0x41

// The default block height: grows while the rows are more than 2/3 of the next block, 1-16 GOBs (oracle values; the
// edges 10/11, 21/22, 42/43, 85/86 are the ones the earlier halfway rule missed)
static void t_block_height(void) {
    static const struct { uint32_t h, log2; } c[] = {{1, 0}, {8, 0}, {9, 0}, {10, 0}, {11, 1}, {15, 1}, {17, 1}, {21, 1},
                                                     {22, 2}, {24, 2}, {37, 2}, {40, 2}, {42, 2}, {43, 3}, {48, 3},
                                                     {72, 3}, {85, 3}, {86, 4}, {96, 4}, {256, 4}, {1080, 4}};
    for (size_t i = 0; i < sizeof c / sizeof *c; i++) CHECK(lay(1, RGBA8, 64, c[i].h, 1, 1, 0).block_height_log2 == c[i].log2);
    CHECK(lay(1, BC1, 64, 36, 1, 1, 0).block_height_log2 == 0);   // 9 block rows
    CHECK(lay(1, BC1, 64, 132, 1, 1, 0).block_height_log2 == 2);  // 33 block rows
    CHECK(lay(1, 0x7b, 88, 88, 1, 1, 0).block_height_log2 == 1);   // ASTC 5x5: 18 block rows, 2 GOBs
    CHECK(lay(1, 0x7b, 168, 168, 1, 1, 0).block_height_log2 == 2); // 34 block rows
    CHECK(lay(1, 0x7b, 88, 440, 1, 1, 0).block_height_log2 == 4);  // 88 block rows (8 under the halfway rule)
    CHECK(size_of(1, RGBA8, 64, 9, 1, 1, 0, 0) == 4096);
    CHECK(size_of(1, RGBA8, 64, 17, 1, 1, 0, 0) == 8192);
    CHECK(size_of(1, RGBA8, 64, 65, 1, 1, 0, 0) == 32768);
    CHECK(size_of(1, RGBA8, 100, 37, 1, 6, 0, 0) == 40448);
    CHECK(size_of(1, RGBA8, 1920, 1080, 1, 11, 0, 0) == 12374016);
    CHECK(size_of(4, RGBA8, 100, 37, 7, 1, 0, 0) == 200704);
}

// 3D: blocks one GOB high, the block depth the nearest power of two of the depth (at most 16)
static void t_3d(void) {
    static const struct { uint32_t d, log2; } c[] = {{2, 1}, {3, 2}, {4, 2}, {5, 2}, {8, 3}, {16, 4}, {17, 4}, {64, 4}};
    for (size_t i = 0; i < sizeof c / sizeof *c; i++) CHECK(lay(2, RGBA8, 32, 32, c[i].d, 1, 0).block_depth_log2 == c[i].log2);
    CHECK(lay(2, RGBA8, 64, 128, 1, 1, 0).block_height_log2 == 0);
    CHECK(size_of(2, RGBA8, 32, 32, 17, 1, 0, 0) == 131072);
    CHECK(size_of(2, RGBA8, 33, 33, 5, 1, 0, 0) == 61440);
}

// Flag bits that change the block shape: BH2 (0x2) and NOPAD (0x200)
static void t_flags_shape(void) {
    CHECK(lay(1, RGBA8, 256, 256, 1, 1, GFXHOST_TEXFLAG_BH2).block_height_log2 == 1);
    CHECK(lay(1, RGBA8, 64, 1, 1, 1, GFXHOST_TEXFLAG_BH2).block_height_log2 == 1);
    CHECK(size_of(1, RGBA8, 1920, 1080, 1, 1, GFXHOST_TEXFLAG_BH2, 0) == 8355840);
    CHECK(size_of(1, RGBA8, 1920, 1080, 1, 11, GFXHOST_TEXFLAG_BH2, 0) == 11162624);
    CHECK(size_of(1, RGBA8, 64, 33, 1, 1, GFXHOST_TEXFLAG_BH2, 0) == 12288);
    CHECK(lay(1, RGBA8, 64, 24, 1, 1, GFXHOST_TEXFLAG_NOPAD).block_height_log2 == 0);   // 3 GOBs
    CHECK(lay(1, RGBA8, 64, 384, 1, 1, GFXHOST_TEXFLAG_NOPAD).block_height_log2 == 4);  // 48 GOBs
    CHECK(size_of(1, RGBA8, 1920, 1080, 1, 1, GFXHOST_TEXFLAG_NOPAD, 0) == 8294400);
    CHECK(size_of(1, RGBA8, 1920, 1080, 1, 11, GFXHOST_TEXFLAG_NOPAD, 0) == 11087360);
    CHECK(size_of(1, BC1, 64, 132, 1, 1, GFXHOST_TEXFLAG_NOPAD, 0) == 5120);
    CHECK(size_of(1, RGBA8, 256, 256, 1, 1, GFXHOST_TEXFLAG_COMPRESS | GFXHOST_TEXFLAG_TILEX, 0) == 262144);  // (no change)
}

// Alignment: block-linear 512, PITCH 32, PITCH_RT 128 (with or without PITCH)
static void t_alignment(void) {
    CHECK(nvn_flags_alignment(0) == 512);
    CHECK(nvn_flags_alignment(GFXHOST_TEXFLAG_COMPRESS) == 512);
    CHECK(nvn_flags_alignment(GFXHOST_TEXFLAG_PITCH) == 32);
    CHECK(nvn_flags_alignment(GFXHOST_TEXFLAG_PITCH | 0x4) == 32);
    CHECK(nvn_flags_alignment(GFXHOST_TEXFLAG_PITCH_RT) == 128);
    CHECK(nvn_flags_alignment(GFXHOST_TEXFLAG_PITCH_RT | GFXHOST_TEXFLAG_PITCH) == 128);
    CHECK(nvn_flags_alignment(GFXHOST_TEXFLAG_PITCH_RT | GFXHOST_TEXFLAG_COMPRESS) == 128);
}

// Multisample storage: 2 = 2x1, 4 = 2x2, 8 = 4x2 surfaces
static void t_samples(void) {
    CHECK(size_of(1, RGBA8, 1280, 720, 1, 1, 0, 1) == 3932160);
    CHECK(size_of(1, RGBA8, 1280, 720, 1, 1, 0, 2) == 7864320);
    CHECK(size_of(1, RGBA8, 1280, 720, 1, 1, 0, 4) == 15728640);
    CHECK(size_of(1, RGBA8, 1280, 720, 1, 1, 0, 8) == 31457280);
    CHECK(size_of(1, RGBA8, 100, 37, 1, 1, 0, 2) == 53248);
    CHECK(size_of(1, RGBA8, 100, 37, 1, 1, 0, 4) == 106496);
    CHECK(size_of(1, RGBA8, 100, 37, 1, 1, 0, 8) == 204800);
    CHECK(size_of(4, RGBA8, 640, 360, 2, 1, 0, 4) == 7864320);
}

static const th_case cases[] = {
    TH_CASE(t_block_height, ""), TH_CASE(t_3d, ""), TH_CASE(t_flags_shape, ""), TH_CASE(t_alignment, ""),
    TH_CASE(t_samples, ""),
};
TH_MAIN(cases)
