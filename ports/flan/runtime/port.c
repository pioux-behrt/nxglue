// flan (En rester comme deux ronds de flan / Petrified Jelly: Luigi's Mansion 3 1.4.0) on the nxglue port entry
// (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The
// library does the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup,
// core/rt with its host table and the bridges, the window loop, the reboot request and the quit order. main() is
// nxglue_port_a64.h's. Rebuilt estoc-shaped 12-07 (owner) from the old port (~/flan/src fd7cd79).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the generated rt_port.h)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "syshost_warp.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = rt_port.h's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x79, 0xe5, 0x95, 0x0f, 0xfa, 0x85, 0xac, 0xf6}, "1.4.0", 0, GAME_FLAN},   // Luigi's Mansion 3 v1.4.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile). subsdk0 is the game's
// nnSdkEn, the live SDK copy main uses: lifted. sdk (the second nnSdk copy) is guestlifter.profile's module_alias of
// subsdk0: loaded and relocated (data, symbols), not lifted, its init skipped.
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", SDK_BASE, 0, 0},
};
static const uint32_t port_build_seconds[] = {1320};   // (setup page: x86 buildbox 11-21, gen 369 s + game lib 945 s)

// ---- the game's own code: runtime/flan_warp.c (the warp backend: FLAN_WARP=<level entry key>, steps on the game tick)
extern const SyshostWarpBackend flan_warp_backend;
void flan_warp_tick(Cpu *c, uint64_t frame);
static void port_tick(void *cpu, uint64_t frame) { flan_warp_tick((Cpu *)cpu, frame); }

// Scene / UI split L3 (pass rule action "upin"): the game renders its scene at the game size and brings it to 1920x1080
// in its own temporal AA resolve (one full-screen draw, 5 inputs). The resolve's current scene input is first upscaled
// to the resolve size in its own float format (FSR 1, HDR-safe; no AA of ours: the resolve is the game's AA), in place
// of its bilinear tap. Menu row on = the game's own sampling.
static const char port_pass_rules[] =
    "scene_up\tGame's own scene resample\tsig:rt=1920x1080,fmt=0x3f,tex=5,full,tri,blend=off\tupin:noaa\toff\n";

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT flan_port
static const NxgluePort flan_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "FLAN", .app_name = "flan-recomp", .exe_label = "Flan",
              .data_dir_name = "flan-recomp", .log_name = "Flan.log", .bundle_id = "io.github.flan"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100DCA0064A6000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // nn::init::Start(thread handle, argument region, init, fini) (SDK 7.3.2)
        // RTLD_INTERPOSE: with the two nnSdk copies, sdk's references to its nn::os / nn::fs state go to subsdk0's
        // (the copy main uses); bound locally, the sdk copy's init ran on its own uninitialised ThreadManager.
        .flags = NXRT_F_CORE_GATES | NXRT_F_RTLD_INTERPOSE,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    .audren_work_buffer = 0x200000,          // the game's 2 MB audio renderer work buffer
    .setup = {.romfs_marker = "BootScene", .build_seconds = port_build_seconds},
    .gamedata = {.romfs_files_min = 230, .romfs_expected = "Luigi's Mansion 3 1.4.0's has 239 (6.9 GB)",
                 .romfs_extract = "Extract the base game with its 1.4.0 update applied."},
    .gfx = {
        // the game steps its world once per present at a fixed interval (Switch: 30 fps, interval 2): native pacing
        .timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
        // the game's own dynamic resolution steps on its GPU timing counters and still moves on divided ones (GPU_TIMER:
        // the scene shrank, gameplay captured black): the frozen-counter lever holds it while game DRS is off. (No scale
        // pin hook: the hook rows' scale_at_patch row caps the scale at the Resolution pick, which is not the DRS lever.)
        .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_FROZEN,
        .pass_rules = port_pass_rules,
    },
    .warp = {.backend = &flan_warp_backend},
    .on_game_tick = port_tick,
};
#include "nxglue_port_a64.h"
