// The core settings table's menu columns (util/settings_table.c, generated from src/settings/settings.tsv): the
// GfxhostSettingInfo fields HOST_ABI 12 appended (audience, item_flags, key, page; CONTRACTS §1.20 r36). No GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "gfxhost_util.h"
#include "settings_desc.h"

extern const GfxhostSettingInfo gfxhost__setting_info[];   // (util/settings_table.c, behind gfxhost_util_setting_info)
extern const uint32_t gfxhost__setting_info_count;

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void) {
    uint32_t n = gfxhost__setting_info_count, fps = 0;
    const GfxhostSettingInfo *info = gfxhost__setting_info;
    int seen = 0, items = 0;
    CHECK(info && n > 200);
    for (uint32_t i = 0; info && i < n; i++) {
        const GfxhostSettingInfo *e = (const GfxhostSettingInfo *)(const void *)((const char *)info + (size_t)i * info[0].size);
        CHECK(e->size == sizeof *e);
        if (e->audience) {
            items++;
            CHECK(e->key && e->page && e->audience <= SETDESC_AUD_DEBUG);
        } else CHECK(!e->key && !e->page && !e->item_flags);
        if (!strcmp(e->name, "NXGLUE_RESOLUTION")) {
            seen++;
            CHECK(e->audience == SETDESC_AUD_PLAYER && !strcmp(e->key, "resolution") && !strcmp(e->page, "display") &&
                  (e->item_flags & SETDESC_F_LEGACY_FLAT) && !(e->item_flags & SETDESC_F_RESTART));
        }
        if (!strcmp(e->name, "NXGLUE_GPU")) {
            seen++;
            CHECK(e->audience == SETDESC_AUD_PLAYER && !strcmp(e->key, "gpu") && (e->item_flags & SETDESC_F_RESTART));
        }
        if (!strcmp(e->name, "NXGLUE_FPS_TARGET")) fps = e->audience;
        if (!strcmp(e->name, "NXGLUE_DEBUG_FEATURE:cb_vec4")) { seen++; CHECK(e->audience == 0); }
    }
    CHECK(seen == 3 && items >= 8);
    CHECK(fps == SETDESC_AUD_PLAYER);
    if (fails) { fprintf(stderr, "t_core_settinginfo: %d failed\n", fails); return 1; }
    printf("PASS t_core_settinginfo (%d menu items of %u settings)\n", items, (unsigned)n);
    return 0;
}
