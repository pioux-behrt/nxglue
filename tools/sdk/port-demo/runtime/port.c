// test-sdk demo port on the port skeleton (mk/nxglue-port.mk): only port.c and the two profiles. SPDX-License-Identifier: MIT
#include "nxglue_port.h"
#include "hle.h"
static const NxrtBuildId port_builds[] = {
    {{0xde, 0x40, 0, 0, 0, 0, 0, 0}, "1.0.0", 0, GAME_DEMO},
};
static const NxrtModuleSpec port_modules[] = {
    {"main", MAIN_BASE, 0, 0}, {"sdk", SDK_BASE, 0, 0},
};
#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"
#endif
#define NXGLUE_PORT demo_port
static const NxgluePort demo_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "DEMO", .app_name = "Demo", .exe_label = "Demo", .data_dir_name = "demo-port",
              .log_name = "demo.log", .bundle_id = "org.example.demo"},
    .rt = {
        .size = sizeof(NxrtGame), .abi = NXGLUE_ABI, .title_id = 0x0100000000DE0000ull,
        .builds = port_builds, .nbuilds = 1, .guest_bits = 64, .layout = NXRT_LAYOUT_A64,
        .modules = port_modules, .nmodules = 2, .entry_nargs = 5, .flags = NXRT_F_CORE_GATES,
        .gamelib_name = NXGLUE_PORT_GAMELIB_NAME, .gamelib_entry = NXGLUE_PORT_GAMELIB_ENTRY, .gamelib_id = GAMELIB_ID,
    },
};
#include "nxglue_port_a64.h"
