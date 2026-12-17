// gfx-host: a program's transform feedback layout from its vertex stage's control section (xfb.h).
// SPDX-License-Identifier: MIT
#include <string.h>
#include "nvn.h"
#include "xfb.h"

// The vertex stage's transform feedback layout, from its control section (GLSLC's; no published layout). Read from
// the varyings of one game (two capturing vertex shaders, the captures checked)
// against shaders that capture nothing (all zero there):
//   u32 @0x6E8  varyings captured (n; 0: none)
//   u8  @0x0DC + i  varying i's output slot: 0x20 + k = generic output k (0x20, 0x21: outputs 0 and 1)
//   u8  @0x4DC + i  its components (from x: 3 = xyz)
//   u8  @0x6EC + i  1 (seen only so)
//   u32 @0x6DC  the buffer's stride in bytes (0x18)
// The varyings go one after another into buffer 0 (interleaved), as the game's bound buffer 0 of 24 bytes a vertex
// says. Where the other buffers' strides and a varying's buffer live is not known (one layout seen): anything outside
// what was seen (a slot that isn't a generic output, 0 or over 4 components, a flag other than 1, past the stride) is
// logged once and the program captures nothing (as before). MaxwellXfb (shader.h) takes the words: generic output k
// component c is word 0x20 + 4 * k + c.
bool nvn_xfb_decode(const uint8_t *ctl, MaxwellXfb *x) {
    uint32_t n = *(const uint32_t *)(ctl + 0x6E8), stride = *(const uint32_t *)(ctl + 0x6DC);
    if (!n) return false;
    memset(x, 0, sizeof *x);
    memset(x->loc, MAXWELL_XFB_SKIP, sizeof x->loc);
    uint32_t w = 0;
    const char *why = NULL;
    if (n > 32) why = "over 32 varyings";
    for (uint32_t i = 0; i < n && !why; i++) {
        uint32_t slot = ctl[0xDC + i], comps = ctl[0x4DC + i], flag = ctl[0x6EC + i];
        if (slot < 0x20 || slot >= 0x40) why = "a slot that is not a generic output";
        else if (!comps || comps > 4) why = "a varying of 0 or over 4 components";
        else if (flag != 1) why = "a varying flag other than 1";
        else if ((w + comps) * 4 > stride || w + comps > 128) why = "varyings past the stride";
        else for (uint32_t k = 0; k < comps; k++) x->loc[0][w++] = (uint8_t)(0x20 + 4 * (slot - 0x20) + k);
    }
    if (why) {
        static int nlog;
        if (nlog++ < 8) LOG("[nvn] transform feedback: control section layout not known (%s; %u varyings, stride %u): no capture\n", why, n, stride);
        return false;
    }
    x->stride[0] = stride;
    x->count[0] = (uint8_t)w;
    return true;
}

