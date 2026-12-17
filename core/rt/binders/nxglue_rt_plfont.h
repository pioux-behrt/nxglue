// nn::pl::GetSharedFont(int *count, SharedFontData *out, int max, LanguageCode), the SDK 13+ form of the shared-font
// query (layer rt-binders, header-only, outside the ABI; shape sdk-rows-3 j, was a port's runtime/pl_font.c): without
// it the SDK body loops on pl:u command 5 and the game never draws a frame. SharedFontData {u32 type, u32 pad, const
// void *address, u64 size} (0x18 B): every type 0..5 that sys-host has (syshost_pl_font: a console dump in fonts/, the
// OS fonts, the embedded font), in type order (the language does not reorder, as Ryujinx), at most `max`; *count = the
// entries written; returns true. Bound by the port entry's SDK row table next to the three older pl rows
// (nxglue_port_a64_sdk.h expands NXRT_PLFONT_ROWS); a port's own HLE row of the name still wins.
// Use: #define NXRT_PLFONT_INST <SyshostInstance * expression>, include after hle.h (compat). AArch64 guests.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <string.h>
#include "nxglue_rt.h"
#include "syshost.h"
#ifndef NXRT_PLFONT_INST
#error "nxglue_rt_plfont.h: define NXRT_PLFONT_INST (the sys-host instance expression) first"
#endif

#define NXRT_PLFONT_SYM_GET_SHARED_FONT "_ZN2nn2pl13GetSharedFontEPiPNS0_14SharedFontDataEiNS_8settings12LanguageCodeE"
#define NXRT_PLFONT__TYPES 6
#define NXRT_PLFONT__ENTRY 0x18
static void nxrt_plfont__get_shared_font(Cpu *c) {
    int32_t *count = (int32_t *)nxrt_g2h(c->x[0]);
    uint8_t *out = (uint8_t *)nxrt_g2h(c->x[1]);
    int32_t max = (int32_t)c->x[2], n = 0;
    for (uint32_t t = 0; out && t < NXRT_PLFONT__TYPES && n < max; t++) {
        uint64_t a = 0, size = 0;
        if (syshost_pl_font(NXRT_PLFONT_INST, t, &a, &size) != SYSHOST_OK || !a) continue;
        uint8_t *d = out + NXRT_PLFONT__ENTRY * n++;
        uint32_t ty = t, pad = 0;
        memcpy(d, &ty, 4), memcpy(d + 4, &pad, 4), memcpy(d + 8, &a, 8), memcpy(d + 16, &size, 8);
    }
    if (count) *count = n;
    c->x[0] = 1;
}
// X(import name, host function): the row of the entry's SDK row table
#define NXRT_PLFONT_ROWS(X) X(NXRT_PLFONT_SYM_GET_SHARED_FONT, nxrt_plfont__get_shared_font)
