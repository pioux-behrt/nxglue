// ombres (Ombres chinoises / Shadow Play: The Legend of Zelda: Echoes of Wisdom 1.1.0) on the nxglue port entry
// (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The
// library does the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt
// with its host table and the bridges, the window loop, the frame rate, game DRS lever and post-pass rules (.gfx), the
// warp front end (.warp), the option rows (.values), the reboot request and the quit order. main() is
// nxglue_port_a64.h's. Rebuilt estoc-shaped 12-07 (owner) from the old port (~/ombres/src 3a9e2cd); conformed to the
// landed shapes 12-08.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "syshost_warp.h"
#include "ombres.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the generated GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x9f, 0x22, 0x1e, 0x1a, 0xfa, 0x65, 0xba, 0x54}, "1.1.0", 0, GAME_OMBRES},   // title 01008CF01BAAC000 v1.1.0 (SDK 20.5.1)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile). subsdk0 (glslc, 18 MB) and
// subsdk1 (nn::movie) are not lifted: main's glslc imports are the library's rows, movie the library movie HLE.
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};

// Scene / UI split S3: the game composites its scene at the game size, then ONE single-texture full-screen draw
// resamples it into its 1920x1080 frame, where the HUD is drawn: that draw is the library's one upscale ("up").
// Ambient occlusion: the pass that multiplies the scene by the AO buffer passes the scene on (class ssao).
static const char port_pass_rules[] =
    "game_up\tGame's own upscale\tsig:rt=1920x1080,fmt=0x3f,tex=1,full,quad,blend=off\tup\toff\n"
    "ssao\tAmbient occlusion\tname:pfx_ssao_composite\tcopy\ton\tssao\n";

static void port_on_boot(int stage) {
    if (stage != NXRT_BOOT_KERNEL_READY || !nxrt_build() || nxrt_build()->tag != GAME_OMBRES) return;
    ombres_rwlock_scan();     // (the game's lock-order inversion: bounded write-lock wait)
    ombres_game_boot();       // (the tilt-shift site, before the game runs)
    ombres_warp_log_boot();   // (OMBRES_WARP_LOG with no warp: log the game's own level requests)
}

// the game tick (library: the first pad-state poll after each presented frame)
static void port_tick(void *cpu, uint64_t frame) {
    if (!nxrt_build() || nxrt_build()->tag != GAME_OMBRES) return;
    ombres_game_tick(frame);
    ombres_warp_tick((Cpu *)cpu, frame);
}

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT ombres_port
static const NxgluePort ombres_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port's names: the player's data folder, ini and launchers stay where they are)
    .names = {.env_prefix = "OMBRES", .app_name = "ombres-recomp", .exe_label = "Ombres",
              .data_dir_name = "ombres-recomp", .log_name = "Ombres.log", .bundle_id = "io.github.ombres"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01008CF01BAAC000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // SDK 20: nn::init::Start(thread handle, argument region, x2, x3, x4)
        // RTLD_INTERPOSE: a module's own exported names bind as rtld binds them (global lookup, unless symbolic / protected)
        .flags = NXRT_F_CORE_GATES | NXRT_F_RTLD_INTERPOSE,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // audren:u GetWorkBufferSize: this game's 2 MB (the old port's value; <P>_AUDREN_WORK_BYTES overrides)
    .audren_work_buffer = 0x200000,
    .setup = {.romfs_marker = "region_common"},
    .gamedata = {.romfs_files_min = 10000, .romfs_expected = "Echoes of Wisdom 1.1.0's has 10,965 (7.6 GB)",
                 .romfs_extract = "Extract the base game with its 1.1.0 update applied."},
    .hooks = {.on_boot = port_on_boot},
    .gfx = {
        // the game times its world by its own clock and frame mode: the library paces the presents, at most 60
        .timing_class = GFXHOST_TIMING_TIME, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES, .fps_max = 60,
        // game DRS off by default: its GPU timing counters read 256 times slow (the old port fast-GPU-time 256 default)
        .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER,
        .pass_rules = port_pass_rules,
    },
    // the opening jump + level load + area-start sequence take up to 9000 frames (old port 1800 + 7200)
    .warp = {.backend = &ombres_warp_backend, .arrive_timeout = 9000},
    .on_game_tick = port_tick,
    // the values table is runtime/values.tsv (the skeleton links it as the unit's table; .values stays NULL)
};
#include "nxglue_port_a64.h"
