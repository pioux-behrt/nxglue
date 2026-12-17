// reves (Ivre de rêves / Sleeper Hit: The Legend of Zelda: Link's Awakening 1.0.0) on the nxglue port entry (core/port,
// CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does
// the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its
// host table and the bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/reves/src 7a74c4e); on the port table (.gfx, .warp,
// .on_game_tick) and the port skeleton 12-08.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the generated rt_port.h)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "reves.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = GAME_* (the Makefile's
// NXGLUE_PORT_GAME). 1.0.1 / 1.1.0 (build id 909e904af78ac1b8) come once dumped and checked (data keyed by the id).
static const NxrtBuildId port_builds[] = {
    {{0xae, 0x16, 0xf7, 0x1e, 0x00, 0x2a, 0xf8, 0xcb}, "1.0.0", 0, GAME_REVES},   // title 01006BB00C6F0000 v1.0.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); this game has no subsdk0
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT reves_port
static const NxgluePort reves_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port's names: the player's data folder, ini and launchers stay where they are)
    .names = {.env_prefix = "REVES", .app_name = "reves", .exe_label = "Reves",
              .data_dir_name = "reves", .log_name = "Reves.log", .bundle_id = "io.github.reves"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01006BB00C6F0000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // sys-host library services: the auto families (nn::nfp at boot is the library's "no reader" answer)
    .services = "acc,am,time,pctl,aoc,caps,nim,fs,hid,set",
    // audren:u GetWorkBufferSize: this game's 64 KB (the old port's default; <P>_AUDREN_WORK_BYTES overrides)
    .audren_work_buffer = 0x10000,
    .setup = {.romfs_marker = "region_common"},
    .gamedata = {.romfs_files_min = 3800, .romfs_expected = "Link's Awakening 1.0.0's has 3,836 (6.2 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates."},
    .gfx = {
        // frame rate (PORT-BASELINE 19): not yet classified by a frame-count differential, so native only: the library paces, the fps row is locked
        .timing_class = GFXHOST_TIMING_UNKNOWN, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
        // the game's own dynamic resolution runs on its GPU timing counters only: the library's GPU-timer lever holds
        // it (was the old port's GFXHOST_FAST_GPU_TIME=256 default under the game-DRS row)
        .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER,
        // Scene / UI split S3: the game composites its scene at the game size, then ONE single-texture full-screen
        // draw resamples it into its 1920x1080 frame, where the HUD is drawn: that draw is the library's one upscale
        .pass_rules = "game_up\tGame's own upscale\tsig:rt=1920x1080,fmt=0x3f,tex=1,full,quad,blend=off\tup\toff\n",
    },
    // dev warps (REVES_WARP / REVES_ROUTE): the level-jump backend, runtime/reves_warp.c
    .warp = {.backend = &reves_warp_backend},
    .on_game_tick = reves_warp_tick,
};
#include "nxglue_port_a64.h"
