// SPDX-License-Identifier: MIT
// gfxhost_device_memory in the B2 library (HOST_ABI 23, CONTRACTS r55 1.28): the B2 library does not record the fact yet,
// so the call reports "not known" (0, out zeroed); it exists so the B2 library defines every call gfxhost_next.h
// declares (symcheck --complete). The stage-A core (src/nvn/devmem.c) answers for real.
#include <string.h>
#include "api.h"

uint32_t gfxhost_device_memory(struct GfxhostInstance *inst, GfxhostDeviceMemory *out) {
    (void)inst;
    if (out && out->size >= sizeof(uint32_t)) { uint32_t s = out->size; memset(out, 0, s < sizeof *out ? s : sizeof *out); out->size = s < sizeof *out ? s : (uint32_t)sizeof *out; }
    return 0;
}
