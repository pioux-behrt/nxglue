// enchaine (Chain Reaction: Astral Chain 1.0.1) on the nxglue port entry (core/port, CONTRACTS core/port,
// NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does the rest: the
// arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its host table and
// the bridges, the window loop, the frame rate and game DRS lever (.gfx), the warp front end (.warp), the reboot
// request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/enchaine/src briser ea21c59); conformed to the landed shapes 12-08.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "syshost_warp.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the generated GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x4b, 0x15, 0x9f, 0x0f, 0x7a, 0x36, 0x06, 0x69}, "1.0.1", 0, GAME_ENCHAINE},   // title 01007300020FA000 v1.0.1
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); this game has no subsdk0
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};

// runtime/enchaine_warp.c: the boot-phase warp backend and its per-frame arrival check
extern const SyshostWarpBackend enchaine_warp_backend;
void enchaine_warp_tick(Cpu *c, uint64_t frame);
static void port_tick(void *cpu, uint64_t frame) { enchaine_warp_tick((Cpu *)cpu, frame); }

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT enchaine_port
static const NxgluePort enchaine_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port ran under Captain Toad's names, ctoad-recomp: its data folder was Captain Toad's own. Own names now)
    .names = {.env_prefix = "ENCHAINE", .app_name = "Chain Reaction", .exe_label = "enchaine",
              .data_dir_name = "enchaine", .log_name = "enchaine.log", .bundle_id = "io.github.enchaine"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01007300020FA000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini)
        // fibers: the game's SwitchToFiber (the flag binds the nn::os fiber rows); guest recursion on a fiber runs on
        // its host stack, 64 MB reserved (old port)
        .flags = NXRT_F_CORE_GATES | NXRT_F_FIBERS,
        .fiber_host_stack_bytes = 64ull << 20,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // audren:u GetWorkBufferSize: this game's 2 MB (old port; <P>_AUDREN_WORK_BYTES overrides)
    .audren_work_buffer = 0x200000,
    .mods_note = "Mods are on. If this started with a new mod, move it out of the mods folder: mods made for another "
                 "version of the game can crash 1.0.1.",
    .setup = {.romfs_marker = "core"},
    .gamedata = {.romfs_files_min = 8000, .romfs_expected = "Astral Chain 1.0.1's has 8,701 (9.7 GB)",
                 .romfs_extract = "Extract the base game with its 1.0.1 update applied."},
    .gfx = {
        // no vsync wait of its own: unpaced, its main thread starved the resource loader on the same core (old port ct_pace)
        .timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
        // the game's own dynamic resolution runs on its GPU timing counters: the GPU-timer lever holds it while the
        // player keeps game DRS off (was the old port's GFXHOST_FAST_GPU_TIME=256 default)
        .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER,
    },
    .warp = {.backend = &enchaine_warp_backend},
    .on_game_tick = port_tick,
};
#include "nxglue_port_a64.h"
