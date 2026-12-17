// The library's data mods list (bridge/mods.c, core-rt/20261206-mods-page) against a fake sys-host scan: off until
// the port opts in, one scan with the run's facts (folder, state file, prefix, NXMOD_API, the profile tier), the
// Mods page built once over that folder, the layer count, the facts frozen once the list is made.
// SPDX-License-Identifier: MIT
#include "th.h"
#include "nxglue_rt.h"
#include "nxglue_rt_bridge.h"
#include "bridge_internal.h"
#include "syshost_mods.h"
#include "syshost_paths.h"
#include "nxmod.h"

// ---- fakes: sys-host's paths, scan, page, layers; the hos bridge's prefix
static int f_scans, f_pages, f_fail, f_layers = 2;
static SyshostModsScan f_last;
static char f_dir[1100], f_state[1100], f_prefix[64], f_page_dir[1100];
static int f_list_obj, f_page_obj;
const char *syshost_paths_data_root(void) { return "/data/root"; }
const char *nxrt_bridge__settings_prefix(void) { return "BRIDGE"; }
SyshostMods *syshost_mods_scan(const SyshostModsScan *s, char *why, size_t why_size) {
    f_scans++;
    f_last = *s;
    snprintf(f_dir, sizeof f_dir, "%s", s->dir ? s->dir : "");
    snprintf(f_state, sizeof f_state, "%s", s->state_file ? s->state_file : "");
    snprintf(f_prefix, sizeof f_prefix, "%s", s->prefix ? s->prefix : "(null)");
    if (f_fail) { snprintf(why, why_size, "fake failure"); return NULL; }
    return (SyshostMods *)&f_list_obj;
}
void syshost_mods_describe(const SyshostMods *m, char *buf, size_t n) { (void)m; snprintf(buf, n, "2 mods, 2 on"); }
uint32_t syshost_mods_count(const SyshostMods *m) { (void)m; return 0; }
int syshost_mods_get(const SyshostMods *m, uint32_t i, SyshostMod *out) { (void)m, (void)i, (void)out; return -1; }
const char *syshost_mods_status_name(uint32_t status) { (void)status; return "?"; }
int syshost_mods_layers(const SyshostMods *m, const SyshostRomfsLayer **layers, uint32_t *n) {
    (void)m;
    *layers = NULL, *n = (uint32_t)f_layers;
    return 0;
}
const struct SetdescList *syshost_mods_settings(SyshostMods *m, const char *folder) {
    CHECK(m == (SyshostMods *)&f_list_obj);
    f_pages++;
    snprintf(f_page_dir, sizeof f_page_dir, "%s", folder ? folder : "");
    return (const struct SetdescList *)&f_page_obj;
}

static void t_off_without_init(void) {
    CHECK(nxrt_bridge_mods() == NULL);
    CHECK(nxrt_bridge_mods_page() == NULL);
    CHECK(nxrt_bridge_mods_layers() == 0);
    CHECK(nxrt_bridge_mods_dir() == NULL);
    CHECK(f_scans == 0);
}
static void t_scan_facts(void) {
    NxrtModsConfig c = {.size = sizeof c, .settings_prefix = "EXAMPLE", .state_dir = "/cfg"};
    CHECK(nxrt_bridge_mods_init(&c) == NXRT_OK);
    CHECK(f_scans == 0);   // (lazy: the scan waits for the first use)
    CHECK(nxrt_bridge_mods() == (SyshostMods *)&f_list_obj);
    CHECK(nxrt_bridge_mods() == (SyshostMods *)&f_list_obj);
    CHECK(f_scans == 1);
    CHECK(!strcmp(f_dir, "/data/root/" NXRT_MODS_DIR));
    CHECK(!strcmp(f_state, "/cfg/mods-state.ini"));
    CHECK(!strcmp(f_prefix, "EXAMPLE"));
    CHECK(f_last.size == sizeof(SyshostModsScan) && f_last.api == NXMOD_API && f_last.tier == SYSHOST_MODS_PROFILE);
    CHECK(!strcmp(nxrt_bridge_mods_dir(), "/data/root/" NXRT_MODS_DIR));
    CHECK(nxrt_bridge_mods_layers() == 2);
    CHECK(nxrt_bridge_mods_init(&c) == NXRT_E_STATE);   // (facts frozen once made)
}
static void t_defaults(void) {
    NxrtModsConfig c = {.size = sizeof c};
    CHECK(nxrt_bridge_mods_init(&c) == NXRT_OK);
    CHECK(nxrt_bridge_mods() != NULL);
    CHECK(!strcmp(f_state, "/data/root/mods-state.ini"));
    CHECK(!strcmp(f_prefix, "BRIDGE"));
    CHECK(nxrt_bridge_mods_init(NULL) == NXRT_E_ARG);
}
static void t_page_once(void) {
    NxrtModsConfig c = {.size = sizeof c, .settings_prefix = "P"};
    CHECK(nxrt_bridge_mods_init(&c) == NXRT_OK);
    CHECK(nxrt_bridge_mods_page() == (const struct SetdescList *)&f_page_obj);
    CHECK(nxrt_bridge_mods_page() == (const struct SetdescList *)&f_page_obj);
    CHECK(f_pages == 1 && f_scans == 1);
    CHECK(!strcmp(f_page_dir, "/data/root/" NXRT_MODS_DIR));
}
static void t_scan_fails(void) {
    f_fail = 1;
    NxrtModsConfig c = {.size = sizeof c};
    CHECK(nxrt_bridge_mods_init(&c) == NXRT_OK);
    CHECK(nxrt_bridge_mods() == NULL);
    CHECK(nxrt_bridge_mods() == NULL);
    CHECK(f_scans == 1);   // (one try: a failed scan is not repeated every frame)
    CHECK(nxrt_bridge_mods_page() == NULL && f_pages == 0);
    CHECK(nxrt_bridge_mods_layers() == 0);
}

static const th_case cases[] = {
    TH_CASE(t_off_without_init, "core/rt CONTRACTS 12.1 opt-in"),
    TH_CASE(t_scan_facts, "core/rt CONTRACTS 12.1 scan facts"),
    TH_CASE(t_defaults, "core/rt CONTRACTS 12.1 defaults"),
    TH_CASE(t_page_once, "core/rt CONTRACTS 12.1 Mods page"),
    TH_CASE(t_scan_fails, "core/rt CONTRACTS 12.1 failed scan"),
};
TH_MAIN(cases)
