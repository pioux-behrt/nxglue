// catch on the nxglue port entry (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES, and
// nothing else. The library does the rest: the arguments, the platform layer, the settings order, the first-launch
// setup, core/rt with its host table and the bridges, the boot / window loop / teardown cycle, the reboot request and
// the quit order. main() is nxglue_port_a64.h's. A port adds a hook only where a TODO below names the library
// proposal that makes it unnecessary; it never copies code from another port to fill one.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the skeleton's rt_port.h)
#include "gfxhost_entry.h"
#include "syshost_warp.h"
// ---- the level select: runtime/catch_warp.c + warps.tsv (the game's own map change to a zone, the control probe on the tick);
// the Cheats rows: values.tsv (anchor.status: catch_values_anchor, the player's status object)
extern const SyshostWarpBackend catch_warp_backend;
void catch_warp_tick(void *cpu, uint64_t frame);
void catch_warp_romfs(const char *path);
uint64_t catch_values_anchor(void *ctx, const char *name);

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the generated GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x0a, 0x3f, 0x0d, 0x21, 0xe6, 0x7d, 0xad, 0x80}, "1.0.0", 0, GAME_MAIN},   // Let's Go, Eevee! 1.0.0 (M1); 1.0.2 row at M2 (owner 11-30)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile)
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};


#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT catch_port
static const NxgluePort catch_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "CATCH", .app_name = "Catch Phrase", .exe_label = "Catch Phrase",
              .data_dir_name = "catch-recomp", .log_name = "catch.log", .bundle_id = "org.example.catch"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100187003A36000ull,         // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // nn::init::Start (SDK 20); a 4-argument title: 4
        .flags = NXRT_F_CORE_GATES,
        // the game code library `make` builds from generated/ (next to the app; its .id file must equal GAMELIB_ID)
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // frame-rate class not established yet (README: PORT-BASELINE status): native only, the Frame rate row stays locked.
    // Game DRS: N/A (12-14 x86 run with real GPU time: the scene size never changes in play; README), no lever.
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN},
    .warp = {.backend = &catch_warp_backend},
    .on_game_tick = catch_warp_tick,
    .gamedata = {.romfs_file = catch_warp_romfs},   // (the warp's field probe)
    .values = {.anchor = catch_values_anchor},       // (the table: runtime/values.tsv, filled in by the entry)
};
#include "nxglue_port_a64.h"
