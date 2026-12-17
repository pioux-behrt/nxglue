// tests/setdesc/hdr_check.c: settings_desc.h compiles alone as C11 and C++17 (-Wall -Wextra -Werror), twice in one
// translation unit from two paths (SETDESC_COPY_A / _B: byte-identical copies, as a port sees them), and its
// layout matches the pins below on every data model: offsets depend on the pointer size P only (4: ILP32,
// 8: LP64 and Windows LLP64). Built by tools/setdesc_hdr_check.sh (make setdesc-hdr-check). CONTRACTS 1.20.
// SPDX-License-Identifier: MIT
#ifdef SETDESC_COPY_A
#include SETDESC_COPY_A
#include SETDESC_COPY_B
#else
#include "settings_desc.h"
#include "settings_desc.h"
#endif
#if defined(SETDESC_WITH_CONFORMANCE)
#include "setdesc_conformance.h"
#endif

#ifdef __cplusplus
#define SD_ASSERT(c, m) static_assert(c, m)
#else
#define SD_ASSERT(c, m) _Static_assert(c, m)
#endif
#define P8 (sizeof(void *) == 8)
#define PIN(T, f, o4, o8) SD_ASSERT(offsetof(T, f) == (P8 ? (o8) : (o4)), #T "." #f " moved")
#define PIN_SIZE(T, s4, s8) SD_ASSERT(sizeof(T) == (P8 ? (s8) : (s4)), "sizeof " #T " changed")

SD_ASSERT(sizeof(void *) == 4 || sizeof(void *) == 8, "pointer size");
SD_ASSERT(sizeof(int32_t (*)(void *, uint32_t, int32_t *)) == sizeof(void *), "function pointer size");

PIN_SIZE(SetdescChoice, 12, 24);
PIN(SetdescChoice, value, 0, 0);
PIN(SetdescChoice, label, 4, 8);
PIN(SetdescChoice, text, 8, 16);

PIN_SIZE(SetdescItem, 92, 144);
PIN(SetdescItem, size, 0, 0);
PIN(SetdescItem, id, 4, 4);
PIN(SetdescItem, type, 8, 8);
PIN(SetdescItem, flags, 12, 12);
PIN(SetdescItem, audience, 16, 16);
PIN(SetdescItem, order, 20, 20);
PIN(SetdescItem, key, 24, 24);
PIN(SetdescItem, env, 28, 32);
PIN(SetdescItem, label, 32, 40);
PIN(SetdescItem, page, 36, 48);
PIN(SetdescItem, help, 40, 56);
PIN(SetdescItem, unit, 44, 64);
PIN(SetdescItem, min, 48, 72);
PIN(SetdescItem, max, 52, 76);
PIN(SetdescItem, step, 56, 80);
PIN(SetdescItem, def, 60, 84);
PIN(SetdescItem, scale, 64, 88);
PIN(SetdescItem, choices, 68, 96);          // LP64: 4 bytes of padding before it (92 -> 96)
PIN(SetdescItem, choice_count, 72, 104);
PIN(SetdescItem, def_text, 76, 112);        // LP64: 4 bytes of padding before it (108 -> 112)
PIN(SetdescItem, player_help, 80, 120);     // minor step (format 1.1): appended
PIN(SetdescItem, cost, 84, 128);
PIN(SetdescItem, section, 88, 136);

PIN_SIZE(SetdescState, 24, 24);
PIN(SetdescState, size, 0, 0);
PIN(SetdescState, origin, 4, 4);
PIN(SetdescState, locked, 8, 8);
PIN(SetdescState, pending, 12, 12);
PIN(SetdescState, available, 16, 16);
PIN(SetdescState, reserved, 20, 20);

PIN_SIZE(SetdescDynChoice, 212, 212);
PIN(SetdescDynChoice, value, 0, 0);
PIN(SetdescDynChoice, label, 4, 4);
PIN(SetdescDynChoice, text, 52, 52);

PIN_SIZE(SetdescList, 64, 112);
PIN(SetdescList, size, 0, 0);
PIN(SetdescList, version, 4, 4);
PIN(SetdescList, owner, 8, 8);
PIN(SetdescList, section, 12, 16);
PIN(SetdescList, variant, 16, 24);
PIN(SetdescList, items, 20, 32);
PIN(SetdescList, count, 24, 40);
PIN(SetdescList, item_stride, 28, 44);
PIN(SetdescList, ctx, 32, 48);
PIN(SetdescList, get, 36, 56);
PIN(SetdescList, set, 40, 64);
PIN(SetdescList, get_text, 44, 72);
PIN(SetdescList, set_text, 48, 80);
PIN(SetdescList, state, 52, 88);
PIN(SetdescList, choices, 56, 96);
PIN(SetdescList, generation, 60, 104);

SD_ASSERT(SETDESC_ITEM_V1_SIZE == (P8 ? 120u : 80u), "v1 item size");   // (format 1.1 appended player_help, cost, section)
SD_ASSERT(SETDESC_LIST_V1_SIZE == sizeof(SetdescList), "v1 list size");
SD_ASSERT(SETDESC_STATE_V1_SIZE == sizeof(SetdescState), "v1 state size");
SD_ASSERT((SETDESC_F_RESTART | SETDESC_F_NO_PERSIST | SETDESC_F_LEGACY_FLAT | SETDESC_F_PORT_DEFAULT |
           SETDESC_F_VK_ALIAS | SETDESC_F_BENCH_FIXED | SETDESC_F_REBUILD | SETDESC_F_SETUP | SETDESC_F_RAW_ENV | SETDESC_F_TEXT_EDIT | SETDESC_F_ENV_NXGLUE) == SETDESC_F_KNOWN_V1, "flag mask");

// the macros compile and give the right answers on a constant table
static const SetdescItem sd_items[2] = {
    { (uint32_t)sizeof(SetdescItem), 0, SETDESC_BOOL, 0, SETDESC_AUD_PLAYER, 0, "a", NULL, "A", "p", "h", NULL,
      0, 1, 1, 0, 0, NULL, 0, NULL, NULL, NULL, NULL },
    { (uint32_t)sizeof(SetdescItem), 1, SETDESC_BOOL, 0, SETDESC_AUD_PLAYER, 1, "b", NULL, "B", "p", "h", NULL,
      0, 1, 1, 1, 0, NULL, 0, NULL, NULL, NULL, NULL },
};
int setdesc_hdr_check(void);
int setdesc_hdr_check(void)
{
    SetdescList l;
    l.size = (uint32_t)sizeof l;
    l.version = NXGLUE_ABI;
    l.owner = "x";
    l.section = "y";
    l.variant = NULL;
    l.items = sd_items;
    l.count = 2;
    l.item_stride = (uint32_t)sizeof(SetdescItem);
    l.ctx = NULL;
    l.get = NULL;
    l.set = NULL;
    l.get_text = NULL;
    l.set_text = NULL;
    l.state = NULL;
    l.choices = NULL;
    l.generation = NULL;
    return SETDESC_ITEM_AT(&l, 1)->def == 1 && SETDESC_HAS(SETDESC_ITEM_AT(&l, 1), def_text) &&
           SETDESC_HAS(&l, generation) ? 0 : 1;
}
