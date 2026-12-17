// SPDX-License-Identifier: MIT
// gfx-host: which Vulkan device to use (gfxhost__vk_pick_device, src/device/vk_setup.c). Pure: no Vulkan calls, so
// test-core checks it with fake device lists (tests/core/t_core_gpusel.c).
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_select.h"

static int type_rank(int type) { return type == GFXHOST__GPU_DISCRETE ? 3 : type == GFXHOST__GPU_INTEGRATED ? 2 : 1; }

static int has_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    if (!n) return 0;
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return 1;
    }
    return 0;
}
static int eq_ci(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}
static int all_digits(const char *s) {
    if (!*s) return 0;
    for (; *s; s++) if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

int gfxhost__gpu_choose(const GfxhostGpuCand *c, int n, int want, const char *sel, char *reason, size_t rn) {
    int best = -1;
    for (int i = 0; i < n; i++)
        if (c[i].usable && (best < 0 || type_rank(c[i].type) > type_rank(c[best].type))) best = i;
    if (best < 0) { if (rn) snprintf(reason, rn, "no usable device"); return -1; }
    if (want >= 0) {   // (the caller's own index: the B2 presenting fallback, gfxhost-probe's argument)
        if (want < n && c[want].usable) { if (rn) snprintf(reason, rn, "index %d (caller)", want); return want; }
        if (rn) snprintf(reason, rn, "index %d (caller) not usable: default, discrete first", want);
        return best;
    }
    if (!sel || !*sel) { if (rn) snprintf(reason, rn, "default, discrete first"); return best; }
    int pick = -1;
    const char *how;
    if (all_digits(sel) && atoi(sel) < n) {   // (a number past the device count is a name: "2060")
        int i = atoi(sel);
        if (c[i].usable) pick = i;
        how = "index";
    } else if (eq_ci(sel, "discrete") || eq_ci(sel, "integrated")) {
        int t = eq_ci(sel, "discrete") ? GFXHOST__GPU_DISCRETE : GFXHOST__GPU_INTEGRATED;
        for (int i = 0; i < n && pick < 0; i++) if (c[i].usable && c[i].type == t) pick = i;
        how = "type";
    } else {
        for (int i = 0; i < n && pick < 0; i++) if (c[i].usable && has_ci(c[i].name, sel)) pick = i;
        how = "name";
    }
    if (pick >= 0) { if (rn) snprintf(reason, rn, "NXGLUE_GPU=%s (%s)", sel, how); return pick; }
    if (rn) snprintf(reason, rn, "NXGLUE_GPU=%s matches no usable device (%s): default, discrete first", sel, how);
    return best;
}

const char *gfxhost__gpu_type_name(int type) {
    switch (type) {
    case GFXHOST__GPU_INTEGRATED: return "integrated";
    case GFXHOST__GPU_DISCRETE: return "discrete";
    case GFXHOST__GPU_VIRTUAL: return "virtual";
    case GFXHOST__GPU_CPU: return "cpu";
    default: return "other";
    }
}
