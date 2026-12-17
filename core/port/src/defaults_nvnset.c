// core/port: gfx-host's knob snapshot for the default host table (GfxhostHost.setting; r2). Its own file: gfx-host's
// util header (stage A, gfxhost_next.h) and its core entry (gfxhost.h, defaults.c) are not included together.
// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "nxglue_debug.h"

#include "config.h"
#include "gfxhost_util.h"
#include "nxglue_hookrows.h"   // nxrt_game_size_bind
#include "port_int.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)
extern atomic_int nxglue_port__cfg_ready;   // (defaults.c: the default settings layer resolved)
#define g_cfg_ready nxglue_port__cfg_ready
static const NxgluePort *dp(void) { return nxglue_port_profile(); }

// gfx-host's knobs (GfxhostHost.setting of the default host table): GFXHOST_<X> over <P>_<X> over the library
// defaults below, the port's knob names from the aggregator. Library defaults for every port on the defaults:
// the game's own dynamic resolution off (owner 11-11, FAST_GPU_TIME 256; the env or ini still win). Then the port's
// own (NXGLUE_PORT_NVN_DEFAULTS, e.g. GFXHOST_POOL_TEXTURES=1 for a game with Tier C programs), same origin. A port
// value (port column 2: GFXHOST_POOL_TEXTURES, GFXHOST_API_MINOR, ...) has no environment name: the snapshot reads it from
// the profile [nvn] or this list only.
#define NVN_DEFAULTS_MAX 32
static GfxhostSetting *g_nvn_set;
static uint32_t g_nvn_count;
static SDL_InitState g_nvn_once;
static void nvn_settings_load(void) {
    static const char *const lib_defs[] = {"GFXHOST_FAST_GPU_TIME=256", NULL};
    static char keys[NVN_DEFAULTS_MAX][64];
    static const char *vals[NVN_DEFAULTS_MAX];
    static GfxhostSetting defs[NVN_DEFAULTS_MAX];
    const NxgluePortLink *link = nxglue_port__link();
    uint32_t bad = 0, nd = nxglue_port_nvn_defaults(lib_defs, link ? link->nvn_defaults : NULL, keys, vals,
                                                    NVN_DEFAULTS_MAX, &bad);
    if (bad) LOG("gfx-host: %s: %u port gfx-host default(s) skipped (not GFXHOST_<X>=<value>, or more than %d)\n",
                 dp()->names.env_prefix, bad, NVN_DEFAULTS_MAX);
    for (uint32_t i = 0; i < nd; i++)
        defs[i] = (GfxhostSetting){sizeof(GfxhostSetting), GFXHOST_SETTING_ORIGIN_PORT, keys[i], vals[i]};
    static const char *names[CFG_MAX_ITEMS];
    uint32_t nn = atomic_load(&g_cfg_ready) ? cfg_env_names(names, CFG_MAX_ITEMS, 1) : 0;
    const GfxhostUtilEnvSpec spec = {
        .size = sizeof spec, .prefix = dp()->names.env_prefix,
        .port_names = names, .port_name_count = nn < CFG_MAX_ITEMS ? nn : CFG_MAX_ITEMS,
        .port_defaults = defs, .port_default_count = nd,
    };
    if (gfxhost_util_settings_from_env_spec(&spec, &g_nvn_set, &g_nvn_count) != GFXHOST_OK) {
        char why[256];
        gfxhost_last_error(NULL, why, sizeof why);
        LOG("gfx-host: %s settings: %s (every setting unset)\n", dp()->names.env_prefix, why);
        g_nvn_set = NULL, g_nvn_count = 0;
    }
}
const char *nxglue_port_nvn_setting(const char *name) {
    if (!name) return NULL;
    const char *pre = dp()->names.env_prefix;
    size_t pl = strlen(pre);
    if (!strncmp(name, pre, pl) && name[pl] == '_') return nxglue_port_env(name + pl + 1);
    if (strncmp(name, "GFXHOST_", 8) != 0 && !(strncmp(name, "NXGLUE_", 7) == 0 && gfxhost_util_setting_find(name)))
        return nxglue_getenv(name);   // (gfx-host's rows, GFXHOST_<X> and NXGLUE_<X>: the settings snapshot below)
    if (SDL_ShouldInit(&g_nvn_once)) { nvn_settings_load(); SDL_SetInitialized(&g_nvn_once, true); }
    for (uint32_t i = 0; i < g_nvn_count; i++)
        if (!strcmp(g_nvn_set[i].key, name)) return g_nvn_set[i].value;
    return NULL;
}


// the port profile file for gfx-host's reader (libgfxhost_util.a; port.c's hand-in, CONTRACTS section 3 step 0): GFXHOST_OK or
// the library's result
int nxglue_port__gfx_profile_use(const char *path) { return (int)gfxhost_util_profile_use(path); }

// The hook rows' game size kinds (core/rt CONTRACTS 16.1) get gfx-host's Resolution pick (port.c, kernel ready, before
// NxgluePortLink.hooks_install; core/rt does not link gfx-host)
void nxglue_port__game_size_bind(void) { nxrt_game_size_bind(gfxhost_game_size_pick, gfxhost_game_size_gen); }
