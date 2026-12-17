// ctoad (Le Vaillant Petit Champignon / Valiant Fungus: Captain Toad: Treasure Tracker 1.4.0) on the nxglue port entry
// (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The
// library does the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup,
// core/rt with its host table and the bridges, the window loop, the reboot request and the quit order. main() is
// nxglue_port_a64.h's. Rebuilt estoc-shaped 12-07 (owner) from the old port (~/ctoad/src ef2e282).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the skeleton rt_port.h)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "nxglue_rt_hooks.h"
#include "ctoad.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the generated GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x8f, 0x75, 0xc9, 0xb8, 0xb7, 0xff, 0x69, 0xd9}, "1.4.0", 0, GAME_CTOAD},   // Captain Toad: Treasure Tracker v1.4.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); this game has no subsdk0
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};
static const uint32_t port_build_seconds[] = {330};   // (setup page: x86 DeskMini 11-18/19, game code clean build 262-500 s)

// The post-pass rules (gfx-host gfxhost_passes.h; our own labels, each pass found by the game's shader-program name in
// the player's own shader archives or by a draw signature; no hash or name table committed):
// - ao: generic ambient occlusion (owner 12-01, per port): the first alpha-blended draw into the 1536x864 RGBA16F
//   lighting target is where the AO multiplies the lit scene. Default off.
// - scene_up: scene / UI split L3 (action upin): the game composites its HDR scene (1536x864) with its bloom in one
//   full-screen draw into its 1920x1080 frame; the scene input is first upscaled to the frame size in its own float
//   format. Row on = the game's own sampling.
// - godray: the god-ray mask buffer gets 0 (the blur and the compose after it then add nothing); class god_rays.
static const char port_pass_rules[] =
    "ao\tAmbient occlusion\tsig:rt=1536x864,fmt=0x3f,blend=alpha\tao\toff\n"
    "scene_up\tGame's own scene resample\tsig:rt=1920x1080,fmt=0x3d,tex=2,full,tri,blend=off\tupin\toff\n"
    "godray\tLight shafts\tname:MakeGodRayMask\tzero\ton\tgod_rays\n";

// Game speed stays real time below 60 fps (owner 12-02, framemode): the library's catch-up driver (core/rt
// nxrt_catchup_install) on the game's fixed logic tick. Captain Toad runs one logic tick per loop
// (sead::GameFrameworkNx::procCalc_: the task manager's calc, the scenes' logic) and draws once per loop, so below 60 fps
// it played in slow motion (fixed step VERIFIED 11-13, research/timing-model-20261113.md; research/ctoad-framemode-20261202.md).
// procCalc_ is a name in the retail 1.4.0 executable's own symbol table (found at run time; the lifted code reaches it
// only through the framework's vtable, so the hook sees every call). Its first four words are the 1.4.0 main's
// (str x19, [sp, #-32]!; stp x29, x30, [sp, #16]; add x29, sp, #0x10; mov x19, x0): another build or a code mod
// leaves the hook out. Knob SHROOM_CATCHUP (off | on | <max ticks>) and the [catchup] line are the library's.
// Design after Super Odyssey PC Recomp (MIT, Copyright (c) 2026 Super Odyssey PC Recomp contributors), commits 6734b81
// and d55a693 (runtime/hle/odyssey_120.c framework_calc).

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT ctoad_port
static const NxgluePort ctoad_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "SHROOM", .app_name = "shroom-recomp", .exe_label = "shroom",
              .data_dir_name = "shroom-recomp", .log_name = "shroom.log", .bundle_id = "io.github.shroom"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x01009BF0072D4000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // sys-host library services: acc, am, time, pctl, aoc, caps, nim, nfp (amiibo), fs, hid, set
    .services = "acc,am,time,pctl,aoc,caps,nim,nfp,fs,hid,set",
    .audren_work_buffer = 0x200000,          // the game's 2 MB audio renderer work buffer
    .mods_note = "Mods are on. If this started with a new mod, move it out of the mods folder: mods made for another "
                 "version of the game can crash this one.",
    .setup = {.romfs_marker = "StageData", .build_seconds = port_build_seconds},
    .gamedata = {.romfs_files_min = 1900, .romfs_expected = "Captain Toad: Treasure Tracker 1.4.0's has 2,068 (5.2 GB)",
                 .romfs_extract = "Extract the base game, version 1.0.0, without updates."},
    // the game's own dynamic resolution runs on its GPU timing counters only: the library's GPU-timer lever holds it.
    // Fixed step: one logic tick per present at interval 1 (VERIFIED 11-13); the library paces the presents (native 60).
    .gfx = {.timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
            .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER, .pass_rules = port_pass_rules},
    .warp = {.backend = &ctoad_warp_backend, .unlocks = ctoad_unlocks, .nunlocks = CTOAD_NUNLOCKS},
};
#include "nxglue_port_a64.h"
