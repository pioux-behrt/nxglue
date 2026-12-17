// bloc (Remonté à bloc / Wound Up: Mario vs. Donkey Kong 1.0.0) on the nxglue port entry (core/port, CONTRACTS
// core/port, NXGLUE_PORT_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does the rest:
// the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its host table
// and the bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/bloc/src a9eb45a); conformed to the landed shapes 12-08.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; the generated rt_port.h: bases, GAME_* tags)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "bloc.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version (the warps' offsets are this one's)
static const NxrtBuildId port_builds[] = {
    {{0x37, 0xce, 0x68, 0x5a, 0x99, 0xf0, 0xbc, 0x0f}, "1.0.0", 0, GAME_BLOC},   // title 0100B99019412000 v1.0.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); subsdk0 only when lifted
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL | NXRT_MODSPEC_ONLY_IF_LIFTED, 0}, {"sdk", SDK_BASE, 0, 0},
};

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT bloc_port
static const NxgluePort bloc_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port's names: the player's data folder, ini and launchers stay where they are)
    .names = {.env_prefix = "BLOC", .app_name = "bloc-recomp", .exe_label = "Bloc",
              .data_dir_name = "bloc-recomp", .log_name = "BLOC.log", .bundle_id = "io.github.bloc"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100B99019412000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // SDK 15.3: nn::init::Start(thread handle, argument region, init, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // audren:u GetWorkBufferSize: this game's 2 MB (the old port's value; <P>_AUDREN_WORK_BYTES overrides)
    .audren_work_buffer = 0x200000,
    .setup = {.romfs_marker = "Pack"},
    .gamedata = {.romfs_files_min = 3000, .romfs_expected = "Mario vs. Donkey Kong 1.0.0's has 3,159 (1.3 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates.",
                 .romfs_file = bloc_scene_file},
    // the game has no vsync wait of its own (unpaced, its title ran at ~2000 fps and starved the resource loader): the
    // library paces the presents by the game's own interval. The game picks its own render size from its GPU timing
    // counters (1920x1080 -> 1776x1080 -> 1584x1080 -> 1584x896): the library's GPU-timer lever holds it (was the old
    // port's GFXHOST_FAST_GPU_TIME=256 default).
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
            .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER},
    // dev warps / routes (BLOC_WARP / BLOC_ROUTE[_SCENE]): scene ids of the game's own scene files, no table
    .warp = {.backend = &bloc_warp_backend},
    .on_game_tick = bloc_warp_tick,
};
#include "nxglue_port_a64.h"
