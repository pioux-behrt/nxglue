// appetit (L'appetit vient en mangeant / Big Appetite: Kirby and the Forgotten Land base v0) on the nxglue port entry
// (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The
// library does the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt
// with its host table and the bridges, the window loop, the reboot request and the quit order. main() is
// nxglue_port_a64.h's. Rebuilt estoc-shaped 12-07 (owner) from the old port (~/appetit/src 740365f).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; the GAME_* tags and module bases come from the skeleton)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the skeleton's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xd9, 0xba, 0x7d, 0xb7, 0x2f, 0xfa, 0xfe, 0xcd}, "1.0.0", 0, GAME_APPETIT},   // title 01004D300C5AE000 base v0 (SDK 11.4.0)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile). subsdk0 (nn::movie) is
// not lifted: its imports go to the library movie HLE.
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT appetit_port
static const NxgluePort appetit_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port's names: the player's data folder, ini and log stay where they are)
    .names = {.env_prefix = "APPETIT", .app_name = "Big Appetite", .exe_label = "Big Appetite",
              .data_dir_name = "appetit-recomp", .log_name = "appetit.log", .bundle_id = "org.example.appetit"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01004D300C5AE000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // nn::init::Start (SDK 11.4.0, as the old port)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    .setup = {.romfs_marker = "shader"},
    .gamedata = {.romfs_files_min = 9000, .romfs_expected = "Kirby and the Forgotten Land 1.0.0's has 9,373 (5.8 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates."},
    // the game picks its own render size from its GPU timing counters (appetit M2 r19: 1728x972 / 1632x918): the
    // library's GPU-timer lever holds it (was the old port's [nvn] FAST_GPU_TIME = 256 profile value)
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN, .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER},
};
#include "nxglue_port_a64.h"
