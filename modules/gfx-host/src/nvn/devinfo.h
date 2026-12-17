// SPDX-License-Identifier: MIT
// nvnDeviceGetInteger: the values the X1's NVN driver answers, 0x02-0x5E. Measured on hardware (one game
// asking item by item; "nnheaders nvn_DeviceConstantsNX.h, measured on one game"), as three MIT runtimes carry them, the
// same at every one of these indices: totk-pc-recomp runtime/nvn_api_core.c devinfo, nx2android
// dm/gfx/nvn/hle_nvn.c g_devinfo, DKRecomp runtime/gfx/nvn.c g_devinfo (THIRD_PARTY.md). Ryujinx (MIT) has no
// NVN-level table; its hardware constants agree where they overlap (0x02 14 user uniform buffers, 0x05 8 colour
// targets, 0x06 16 vertex buffers, 0x07 4 transform feedback buffers, 0x26 16 viewports, 0x2B the 256 KB L2).
// Not here:
//   0x00 / 0x01, the API version: not a hardware value but the linked SDK's (objects.c api_minor).
//   0x5F (separate sampler bindings) and later: not in the measured table. The three runtimes answer 0x5F with
//     4096, marked "unverified" there; the Switch 2 table in nx2android has 32. Left at 0 until it is measured.
// tests/core/t_core_devinfo.c pins this table and tests/data/nvn_queries.tsv to each other.
#pragma once
#include <stdint.h>

static const uint32_t nvn_devinfo_x1[0x5F] = {
    [0x02] = 14, [0x03] = 65536, [0x04] = 256, [0x05] = 8, [0x06] = 16, [0x07] = 4, [0x08] = 16, [0x09] = 32,
    [0x0A] = 16, [0x0B] = 4, [0x0C] = 4, [0x0D] = 4, [0x0E] = 16, [0x0F] = 32, [0x10] = 32, [0x11] = 256,
    [0x12] = 256, [0x13] = 4, [0x14] = 8, [0x15] = 512, [0x16] = 256, [0x17] = 2, [0x18] = 256, [0x19] = 4096,
    [0x1A] = 131072, [0x1B] = 16, [0x1C] = 1536, [0x1D] = 1024, [0x1E] = 64, [0x1F] = 1536, [0x20] = 65535,
    [0x21] = 65535, [0x22] = 65535, [0x23] = 8, [0x24] = 1048576, [0x25] = 4096, [0x26] = 16, [0x27] = 4096,
    [0x28] = 1, [0x29] = 1, [0x2A] = 1, [0x2B] = 262144, [0x2C] = 15, [0x2D] = 2048, [0x2E] = 1, [0x2F] = 1,
    [0x30] = 14, [0x31] = 5, [0x32] = 1, [0x33] = 8, [0x34] = 8, [0x35] = 4, [0x36] = 32, [0x37] = 128, [0x38] = 32,
    [0x39] = 128, [0x3A] = 65536, [0x3B] = 1, [0x3C] = 4, [0x3D] = 16384, [0x3E] = 134217728, [0x3F] = 2048,
    [0x40] = 16384, [0x41] = 16384, [0x42] = 1, [0x43] = 1, [0x44] = 1, [0x45] = 1, [0x46] = 5, [0x47] = 1,
    [0x48] = 1, [0x49] = 1, [0x4A] = 1, [0x4B] = 1, [0x4C] = 1, [0x4D] = 16, [0x4E] = 1024, [0x4F] = 32,
    [0x50] = 4096, [0x51] = 65536, [0x52] = 65536, [0x53] = 256, [0x54] = 16384, [0x55] = 262144, [0x56] = 4096,
    [0x57] = 1, [0x58] = 4, [0x59] = 2, [0x5A] = 0, [0x5B] = 4096, [0x5C] = 16384, [0x5D] = 4096, [0x5E] = 128,
};
#define GFXHOST_DEVINFO_X1_FIRST 0x02u
#define GFXHOST_DEVINFO_X1_END 0x5Fu  // (one past the last measured index)
