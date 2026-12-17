// The shader-side kind of an NVN vertex attribute format (ShaderKey.attr_kind, src/nvn/maxwell/shader.h): 2 for the
// UINT formats, 1 for SINT, 0 for everything the vertex fetch turns into floats (UNORM, SNORM, USCALED, SSCALED,
// FLOAT). Only the kind reaches the shader key: normalized and scaled formats differ in the fetch (VkFormat), not in
// the shader. Header-only so tests/capture/keytest.c checks the same table.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

static inline int vtx_attr_kind(uint32_t fmt) {
    switch (fmt) {
    case 0x03: case 0x08: case 0x0B: case 0x0F: case 0x14: case 0x17: case 0x1B: case 0x20: case 0x23:
    case 0x27: case 0x2C: case 0x2F: case 0x3E:
        return 2;
    case 0x04: case 0x09: case 0x0C: case 0x10: case 0x15: case 0x18: case 0x1C: case 0x21: case 0x24:
    case 0x28: case 0x2D: case 0x30:
        return 1;
    default: return 0;
    }
}
