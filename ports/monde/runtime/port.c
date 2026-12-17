// monde on the nxglue port entry (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES, and
// nothing else. The library does the rest: the arguments, the platform layer, the settings order, the first-launch
// setup, core/rt with its host table and the bridges, the boot / window loop / teardown cycle, the reboot request and
// the quit order. main() is nxglue_port_a64.h's. A port adds a hook only where a TODO below names the library
// proposal that makes it unnecessary; it never copies code from another port to fill one.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the skeleton's rt_port.h)
#include "gfxhost_entry.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the generated GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xcd, 0x57, 0xb2, 0x3f, 0xa4, 0xbb, 0xad, 0x65}, "1.9.0", 0, GAME_MAIN},   // Breath of the Wild 1.9.0 (owner 12-01: 1.9.0 only)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile)
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};

#include "syshost_warp.h"
// ---- the bench warp: runtime/mo_warp.c (MONDE_WARP=shrine: the new game from an empty save, the arrival probe on the tick)
extern const SyshostWarpBackend mo_warp_backend;
void mo_warp_tick(void *cpu, uint64_t frame);
// TODO(proposal: sys-host H5 paths, gamedata sources H8, sys-host/20261122-gamedata-source.md): the data root, the
// game folder lookup and the setup's game-data step move into the library; until they land the entry asks the port
// link for rt_paths_init / rt_data_root / rt_resource, which this template does NOT define (a port gets them from
// the library, not from a copied paths.c).

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT monde_port
static const NxgluePort monde_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "MONDE", .app_name = "Wanderlust", .exe_label = "Wanderlust",
              .data_dir_name = "monde-recomp", .log_name = "monde.log", .bundle_id = "org.example.monde"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01007EF00011E000ull,         // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // nn::init::Start (SDK 20); a 4-argument title: 4
        .flags = NXRT_F_CORE_GATES,
        // the game code library `make` builds from generated/ (next to the app; its .id file must equal GAMELIB_ID)
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // frame rate (PORT-BASELINE 19): not yet classified by a frame-count differential, so native only: the library paces, the fps row is locked
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES},
    .warp = {.backend = &mo_warp_backend},
    .on_game_tick = mo_warp_tick,
};
#include "nxglue_port_a64.h"
