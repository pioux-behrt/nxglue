// tests/core/t_core_texlinear.c: which NVN texture flags give pitch (linear) storage, and why it matters. One game
// makes its 64x1 RGBA16F sky gradient ramps with texture flag 0x40 (GFXHOST_TEXFLAG_PITCH_RT) alone and
// writes them from the CPU row by row. Read back as block-linear, only the first 2 texels (the GOB's first 16-byte sector
// row) were found; the rest came out of other parts of the GOB (zero) and the sky drew black. No GPU: tegra.c + formats.c only.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "nvn.h"

static void t_flags(void) {
    CHECK(nvn_flags_linear(0x10));        // PITCH
    CHECK(nvn_flags_linear(0x40));        // PITCH_RT
    CHECK(nvn_flags_linear(0x50));
    CHECK(nvn_flags_linear(0x48));        // (with COMPRESS)
    CHECK(!nvn_flags_linear(0));
    CHECK(!nvn_flags_linear(0x8));        // COMPRESS
    CHECK(!nvn_flags_linear(0x4));        // (no storage effect)
    CHECK(!nvn_flags_linear(0x20 | 0x1)); // TILEX, (0x1: no storage effect)
}

// A 64x1 RGBA16F row written linearly, as one game writes its ramps: read as rows it is whole; read through the
// block-linear deswizzle (the old path for 0x40) only texels 0-1 survive.
static void t_ramp_row(void) {
    const FormatInfo *f = nvn_format_info(0x29);  // RGBA16F
    CHECK(f && f->bpb == 8);
    TexLayout l = {.width = 64, .height = 1, .depth = 1, .layers = 1, .levels = 1, .fmt = f};
    tegra_layout_init(&l);
    uint64_t total = tegra_total_size(&l);
    CHECK(total >= 512);
    uint8_t *mem = calloc(1, total), *out = calloc(1, 512);
    CHECK(mem && out);
    for (int i = 0; i < 512; i++) mem[i] = (uint8_t)(i % 251 + 1);  // (the game's row, pitch 512, from the start)
    for (int i = 0; i < 512; i++) CHECK(mem[i] != 0);
    memcpy(out, mem, 512);                                        // the pitch path: one row
    CHECK(!memcmp(out, mem, 512));
    LevelLayout lv = tegra_level(&l, 0);
    tegra_deswizzle(mem + lv.offset, out, lv.wb, lv.hb, 1, f->bpb, lv.block_height_log2, lv.block_depth_log2);
    CHECK(!memcmp(out, mem, 16));                                 // texels 0-1: the GOB's first sector row
    CHECK(memcmp(out + 16, mem + 16, 16) != 0);                   // texels 2-3 on: not the game's texels
    CHECK(memcmp(out + 64, mem + 64, 448) != 0);
    free(mem);
    free(out);
}

static const th_case cases[] = {
    TH_CASE(t_flags, ""),
    TH_CASE(t_ramp_row, ""),
};
TH_MAIN(cases)
