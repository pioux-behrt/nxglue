// froid (Coup de Froid / Banana Split: title 0100C1F0051B6000 1.0.2) on the nxglue port entry (core/port, CONTRACTS
// core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does the rest:
// the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its host table
// and the bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's. Rebuilt
// estoc-shaped 12-07 (owner) from the old port (~/froid/src main bca5f66).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; rt.h brings the generated rt_port.h)
#include "gfxhost_drs.h"
#include "gfxhost_entry.h"
#include "banana.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = rt_port.h's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xf4, 0x8b, 0xd4, 0x0d, 0x89, 0xb5, 0x29, 0xc1}, "1.0.2", 0, GAME_BANANA},   // title 0100C1F0051B6000 v1.0.2
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile)
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};

static void port_on_boot(int stage) {
    if (stage != NXRT_BOOT_KERNEL_READY) return;
    if (!nxrt_build() || nxrt_build()->tag != GAME_BANANA) return;
    banana_streamfile_boot();
    banana_warp_boot();
}

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT banana_port
static const NxgluePort banana_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "BANANA", .app_name = "Banana Split", .exe_label = "banana",
              .data_dir_name = "banana-recomp", .log_name = "banana.log", .bundle_id = "io.github.banana"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100C1F0051B6000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // sys-host library services: the old port's list (nfp: the library answers "no reader" with it off)
    .services = "acc,am,fs,hid,set,time,pctl,aoc,caps,nim",
    // audren:u GetWorkBufferSize: the game's audio heaps are small (with 2 MB taken, SoundData/SeData.bfsar ran out and
    // sead's OOM callback aborted); the buffer is never touched
    .audren_work_buffer = 0x10000,
    .setup = {.romfs_marker = "MiscData.pak"},
    .gamedata = {.romfs_files_min = 80, .romfs_expected = "the 1.0.2 game's has 83 (6.7 GB)",
                 .romfs_extract = "Extract the base game with the 1.0.2 update applied."},
    .hooks = {.on_boot = port_on_boot},
    // the game ticks at a fixed 1/60 s per update: the library paces the presents (fps_target), native at most; catch-up
    // (GFXHOST_FR_CATCHUP) is added by the library driver. The game picks its own render size from its GPU timing
    // counters only (1920x1080 -> 1584x896): the GPU-timer lever holds it while game DRS is off (old FAST_GPU_TIME=256).
    .gfx = {.timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES, .fps_max = 60,
            .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER},
    .catchup = {.game_clock = banana_game_clock},   // (the tick: runtime/hooks.tsv catchup_tick row)
    .warp = {.backend = &banana_warp_backend},   // dev warps (runtime/banana_warp.c), 1.0.2 only
};
#include "nxglue_port_a64.h"
