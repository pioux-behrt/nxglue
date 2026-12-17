// core/port: the library services for a port (sys-host's syshost_services.h, CONTRACTS core/port 2.2): the entry hands
// sys-host the port's facts (title id, version, the game's RomFS through core/rt's bridge with the mods, the quit
// sequence, input-host's vibration router) once the bridge runs. sys-host decides on / off (NXGLUE_DEBUG_TEST=services: auto =
// on for a port with no service copies of its own). The guest-side half, the SDK functions that need the guest CPU
// (nn::vi, nn::pl, nn::hid, ...), is the instantiation header's (nxglue_port_a64_sdk.h). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "port_int.h"
#include "syshost_services.h"
#include "syshost_romfs.h"
#include "nx_sdk_row.h"
#include "nxglue_rt_bridge.h"
#include "guest/inputhost_sdk.h"
#include "nxglue.h"               // nxglue_quit

static char g_game[1200];
static int g_on;

static struct SyshostRomfs *svc_romfs(void *ctx, char *why, size_t n) {
    (void)ctx;
    char note[512] = "";
    const NxgluePort *p = nxglue_port_profile();
    // NxgluePort.warp.files: this boot's generated files of the armed warp as the top layer (NULL: none)
    struct SyshostRomfs *r = nxrt_bridge_gamedata_open_top(g_game, p ? p->names.env_prefix : NULL, nxglue_port__warp_romfs(),
                                                           "warp", 0, note, sizeof note, why, n);
    if (note[0]) fprintf(stderr, "[fs] %s\n", note);
    return r;
}
static void svc_quit(void *ctx, const char *why) { (void)ctx; nxglue_quit(why); }
static void (*g_romfs_file)(const char *path);
static void svc_romfs_file(void *ctx, const char *path) { (void)ctx; if (g_romfs_file) g_romfs_file(path); }
static void svc_vibration(void *ctx, uint32_t handle, float lo, float hi) {
    (void)ctx;
    inputhost_guest_vibration(nxglue_port_inputhost(), handle, lo, hi);
}

void nxglue_port__services_setup(const NxgluePort *p, const NxgluePortLink *link, const char *game_root) {
    snprintf(g_game, sizeof g_game, "%s", game_root ? game_root : "");
    uint32_t own = link->size >= offsetof(NxgluePortLink, port_services) + sizeof link->port_services ? link->port_services : 1u;
    SyshostServicesConfig c = {
        .size = sizeof c, .port_services = own, .title_id = p->rt.title_id,
        .display_version = p->rt.nbuilds && p->rt.builds ? p->rt.builds[0].version : NULL,
        .romfs_open = svc_romfs, .quit = svc_quit, .vibration = svc_vibration,
    };
    if (NXGLUE_PORT_HAS(p, gamedata)) {   // (appended field: the game-data check and file observer, sys-host v4)
        c.romfs_files_min = p->gamedata.romfs_files_min;
        c.romfs_expected = p->gamedata.romfs_expected, c.romfs_extract = p->gamedata.romfs_extract;
        c.app_name = p->names.app_name;
        g_romfs_file = p->gamedata.romfs_file;
        if (g_romfs_file) c.romfs_file = svc_romfs_file;
    }
    int r = syshost_services_setup(nxrt_bridge_hos(), &c);
    g_on = r > 0;
}

// the setup chose the game folder after rt_start (--dump from the game list, the setup page): the RomFS opens there,
// not in the data root's default folder (12-10 Hat Trick from the list: "can't read extracted/romfs", abort at start)
void nxglue_port__services_game_root(const char *game_root) { snprintf(g_game, sizeof g_game, "%s", game_root ? game_root : ""); }
const char *nxglue_port__services_root(void) { return g_game; }

int nxglue_port_lib_services(void) { return g_on; }
struct SyshostInstance *nxglue_port_hos(void) { return nxrt_bridge_hos(); }
void nxglue_port_sdk_env(struct NxSdkEnv *out, void *lib) {
    const SyshostHost *h = nxrt_bridge_sys_host();
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->ctx = h ? h->ctx : NULL, out->g2h = h ? h->g2h : NULL, out->os_write = h ? h->os_write : NULL;
    out->lib = lib;
}
