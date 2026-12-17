// jetons (Avoir les Jetons / Scared Stiff: Luigi's Mansion 2 HD 1.0.0, an AArch32 game) on the nxglue port entry
// (core/port, CONTRACTS core/port, NXGLUE_ABI; the 32-bit entry nxglue_port_a32.h): this port's VALUES and its
// game-unique hooks, nothing else. The library does the rest: the arguments, the platform layer, the settings layer and
// menu, the first-launch setup, core/rt with its host table and the bridges (ILP32 guest), the window loop, the frame
// pacing, the warp front end, the reboot request and the quit order. main() is nxglue_port_a32.h's. Rebuilt
// estoc-shaped 12-07 (owner) from the old port (~/jetons/src 410df9a); on the port skeleton (mk/nxglue-port.mk) and the
// port-table fields 12-09.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Module, HostFn, LOG, ...; the GAME_* tags and module bases come from the skeleton)
#include "gfxhost_entry.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the skeleton's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xa7, 0x1e, 0xc0, 0xb9, 0xff, 0x4f, 0x54, 0xcb}, "1.0.0", 0, GAME_SCARED},   // Luigi's Mansion 2 HD 1.0.0
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile). rtld AUTO, 5 arguments,
// 32-bit: r2 the sdk's constructors, r3 subsdk0 (glslc), subsdk1 (multimedia), then main.
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"subsdk0", SUBSDK0_BASE, 0, 0}, {"subsdk1", SUBSDK1_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};

// ---- the game's own parts (runtime/route.c: the mission warp backend, a dev tool, off unless SCARED_WARP / _ROUTE,
// and the [scene] start line from the game's mission file reads; runtime/jetons_warp.c: the arrival probe on the game tick)
struct SyshostWarpBackend;
struct SyshostWarpPoint;
extern const struct SyshostWarpBackend jetons_backend;
uint32_t jetons_warp_files(const struct SyshostWarpPoint *armed, NxgluePortWarpFile *out, uint32_t cap);
void jetons_tick(void *cpu, uint64_t frame);
void jetons_route_note_file(const char *path);

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT jetons_port
static const NxgluePort jetons_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "SCARED", .app_name = "Scared Stiff", .exe_label = "scared",
              .data_dir_name = "scared-recomp", .log_name = "scared.log", .bundle_id = "io.github.scared"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x010048701995E000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 32, .layout = NXRT_LAYOUT_A32,   // (the 4 GB guest window at host address 0)
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // nn::init::Start(thread handle, argument region, init, init, fini)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    .setup = {.romfs_marker = "materials"},
    .gamedata = {.romfs_files_min = 2900, .romfs_expected = "version 1.0.0's has 2,964 (6.1 GB)",
                 .romfs_extract = "Extract the base game (version 1.0.0).", .romfs_file = jetons_route_note_file},
    // the game's logic runs on measured time (cutscenes and a held-stick walk keep wall time at 30 and 60 fps): any
    // rate, above and below its native 30; it has no vsync wait of its own, so the library paces the presents
    .gfx = {.timing_class = GFXHOST_TIMING_TIME, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES},
    // the warp is the game's own developer boot file (ini/dist.ini), served by the library for the warp run only
    .warp = {.backend = &jetons_backend, .files = jetons_warp_files},
    .on_game_tick = jetons_tick,
};
#include "nxglue_port_a32.h"
