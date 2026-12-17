// runtime/route.c: mission warps and test routes on the sys-host warp front end (syshost_warp.h, declared in
// NxgluePort.warp). Backend "boot-jetons": the game's own developer boot, no input, no save file, no game code changed. At
// boot the game reads a settings file of its own, ini/dist.ini, from its RomFS (the retail RomFS has none); its keys
// become the game's "user" settings. With "Skip Frontend" set, the game's flow script leaves out the title and its menus
// and starts gameplay in the level "Skip Frontend Level", mission "Skip Frontend Mission" (the game's own mission setup
// reads both). With SCARED_WARP=<M>-<n> armed (e.g. A-3: mansion A, mission 3), jetons_warp_files hands that file to the
// library (NxgluePortWarp.files: the top RomFS layer for this run only), so the game boots straight into the mission. One
// point per run (the boot is the only entry; @frame is ignored). Lines:
//   [scene] start: <M>-<n> at frame <f>     the first read of a mission zone (always)
//   [warp] requested: ... romfs ini/dist.ini ...   (at boot, kernel ready)
//   [warp] scene changed: ... ok / [route] arrived ...   (the library, when the mission's zone is read)
//   [warp] arrived <M>-<n> controllable frame=<f>   (the library, from runtime/jetons_warp.c's probe on the game tick)
// Cold path (one prefix compare per RomFS file the game opens, the library's romfs_file observer). Dev tool: use a
// scratch save (the game may save the mission as played).
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_port.h"
#include "hle.h"
#include "syshost_warp.h"
#include "gfxhost_camera.h"   // (gfxhost_present_count)

#define LEVELS "art/Levels/Mansion"

void jetons_warp_arm(char mansion, int mission);   // (runtime/jetons_warp.c: the arrival probe's target)
static char g_last[16];                             // the last mission zone read (a zone is read again during its mission)

static bool mission(const char *spec, char *m, int *n) {  // "<M>-<n>": mansion A-E, mission 1-99
    char tail;
    return sscanf(spec, "%c-%d%c", m, n, &tail) == 2 && *m >= 'A' && *m <= 'E' && *n >= 1 && *n <= 99;
}
static bool parse(const char *spec, SyshostWarpPoint *out) {
    char m;
    int n;
    if (!mission(spec, &m, &n)) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%c-%d", m, n);
    snprintf(out->kind, sizeof out->kind, "mission");
    snprintf(out->name, sizeof out->name, "%c-%d", m, n);
    snprintf(out->key, sizeof out->key, LEVELS "%c/Mission%02dZone", m, n);
    out->a = m - 'A' + 1, out->b = n;
    return true;
}
static bool install(void) { return true; }  // (no game hook: the warp is a boot file; the library reports the reads)
const SyshostWarpBackend jetons_backend = {.name = "boot-jetons", .install = install, .parse = parse, .builds = (const uint8_t[][8]){{0xa7, 0x1e, 0xc0, 0xb9, 0xff, 0x4f, 0x54, 0xcb}}, .nbuilds = 1};  // (the build the offsets were written for = port.c port_builds)

// NxgluePortWarp.files: the point due at boot -> the game's developer boot file
uint32_t jetons_warp_files(const SyshostWarpPoint *p, NxgluePortWarpFile *out, uint32_t cap) {
    static char ini[160];
    if (!p || !cap) return 0;
    if (p->a < 1 || p->a > 5 || p->b < 1) { syshost_warp_failed(p, "not a mission (<mansion A-E>-<mission>)"); return 0; }
    char m = (char)('A' + p->a - 1);
    int n = snprintf(ini, sizeof ini, "Skip Frontend=1\nSkip Frontend Level=Mansion%c\nSkip Frontend Mission=%d\n", m, p->b);
    out[0] = (NxgluePortWarpFile){.path = "ini/dist.ini", .data = ini, .size = (uint64_t)n};
    char how[128];
    snprintf(how, sizeof how, "romfs ini/dist.ini (the game's skip-frontend boot: Mansion%c mission %d)", m, p->b);
    syshost_warp_requested(p, how);
    jetons_warp_arm(m, p->b);
    return 1;
}

void jetons_route_note_file(const char *path) {  // (NxgluePortGamedata.romfs_file: each RomFS file the game opens)
    if (!path || strncmp(path, LEVELS, sizeof LEVELS - 1)) return;
    char m, tail[16];
    int n;
    // art/Levels/Mansion<M>/Mission<NN>Zone/bundle.data (Mission00Zone is every mission's shared zone: not a start)
    if (sscanf(path + sizeof LEVELS - 1, "%c/Mission%dZone/bundle.%15s", &m, &n, tail) != 3 || strcmp(tail, "data") ||
        m < 'A' || m > 'E' || n < 1 || n > 99)
        return;
    char scene[16];
    snprintf(scene, sizeof scene, "%c-%d", m, n);
    if (!strcmp(scene, g_last)) return;
    snprintf(g_last, sizeof g_last, "%s", scene);
    LOG("[scene] start: %s at frame %llu\n", scene, (unsigned long long)gfxhost_present_count());
    if (syshost_warp_active()) syshost_warp_scene_started(scene);
}
