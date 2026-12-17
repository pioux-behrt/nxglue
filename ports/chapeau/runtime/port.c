// chapeau (Le Chapeau Vivant / Hat Trick: Super Mario Odyssey 1.0.0) on the nxglue port entry (core/port, CONTRACTS
// core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does the
// rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its host
// table and the bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/chapeau-vivant/src 6190845).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the generated rt_port.h)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "gfxhost_passes.h"
#include "hattrick.h"
#include "syshost_warp.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = rt_port.h's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x3c, 0xa1, 0x2d, 0xfa, 0xaf, 0x9c, 0x82, 0xda}, "1.0.0", 0, GAME_ODYSSEY},   // Super Mario Odyssey v1.0.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile)
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};

// The post-pass rule (gfx-host gfxhost_passes.h; our own label, the pass found by a draw signature; no hash or name
// table committed). Scene / UI split S3 (owner 11-29/11-30): the game tonemaps its scene to LDR at the game size, then
// one full-screen AA pass (2 textures: the image and its luma) resamples it into its 1600x900 frame, where the HUD is
// drawn. That pass becomes the library's one upscale (action "up"). Row on = the game's own pass.
static const char port_pass_rules[] = "game_aa\tGame's own AA pass\tsig:rt=1600x900,fmt=0x3d,tex=2,full,tri,blend=off\tup\toff\n";

static void port_on_boot(int stage) {
    if (stage != NXRT_BOOT_KERNEL_READY) return;
    if (!game_is_odyssey()) return;
    hattrick_warp_boot();
    hattrick_motion_boot();
}

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT hattrick_port
static const NxgluePort hattrick_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "HATTRICK", .app_name = "Hat Trick", .exe_label = "hattrick",
              .data_dir_name = "hattrick-recomp", .log_name = "hattrick.log", .bundle_id = "io.github.hattrick"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100000000010000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // sys-host library services: acc, am, time, pctl, aoc, caps, nim, fs, hid, set (nfp: the library answers "no reader"
    // unless the player turns the amiibo reader on)
    .services = "acc,am,time,pctl,aoc,caps,nim,fs,hid,set",
    .audren_work_buffer = 0x10000,           // the game's 64 KB audio renderer work buffer
    .mods_note = "Mods are on. If this started with a new mod, move it out of the mods folder: mods made for a later "
                 "version of the game (1.3.0) can crash 1.0.0.",
    .setup = {.romfs_marker = "StageData"},
    .gamedata = {.romfs_files_min = 4000, .romfs_expected = "Super Mario Odyssey 1.0.0's has 4,636 (5.2 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates."},
    .hooks = {.on_boot = port_on_boot},
    // the game's own dynamic resolution runs on its GPU timing counters only: the library's GPU-timer lever holds it
    // (was the old port's GFXHOST_FAST_GPU_TIME=256 unless game_dynamic_resolution). The library paces the presents; how
    // Odyssey's world steps per present is not classified yet (census group D): UNKNOWN = native only, Frame rate locked
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
            .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER, .pass_rules = port_pass_rules},
    // stage / world warps, the kingdom unlocks (also the Gameplay > Cheats rows), the save tools: runtime/hattrick_warp.c.
    // A HATTRICK_WARP / _ROUTE run: the player's input drives nothing (the library's default warp knobs with a backend)
    .warp = {.backend = &hattrick_warp_backend, .unlocks = hattrick_unlocks, .nunlocks = HATTRICK_NUNLOCKS},
    // the values table is runtime/values.tsv (the Text speed row; the skeleton links it, .values stays NULL); the
    // library's dialogue text driver reads that row (SHAPE text-crawl; default layout)
    .text_driver = NXGLUE_TEXT_LETTER_ANIM,
};
#include "nxglue_port_a64.h"
