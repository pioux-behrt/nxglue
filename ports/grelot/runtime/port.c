// grelot (Attacher le grelot / Fur Ball: Super Mario 3D World + Bowser's Fury 1.2.0) on the nxglue port entry
// (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The
// library does the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup,
// core/rt with its host table and the bridges, the window loop, the reboot request and the quit order. main() is
// nxglue_port_a64.h's. Rebuilt estoc-shaped 12-07 (owner) from the old port (~/grelot/src 8bb9fde); conformed 12-09
// to the landed library shapes (port-skeleton, port-table, game-hooks, catchup, game-values, sdk-rows, camera).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the generated rt_port.h)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "furball.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = rt_port.h's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x89, 0x16, 0x87, 0xf0, 0x16, 0xa1, 0x8f, 0x17}, "1.2.0", 0, GAME_FURBALL},   // title 010028600EBDA000 v1.2.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); this game has no subsdk0
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};

static void port_on_boot(int stage) {
    if (stage != NXRT_BOOT_KERNEL_READY) return;
    { const NxrtBuildId *b = nxrt_build(); if (!b || b->tag != GAME_FURBALL) return; }
    furball_loop_boot();   // (the catch-up's loop sites; the tick is runtime/hooks.tsv's catchup_tick row)
}

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT furball_port
static const NxgluePort furball_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "FURBALL", .app_name = "Fur Ball", .exe_label = "furball",
              .data_dir_name = "furball-recomp", .log_name = "furball.log", .bundle_id = "io.github.furball"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x010028600EBDA000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // sys-host library services: acc, am, time, pctl, aoc, caps, nim, btm, fs, hid, set (nfp: the library answers "no
    // reader" unless the player turns the amiibo reader on)
    .services = "acc,am,fs,hid,set,time,pctl,aoc,caps,nim,btm",
    // audren:u GetWorkBufferSize: the game's audio heaps are small (2 MB taken: its sound archive load ran out, sead aborts)
    .audren_work_buffer = 0x10000,
    .mods_note = "Mods are on. If this started with a new mod, move it out of the mods folder: mods made for a later "
                 "version of the game (1.3.0) can crash 1.2.0.",
    .setup = {.romfs_marker = "StageData"},
    .gamedata = {.romfs_files_min = 3500, .romfs_expected = "version 1.2.0's has 3,778 (2.9 GB)",
                 .romfs_extract = "Extract the base game with its 1.2.0 update applied over it."},
    .hooks = {.on_boot = port_on_boot},
    // the game steps its world once per present at a fixed 1/60 s (census class FIXED, VERIFIED): the library paces the
    // presents (the catch-up driver adds GFXHOST_FR_CATCHUP); the game's own dynamic resolution runs on its GPU timing
    // counters only: the library's GPU-timer lever holds it
    .gfx = {.timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES, .fps_max = 60,
            .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER},
    .catchup = {.active = furball_cu_active, .before_extra = furball_cu_before_extra},
    // dev warp points (FURBALL_WARP / _ROUTE): runtime/furball_warp.c; a warp run: the player's input drives nothing
    .warp = {.backend = &furball_warp_backend},
    // the values table is runtime/values.tsv (field of view, Wii U movement, 360-degree stick; the skeleton links it,
    // .values stays NULL)
};
#include "nxglue_port_a64.h"
