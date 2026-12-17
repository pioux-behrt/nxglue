// bateau (Mener en bateau / Dreamboat: Kirby's Return to Dream Land Deluxe 1.0.0) on the nxglue port entry (core/port,
// CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does
// the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its
// host table and the bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/bateau/src 9f9cd9e).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the generated rt_port.h)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "syshost_warp.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = rt_port.h's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xfa, 0x24, 0xea, 0x3c, 0x3a, 0x51, 0x2c, 0x07}, "1.0.0", 0, GAME_BATEAU},   // title 01006B601380E000 v1.0.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); subsdk0 only when lifted
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL | NXRT_MODSPEC_ONLY_IF_LIFTED, 0}, {"sdk", SDK_BASE, 0, 0},
};

// ---- the game's own code: runtime/bateau_warp.c (the warp backend: BATEAU_WARP=<Level>/Stage<N>/Step01; four hooked
// sequence calls, the arrival probe on the game tick)
extern const SyshostWarpBackend bateau_warp_backend;
void bateau_warp_tick(Cpu *c, uint64_t frame);
static void port_tick(void *cpu, uint64_t frame) { bateau_warp_tick((Cpu *)cpu, frame); }

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT bateau_port
static const NxgluePort bateau_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port's names: the player's data folder, ini and launchers stay where they are)
    .names = {.env_prefix = "BATEAU", .app_name = "bateau-recomp", .exe_label = "Bateau",
              .data_dir_name = "bateau-recomp", .log_name = "Bateau.log", .bundle_id = "io.github.bateau"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01006B601380E000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // SDK 13.3.5: nn::init::Start(thread handle, argument region, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // audren:u GetWorkBufferSize: this game's 2 MB (the old port's value; <P>_AUDREN_WORK_BYTES overrides)
    .audren_work_buffer = 0x200000,
    .setup = {.romfs_marker = "shader"},
    .gamedata = {.romfs_files_min = 6000, .romfs_expected = "Kirby's Return to Dream Land Deluxe 1.0.0's has 6,084 (5.3 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates."},
    .gfx = {
        // the game steps by measured time (VERIFIED research/bateau-framemode-20261202.md) and has no vsync wait of its
        // own (unpaced, its title ran at ~2000 fps and starved the resource loader): the library paces the presents
        .timing_class = GFXHOST_TIMING_TIME, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
        // the game picks its own render size from its GPU timing counters (1920x1080 -> 1776x1080 -> 1584x1080 ->
        // 1584x896): the library's GPU-timer lever holds it while game DRS is off (was the old port's fast-GPU-time 256)
        .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER,
    },
    .warp = {.backend = &bateau_warp_backend},
    .on_game_tick = port_tick,
};
#include "nxglue_port_a64.h"
