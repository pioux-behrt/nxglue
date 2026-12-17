// rpg on the nxglue port entry (core/port, CONTRACTS core/port, NXGLUE_ABI 1): this port's VALUES, and
// nothing else. The library does the rest: the arguments, the platform layer, the settings order, the first-launch
// setup, core/rt with its host table and the bridges, the boot / window loop / teardown cycle, the reboot request and
// the quit order. main() is nxglue_port_a64.h's.
// SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"        // (core/rt compat: Cpu, Module, HostFn, ...; includes the skeleton rt_port.h)
#include "gfxhost_entry.h"

// main's build id (NSO header + 0x40, first 8 bytes): one row per supported game version; tag = the generated GAME_*
static const NxrtBuildId port_builds[] = {
    {{0x97, 0xf9, 0x66, 0x4c, 0xfb, 0x27, 0x21, 0x54}, "1.0.1", 0, GAME_MAIN},   // Super Mario RPG 1.0.1 (owner 12-01: 1.0.1 only)
};
// rtld's load (and symbol lookup) order, at the bases `make gen` uses (guestlifter.profile)
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};

// The guest layout: NXRT_LAYOUT_A64 with a 16 GB alias region (was 4 GB), heap and stack moved above it, the guest
// window 0x7000000000..0x75E0000000 (23.5 GB of address space, reserved, not committed). main.npdm asks for a 16 MB
// system resource, so the SDK runs in virtual-address-memory mode: nninitStartup hands StandardAllocator the free
// application memory (3.2 GB) as a 1 GB-aligned region in the alias region (4 GB: abort in
// StandardAllocator::Initialize, old rpg 134e1a4), and Unity's page allocator reserves its 4 MB chunks with
// nn::os::AllocateAddressRegion in the same region (5 GB ran out in the first scene load, old rpg f59771a).
#define RPG_LAYOUT { 0x7000000000ull, 0x75E0000000ull, 0x7080000000ull, 0x0000100000ull, 0x7090000000ull, 0x0000100000ull, \
                     0x7092000000ull, 0x000E000000ull, 0x7100000000ull, 0x0400000000ull, 0x75D0000000ull, 0x0010000000ull, \
                     0x7500000000ull, 0x00D0000000ull, 39, 0 }

#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"   // (the Makefile passes the real one)
#endif
#define NXGLUE_PORT rpg_port
static const NxgluePort rpg_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "RPG", .app_name = "Itsa RPG", .exe_label = "Itsa RPG",
              .data_dir_name = "rpg-recomp", .log_name = "rpg.log", .bundle_id = "org.example.rpg"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI,
        .title_id = 0x0100BC0018138000ull,         // exefs/main.npdm ACI0 program id; nxrt_boot checks it
        .builds = port_builds, .nbuilds = sizeof port_builds / sizeof port_builds[0],
        .guest_bits = 64, .layout = RPG_LAYOUT,
        .modules = port_modules, .nmodules = sizeof port_modules / sizeof port_modules[0],
        .entry_nargs = 5,                    // nn::init::Start(thread handle, argument region, init, init, fini)
        // RTLD_INTERPOSE (as rtld does): sdk's libc++ binds operator new/delete to main's (Unity's allocator); without it
        // sdk frees main's blocks into nlibsdk CentralHeap and traps (old rpg r4: CentralHeap::Free from basic_string::append)
        .flags = NXRT_F_CORE_GATES | NXRT_F_RTLD_INTERPOSE,
        // the game code library `make` builds from generated/ (next to the app; its .id file must equal GAMELIB_ID)
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
    // frame rate (PORT-BASELINE 19): not yet classified by a frame-count differential, so native only: the library paces, the fps row is locked
    .gfx = {.timing_class = GFXHOST_TIMING_UNKNOWN, .frame_rate_flags = GFXHOST_FR_LIBRARY_PACES},
};
#include "nxglue_port_a64.h"
