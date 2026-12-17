// Compile-only check of nxglue_port_a64.h (make binders-check): a port file with its values and the include, against
// guest-lifter's headers and core/rt's compat layer, with core/rt's stand-in port headers. SPDX-License-Identifier: MIT
#include "nxglue_port.h"

static const NxrtBuildId cp_builds[] = {{{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 1}};
static const NxrtModuleSpec cp_modules[] = {{"main", 0x7000000000ull, 0, 0}, {"sdk", 0x7004000000ull, 0, 0}};
#define NXGLUE_PORT cp_port
#define NXGLUE_PORT_NVN_DEFAULTS "GFXHOST_POOL_TEXTURES=1", "GFXHOST_FAST_GPU_TIME=0"   // (the port gfx-host defaults list compiles)
static const NxgluePort cp_port = {
    .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
    .names = {.env_prefix = "CP", .app_name = "cp", .exe_label = "Cp", .data_dir_name = "cp", .log_name = "Cp.log"},
    .rt = {.size = sizeof(NxrtGame), .abi = NXGLUE_ABI, .title_id = 1, .builds = cp_builds, .nbuilds = 1,
           .guest_bits = 64, .layout = NXRT_LAYOUT_A64, .modules = cp_modules, .nmodules = 2, .entry_nargs = 5},
};
#include "nxglue_port_a64.h"
