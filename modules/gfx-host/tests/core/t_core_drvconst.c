// tests/core/t_core_drvconst.c: the driver constant buffer's largest point size, c[0x0][0x610] (src/nvn/vulkan/drvconst.h).
// Left 0, every point sprite clamped to size 0 (one game's fog level). No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "vulkan/drvconst.h"

static float word(const uint32_t *d, uint32_t ofs) { float f; memcpy(&f, &d[ofs / 4], 4); return f; }

static void t_set(void) {
    uint32_t d[0x800 / 4] = {0};
    drv_set_point_size(d, 0x800, 256.0f);
    CHECK(word(d, 0x610) == 256.0f);
    CHECK(d[0x60c / 4] == 0 && d[0x614 / 4] == 0);  // (only that word; the storage tables end at 0x60f)
}
static void t_fallback(void) {
    uint32_t d[0x800 / 4] = {0};
    drv_set_point_size(d, 0x800, 0.0f);
    CHECK(word(d, 0x610) == 2048.0f);
    CHECK(drv_max_point_size(1.0f) == 1.0f && drv_max_point_size(-3.0f) == 2048.0f);
}
static void t_short(void) {  // a buffer bound shorter than the word keeps its bytes
    uint32_t d[0x800 / 4] = {0};
    drv_set_point_size(d, 0x610, 64.0f);
    CHECK(d[0x610 / 4] == 0);
    drv_set_point_size(d, 0x614, 64.0f);
    CHECK(word(d, 0x610) == 64.0f);
}

static const th_case cases[] = {
    TH_CASE(t_set, "driver constants"), TH_CASE(t_fallback, "driver constants"), TH_CASE(t_short, "driver constants"),
};
TH_MAIN(cases)
