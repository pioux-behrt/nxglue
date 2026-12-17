// rebelote (Et rebelote ! / Here We Go Again: New Super Mario Bros. U Deluxe 1.0.2, an AArch32 game) on the nxglue port
// entry (core/port, CONTRACTS core/port, NXGLUE_ABI; the 32-bit entry nxglue_port_a32.h): this port's VALUES and
// its game-unique hooks, nothing else. The library does the rest: the arguments, the platform layer, the settings layer
// and menu, the first-launch setup, core/rt with its host table and the bridges (ILP32 guest), services (fsp-srv with
// the system data archives, hid, set, acc, am, time, mii, ...), the window loop, the frame pacing, the warp front end,
// the reboot request and the quit order. main() is nxglue_port_a32.h's. Rebuilt estoc-shaped 12-07 (owner) from the old
// port (~/rebelote/src a4256e9); on the port skeleton (mk/nxglue-port.mk) and the port-table fields 12-08.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Module, HostFn, LOG, ...; the GAME_* tags and module bases come from the skeleton)
#include "gfxhost_entry.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the skeleton's GAME_*
static const NxrtBuildId port_builds[] = {
    {{0xae, 0xe6, 0xdc, 0xcc, 0x06, 0xd9, 0xc0, 0x5b}, "1.0.2", 0, GAME_REBELOTE},   // NSMBU Deluxe 1.0.2
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile). rtld AUTO, 4 arguments
// (SDK 4.4.0: r2 the sdk's constructors, r3 main's; no fini).
static const NxrtModuleSpec port_modules[] = {{"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0}};

// ---- the game's own parts (runtime/rebelote_warp.c: the course warp backend, a dev tool, off unless REBELOTE_WARP,
// driven from the game tick; runtime/route.c: the [scene] start line from the game's course file reads)
struct SyshostWarpBackend;
extern const struct SyshostWarpBackend rebelote_backend;
void rebelote_tick(void *cpu, uint64_t frame);
void route_note_file(const char *path);

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT rebelote_port
static const NxgluePort rebelote_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "REBELOTE", .app_name = "Et rebelote ! (Here We Go Again)", .exe_label = "Rebelote",
              .data_dir_name = "rebelote-recomp", .log_name = "rebelote.log", .bundle_id = "io.github.rebelote"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100EA80032EA000ull,   // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 32, .layout = NXRT_LAYOUT_A32,   // (the 4 GB guest window at host address 0)
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 4,                    // SDK 4.4.0: nn::init::Start(thread handle, argument region, init, init)
        .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    .setup = {.romfs_marker = "Course"},
    .gamedata = {.romfs_files_min = 2000, .romfs_expected = "version 1.0.2's has 2,090 (2.5 GB)",
                 .romfs_extract = "Extract the game with its update (version 1.0.2).", .romfs_file = route_note_file},
    // the game's logic runs on measured time; it has no vsync wait of its own, so the library paces the presents
    .gfx = {.timing_class = GFXHOST_TIMING_TIME, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES},
    .warp = {.backend = &rebelote_backend},
    .on_game_tick = rebelote_tick,
};
#include "nxglue_port_a32.h"
