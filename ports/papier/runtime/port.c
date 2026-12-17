// papier (Sur le papier / Paper Trail: Paper Mario: The Thousand-Year Door 1.0.1) on the nxglue port entry (core/port,
// CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES and its game-unique hooks, nothing else. The library does
// the rest: the arguments, the platform layer, the settings layer and menu, the first-launch setup, core/rt with its
// host table and the bridges, the window loop, the reboot request and the quit order. main() is nxglue_port_a64.h's.
// Rebuilt estoc-shaped 12-07 (owner) from the old port (~/papier/src dc881aa).
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; the GAME_* tags and module bases come from the skeleton)
#include "gfxhost_entry.h"
#include "gfxhost_drs.h"
#include "syshost_warp.h"
#include "papier.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the skeleton's GAME_*
const uint8_t papier_main_build[1][8] = {{0x0e, 0xff, 0xe4, 0xaf, 0x1d, 0xec, 0x3a, 0x79}};
static const NxrtBuildId port_builds[] = {
    {{0x0e, 0xff, 0xe4, 0xaf, 0x1d, 0xec, 0x3a, 0x79}, "1.0.1", 0, GAME_PAPIER},   // title 0100ECD018EBE000 v1.0.1 (v65536)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile); subsdk0 only when lifted
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, NXRT_MODSPEC_OPTIONAL | NXRT_MODSPEC_ONLY_IF_LIFTED, 0}, {"sdk", SDK_BASE, 0, 0},
};

// ---- the game's own code: runtime/papier_warp.c (the warp backend: PAPIER_WARP=<map>[:<link>], steps on the game tick)
extern const SyshostWarpBackend papier_warp_backend;
static void port_tick(void *cpu, uint64_t frame) { papier_warp_tick((Cpu *)cpu, frame); }

// Scene / UI split L3 (action upin): in gameplay the game resamples its scene (the game size in a 1600x900 float image)
// in one full-screen draw into its 1920x1080 layer, where the HUD is then drawn. The draw is kept; its scene input is
// first upscaled to the layer size (AA at the scene size + FSR 1). Row on = the game's own sampling.
static const char port_pass_rules[] =
    "scene_up\tGame's own scene resample\tsig:rt=1920x1080,fmt=0x3d,tex=1,full,tri,blend=off\tupin\toff\n";

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT papier_port
static const NxgluePort papier_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    // (the old port's names: the player's data folder, ini and launchers stay where they are)
    .names = {.env_prefix = "PAPIER", .app_name = "papier-recomp", .exe_label = "Papier",
              .data_dir_name = "papier-recomp", .log_name = "PAPIER.log", .bundle_id = "io.github.papier"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100ECD018EBE000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // SDK 15.3: nn::init::Start(thread handle, argument region, init, init, fini)
        .flags = NXRT_F_CORE_GATES | NXRT_F_FIBERS,   // fibers: Rogueport's SwitchToFiber (the entry binds the fiber rows)
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // audren:u GetWorkBufferSize: this game's 2 MB (the old port's value; <P>_AUDREN_WORK_BYTES overrides)
    .audren_work_buffer = 0x200000,
    // nninitStartup asks nn::mem::StandardAllocator for 62 GB with no address; the alias region is 4 GB and the SDK's
    // region manager starts at alias + 1 GB: cut to 4096 - 1024 - 64 MB (3 GB exactly to the alias end fails, old run2)
    .stdalloc_cap_mb = 3008,
    .setup = {.romfs_marker = "movie"},
    .gamedata = {.romfs_files_min = 9000, .romfs_expected = "Paper Mario: The Thousand-Year Door 1.0.1's has 9,959 (5.1 GB)",
                 .romfs_extract = "Extract the base game with its 1.0.1 update applied."},
    .gfx = {
        // the game has no vsync wait of its own and steps its world once per present at interval 2: the library paces
        // the presents by the game's own interval (a fixed-step game; was the old port's pa_window.c declare, 3588952)
        .timing_class = GFXHOST_TIMING_FIXED, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES,
        // game DRS off by default: the GPU timing counters read 256 times slow (was the old port's
        // GFXHOST_FAST_GPU_TIME=256 default under the game_dynamic_resolution row)
        .drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER,
        .pass_rules = port_pass_rules,
    },
    .warp = {.backend = &papier_warp_backend},
    .on_game_tick = port_tick,
};
#include "nxglue_port_a64.h"
