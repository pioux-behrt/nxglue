// core/rt bridge: the library's data mods list (nxglue_rt_bridge.h, proposal core-rt/20261206-mods-page). sys-host's
// scan (syshost_mods.h) with the run's facts: the folder <data root>/mods, the profile's title id, main's build id,
// NXMOD_API, and the port's settings prefix and state folder (NxrtModsConfig). Made once, on the first call that
// needs it, after the port opted in with nxrt_bridge_mods_init; the list lives for the process. SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_rt.h"
#include "nxglue_rt_bridge.h"
#include "bridge_internal.h"
#include "syshost_mods.h"
#include "syshost_paths.h"
#include "nxmod.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_on, g_done;
static SyshostMods *g_mods;
static const struct SetdescList *g_page;
static char g_prefix[64], g_dir[1100], g_state[1100];

NxrtErr nxrt_bridge_mods_init(const NxrtModsConfig *c) {
    if (!c || c->size < sizeof(uint32_t)) return NXRT_E_ARG;   // (a shorter struct reads its tail as 0)
    NxrtModsConfig v = {0};
    memcpy(&v, c, c->size < sizeof v ? c->size : sizeof v);
    pthread_mutex_lock(&g_mu);
    NxrtErr r = NXRT_OK;
    if (g_done) r = NXRT_E_STATE;   // (the list is made: its facts cannot change)
    else {
        g_on = 1;
        snprintf(g_prefix, sizeof g_prefix, "%s", v.settings_prefix ? v.settings_prefix : "");
        g_state[0] = 0;
        if (v.state_dir && *v.state_dir) snprintf(g_state, sizeof g_state, "%s/mods-state.ini", v.state_dir);
    }
    pthread_mutex_unlock(&g_mu);
    return r;
}

static void scan_locked(void) {
    g_done = 1;
    const char *root = syshost_paths_data_root();
    if (root && *root) snprintf(g_dir, sizeof g_dir, "%s/" NXRT_MODS_DIR, root);
    else snprintf(g_dir, sizeof g_dir, NXRT_MODS_DIR);
    if (!g_state[0]) {
        if (root && *root) snprintf(g_state, sizeof g_state, "%s/mods-state.ini", root);
        else snprintf(g_state, sizeof g_state, "mods-state.ini");
    }
    char build[17] = "";
    const NxrtBuildId *b = nxrt_build();
    const NxrtModule *mainm = b ? NULL : nxrt_module("main");
    const uint8_t *id = b ? b->id : mainm ? mainm->build_id : NULL;
    for (int k = 0; id && k < 8; k++) snprintf(build + 2 * k, 3, "%02X", id[k]);
    const NxrtGame *p = nxrt_game();
    const char *prefix = g_prefix[0] ? g_prefix : nxrt_bridge__settings_prefix();
    SyshostModsScan s = {.size = sizeof s, .tier = SYSHOST_MODS_PROFILE, .dir = g_dir, .state_file = g_state,
                         .title_id = p ? p->title_id : 0, .build_id_hex = build[0] ? build : NULL, .api = NXMOD_API,
                         .prefix = prefix && *prefix ? prefix : NULL};
    char why[256] = "";
    g_mods = syshost_mods_scan(&s, why, sizeof why);
    if (!g_mods) { fprintf(stderr, "[mods] scan of %s failed: %s: no mods\n", g_dir, why); return; }
    char line[700] = "";
    syshost_mods_describe(g_mods, line, sizeof line);
    fprintf(stderr, "[mods] %s, folder %s\n", line, g_dir);
    for (uint32_t i = 0; i < syshost_mods_count(g_mods); i++) {
        SyshostMod d = {.size = sizeof d};
        if (syshost_mods_get(g_mods, i, &d) || d.status == SYSHOST_MOD_ST_OK || d.status == SYSHOST_MOD_ST_OFF) continue;
        fprintf(stderr, "[mods] %s: %s%s%s\n", d.id, syshost_mods_status_name(d.status), d.why && *d.why ? ": " : "",
                d.why ? d.why : "");
    }
}

SyshostMods *nxrt_bridge_mods(void) {
    pthread_mutex_lock(&g_mu);
    if (g_on && !g_done) scan_locked();
    SyshostMods *m = g_mods;
    pthread_mutex_unlock(&g_mu);
    return m;
}
const char *nxrt_bridge_mods_dir(void) {
    return nxrt_bridge_mods() ? g_dir : NULL;
}
uint32_t nxrt_bridge_mods_layers(void) {
    const SyshostRomfsLayer *l = NULL;
    uint32_t n = 0;
    SyshostMods *m = nxrt_bridge_mods();
    return m && syshost_mods_layers(m, &l, &n) == 0 ? n : 0;
}
const struct SetdescList *nxrt_bridge_mods_page(void) {
    SyshostMods *m = nxrt_bridge_mods();
    if (!m) return NULL;
    pthread_mutex_lock(&g_mu);
    if (!g_page) g_page = syshost_mods_settings(m, g_dir);
    const struct SetdescList *pg = g_page;
    pthread_mutex_unlock(&g_mu);
    return pg;
}
