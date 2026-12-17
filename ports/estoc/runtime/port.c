// estoc on the nxglue port entry (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES, and
// nothing else. The library does the rest: the arguments, the platform layer, the settings order, the first-launch
// setup, core/rt with its host table and the bridges, the boot / window loop / teardown cycle, the reboot request and
// the quit order. main() is nxglue_port_a64.h's. On the port skeleton (mk/nxglue-port.mk, 12-08): the GAME_* tags,
// module bases and game-code-library names come from the library's make fragment. A port adds a hook only for
// game-unique behaviour; anything generic it needs is a library proposal, never a copy from another port.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; the GAME_* tags and module bases come from the skeleton)
#include "gfxhost_entry.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the skeleton's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xd8, 0x24, 0xd4, 0xb1, 0xbb, 0xd4, 0x5d, 0x03}, "1.0.0", 0, GAME_MAIN},   // Skyward Sword HD 1.0.0 (owner E1 12-01: 1.0.1 row when that dump exists)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile)
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT estoc_port
static const NxgluePort estoc_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "ESTOC", .app_name = "Cut and Thrust", .exe_label = "Cut and Thrust",
              .data_dir_name = "estoc-recomp", .log_name = "estoc.log", .bundle_id = "org.example.estoc"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01002DA013484000ull,         // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // nn::init::Start (SDK 20); a 4-argument title: 4
        .flags = NXRT_F_CORE_GATES,
        // the game code library `make` builds from generated/ (next to the app; its .id file must equal GAMELIB_ID)
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN},
};
#include "nxglue_port_a64.h"
