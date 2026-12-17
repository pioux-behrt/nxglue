// tests/core/t_core_pcachetag.c: the pipeline cache tag (src/nvn/vulkan/pcache_tag.h) is the driver's identity only:
// the same GPU and driver give the same tag whatever build or translator made the port (no build id or translator id
// in it), and any of the GPU name, vendor, device, driver version or pipelineCacheUUID changes it. The size cap.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "vulkan/pcache_tag.h"

static const uint8_t U[16] = {0xde, 0xad, 0xbe, 0xef, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

static void t_identity_only(void) {
    char a[512], b[512];
    pcache_tag_fmt(a, sizeof a, "AMD Radeon 780M (RADV PHOENIX)", 0x1002, 0x15bf, 104857602, U);
    pcache_tag_fmt(b, sizeof b, "AMD Radeon 780M (RADV PHOENIX)", 0x1002, 0x15bf, 104857602, U);
    CHECK(!strcmp(a, b));
    CHECK(strstr(a, "AMD Radeon 780M") && strstr(a, "vendor 1002 device 15bf") && strstr(a, "driver 104857602") &&
          strstr(a, "deadbeef0102030405060708090a0b0c"));
    // (the old tag began with gfxhost__build_id() and held "translator <id> cache <n>": neither is an input now)
    CHECK(!strstr(a, "translator") && !strstr(a, "gfx-host"));
}

static void t_driver_changes_it(void) {
    char a[512], b[512];
    uint8_t u2[16];
    memcpy(u2, U, 16);
    u2[15] ^= 1;
    pcache_tag_fmt(a, sizeof a, "Turnip Adreno (TM) 643", 0x5143, 0x6030001, 100, U);
    pcache_tag_fmt(b, sizeof b, "Turnip Adreno (TM) 643", 0x5143, 0x6030001, 101, U);
    CHECK(strcmp(a, b));
    pcache_tag_fmt(b, sizeof b, "Turnip Adreno (TM) 643", 0x5143, 0x6030001, 100, u2);
    CHECK(strcmp(a, b));
    pcache_tag_fmt(b, sizeof b, "Turnip Adreno (TM) 643", 0x5143, 0x6030002, 100, U);
    CHECK(strcmp(a, b));
    pcache_tag_fmt(b, sizeof b, "Mali-G610", 0x13b5, 0x6030001, 100, U);
    CHECK(strcmp(a, b));
}

static void t_cap(void) {
    CHECK(!pcache_over_cap(256u << 20, 256) && pcache_over_cap((256u << 20) + 1, 256));
    CHECK(!pcache_over_cap(UINT64_C(1) << 40, 0) && !pcache_over_cap(UINT64_C(1) << 40, -1));
    CHECK(PCACHE_MAX_MB_DEFAULT == 0);  // no cap by default
    CHECK(pcache_over_cap(UINT64_C(5000) << 20, 4096));  // (no 32-bit overflow)
}

static const th_case cases[] = {
    TH_CASE(t_identity_only, "pipeline-precompile L0"),
    TH_CASE(t_driver_changes_it, ""),
    TH_CASE(t_cap, ""),
};
TH_MAIN(cases)
