// merveilles (Faire des Merveilles / Flower Power: Super Mario Bros. Wonder 1.2.1) on the nxglue port entry (core/port,
// CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does
// the rest: the arguments, the platform layer, the settings layer and menu (Aspect, the game's own dynamic resolution,
// movie audio, audio, controls, language, button prompts), the first-launch setup, core/rt with its host table and the
// bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/merveilles/src c899601); conformed 12-09 to the landed library
// shapes (port-skeleton, port-table, game-hooks).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the generated rt_port.h)
#include "gfxhost_entry.h"
#include "flower.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = rt_port.h's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xff, 0x77, 0x3e, 0x90, 0x97, 0x2d, 0x54, 0x4e}, "1.2.1", 0, GAME_WONDER},   // title 010015100B514000 v1.2.1
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); subsdk0 only when lifted
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL | NXRT_MODSPEC_ONLY_IF_LIFTED, 0}, {"sdk", SDK_BASE, 0, 0},
};

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT flower_port
static const NxgluePort flower_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "FLOWER", .app_name = "Flower Power", .exe_label = "flower",
              .data_dir_name = "flower-recomp", .log_name = "flower.log", .bundle_id = "io.github.flower"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x010015100B514000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // SDK 16: nn::init::Start(thread handle, argument region, mark, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // audren:u GetWorkBufferSize: the game's audio heaps are small (2 MB starved SeData.bfsar's load); never touched
    .audren_work_buffer = 0x10000,
    .mods_note = "Mods are on. If this started with a new mod, move it out of the mods folder: mods made for a later "
                 "version of the game can crash this one.",
    .setup = {.romfs_marker = "BancMapUnit"},
    .gamedata = {.romfs_files_min = 18000, .romfs_expected = "Super Mario Bros. Wonder 1.2.1's has 19,034 (5.2 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates."},
    // a fixed-step game with no vsync wait of its own (unpaced it starves its loader): native only, the library paces
    // (Wonder asks for interval 2 for a few frames while loading); the game's own scale is pinned by the lever's apply
    .gfx = {.timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES},
    .on_game_tick = flower_warp_tick,
    // dev warps (FLOWER_WARP / _ROUTE): runtime/flower_warp.c
    .warp = {.backend = &flower_warp_backend},
};
#include "nxglue_port_a64.h"
