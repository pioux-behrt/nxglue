// gfx-host: ray tracing, the core side: settings, the port's scene table, the public calls (gfxhost_rt.h; CONTRACTS
// section 1.41). The Vulkan side (capture, structures, probe, debug view) is vulkan/exec_rt.c; it reports its level
// and figures here. research/rt-hooks-design-20261201.md.
// SPDX-License-Identifier: MIT
#include "rt.h"
#include <math.h>
#include <stddef.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int port_enabled = -1, port_view = -1;   // (gfxhost_rt_set; -1: not set)
static uint32_t caps_level = GFXHOST_RT_NONE;   // (exec_rt.c gfxhost__rt_set_caps; NONE until the device is made)
static float caps_mrays;
static bool caps_active;
static GfxhostRtStats last_stats;

static int mode_of(const char *e) {
    if (!e || !*e) return -1;
    if (!strcmp(e, "force")) return 2;
    if (!strcmp(e, "on") || !strcmp(e, "1")) return 1;
    if (!strcmp(e, "off") || !strcmp(e, "0")) return 0;
    return -2;
}

int gfxhost__rt_mode(void) {
    const char *e = gfxhost__getenv("NXGLUE_RT");
    int m = mode_of(e);
    if (m == -2) {
        static int logged;
        if (!logged++) LOG("[rt] NXGLUE_RT=%s not understood (off | on | force): off\n", e);
        return 0;
    }
    if (m >= 0) return m;
    return port_enabled > 0 ? 1 : 0;
}

int gfxhost__rt_view(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:rt_view");
    int v = !e || !*e ? (port_view > 0 ? port_view : 0) : !strcmp(e, "off") ? 0 : !strcmp(e, "distance") ? 1
          : !strcmp(e, "check") ? 2 : atoi(e);  // choices off / distance / check, or 0 / 1 / 2
    return v >= 0 && v <= 2 ? v : 0;
}

uint32_t gfxhost__rt_mem_mb(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:rt_mem");
    long v = e && *e ? strtol(e, NULL, 10) : 256;
    return v < 64 ? 64u : v > 4096 ? 4096u : (uint32_t)v;
}

void gfxhost__rt_set_caps(uint32_t level, float mrays, bool active) {
    pthread_mutex_lock(&mu);
    caps_level = level, caps_mrays = mrays, caps_active = active;
    pthread_mutex_unlock(&mu);
}

bool gfxhost__rt_offered(void) {
    pthread_mutex_lock(&mu);
    uint32_t lv = caps_level;
    pthread_mutex_unlock(&mu);
    return lv == GFXHOST_RT_OK || lv == GFXHOST_RT_UNTESTED;
}

void gfxhost__rt_set_stats(const GfxhostRtStats *s) {
    pthread_mutex_lock(&mu);
    last_stats = *s;
    pthread_mutex_unlock(&mu);
}

bool gfxhost__rt_probe_line(const char *line, uint32_t vendor, uint32_t device, uint32_t driver, float *mrays) {
    unsigned v, d, r;
    float m;
    if (!line || sscanf(line, "%x %x %x %f", &v, &d, &r, &m) != 4) return false;
    if (v != vendor || d != device || r != driver || !(m >= 0) || !isfinite(m)) return false;
    *mrays = m;
    return true;
}

// `unit <m>` (> 0), `camera <vs|fs> <slot 0..17> <view off> <proj off> <row|col>`, `gbuffer <words...>`, `light <words...>`
int gfxhost__rt_scene_line(const char *line) {
    char w[6][24];
    int n = sscanf(line, "%23s %23s %23s %23s %23s %23s", w[0], w[1], w[2], w[3], w[4], w[5]);
    if (n < 1) return 0;
    if (!strcmp(w[0], "unit")) return n == 2 && strtof(w[1], NULL) > 0;
    if (!strcmp(w[0], "camera"))
        return n == 6 && (!strcmp(w[1], "vs") || !strcmp(w[1], "fs")) && atoi(w[2]) >= 0 && atoi(w[2]) <= 17 &&
               (!strcmp(w[5], "row") || !strcmp(w[5], "col"));
    if (!strcmp(w[0], "gbuffer") || !strcmp(w[0], "light")) return n >= 2;
    return 0;
}

GFXHOST_SO_EXPORT uint32_t gfxhost_rt_caps(struct GfxhostInstance *inst, GfxhostRtCaps *out) {
    (void)inst;
    if (!out || out->size < sizeof(uint32_t) * 2) return GFXHOST_E_INVALID;
    uint32_t sz = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    pthread_mutex_lock(&mu);
    GfxhostRtCaps c = {.size = sz, .level = caps_level, .mrays = caps_mrays, .active = caps_active,
                       .tiers = caps_level == GFXHOST_RT_NONE ? 0u : GFXHOST_RT_TIER_STRUCT, .mem_mb = gfxhost__rt_mem_mb()};
    pthread_mutex_unlock(&mu);
    memcpy(out, &c, sz);
    return 0;
}

static char scene_text[4096];
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_set_scene(struct GfxhostInstance *inst, const char *text) {
    (void)inst;
    if (!text) return 0;
    uint32_t taken = 0;
    char line[160];
    for (const char *p = text; *p;) {
        size_t l = strcspn(p, "\n");
        if (l >= sizeof line) l = sizeof line - 1;
        memcpy(line, p, l);
        line[l] = 0;
        if (line[0] && line[0] != '#') {
            if (gfxhost__rt_scene_line(line)) taken++;
            else LOG("[rt] scene line not understood: %s\n", line);
        }
        p += strcspn(p, "\n");
        if (*p) p++;
    }
    pthread_mutex_lock(&mu);
    snprintf(scene_text, sizeof scene_text, "%s", text);
    pthread_mutex_unlock(&mu);
    LOG("[rt] scene table: %u lines taken\n", taken);
    return taken;
}

GFXHOST_SO_EXPORT uint32_t gfxhost_rt_set(struct GfxhostInstance *inst, const GfxhostRtParams *p) {
    (void)inst;
    if (!p || p->size < offsetof(GfxhostRtParams, tiers)) return GFXHOST_E_INVALID;
    pthread_mutex_lock(&mu);
    port_enabled = p->enabled != 0;
    if (p->size >= offsetof(GfxhostRtParams, view) + sizeof p->view) port_view = (int)p->view;
    pthread_mutex_unlock(&mu);
    return 0;
}

GFXHOST_SO_EXPORT uint32_t gfxhost_rt_get(struct GfxhostInstance *inst, GfxhostRtParams *out) {
    (void)inst;
    if (!out || out->size < offsetof(GfxhostRtParams, tiers)) return GFXHOST_E_INVALID;
    uint32_t sz = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    GfxhostRtParams p = {.size = sz, .enabled = gfxhost__rt_mode() > 0, .tiers = GFXHOST_RT_TIER_STRUCT,
                         .view = (uint32_t)gfxhost__rt_view()};
    memcpy(out, &p, sz);
    return 0;
}

static int32_t row_get(void *ctx, int32_t id) { (void)ctx, (void)id; return gfxhost__rt_mode() > 0; }
static void row_set(void *ctx, int32_t id, int32_t v) {
    (void)ctx, (void)id;
    pthread_mutex_lock(&mu);
    port_enabled = v != 0;
    pthread_mutex_unlock(&mu);
    LOG("[rt] ray tracing %s (applies on restart)\n", v ? "on" : "off");
}
GFXHOST_SO_EXPORT uint32_t gfxhost_rt_rows(struct GfxhostInstance *inst, GfxhostMenuRow *rows, uint32_t cap) {
    (void)inst;
    pthread_mutex_lock(&mu);
    uint32_t lv = caps_level;
    pthread_mutex_unlock(&mu);
    if (lv == GFXHOST_RT_NONE || lv == GFXHOST_RT_SLOW || !rows || !cap) return 0;
    rows[0] = (GfxhostMenuRow){.size = sizeof *rows, .type = GFXHOST_MENU_TOGGLE, .flags = GFXHOST_MENU_RESTART, .id = 0,
                               .label = "Ray tracing", .get = row_get, .set = row_set};
    return 1;
}

GFXHOST_SO_EXPORT uint32_t gfxhost_rt_stats(struct GfxhostInstance *inst, GfxhostRtStats *out) {
    (void)inst;
    if (!out || out->size < sizeof(uint32_t) * 2) return GFXHOST_E_INVALID;
    uint32_t sz = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    pthread_mutex_lock(&mu);
    GfxhostRtStats s = last_stats;
    pthread_mutex_unlock(&mu);
    s.size = sz;
    memcpy(out, &s, sz);
    return 0;
}
