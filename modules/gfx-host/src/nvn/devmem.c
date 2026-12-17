// SPDX-License-Identifier: MIT
// gfxhost_device_memory (HOST_ABI 23, CONTRACTS r55 1.28): the device-memory facts device_chosen() records, as a public
// call, so a stage-A port (which has no GfxhostCaps) reads them without a Vulkan header of its own.
#include <stddef.h>
#include <string.h>
#include "gfxhost_menu.h"   // (GFXHOST_SO_EXPORT; the struct comes from gfxhost_entry.h)
#include "gfxhost_entry.h"

extern bool gfxhost__gpu_discrete, gfxhost__gpu_integrated;
extern uint64_t gfxhost__gpu_device_local_bytes;
extern int gfxhost__gpu_memory_known;

GFXHOST_SO_EXPORT uint32_t gfxhost_device_memory(struct GfxhostInstance *inst, GfxhostDeviceMemory *out) {
    (void)inst;
    if (!out || out->size < offsetof(GfxhostDeviceMemory, device_local_bytes) + sizeof out->device_local_bytes) return 0;
    uint32_t sz = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    memset(out, 0, sz);
    out->size = sz;
    if (!__atomic_load_n(&gfxhost__gpu_memory_known, __ATOMIC_ACQUIRE)) return 0;
    out->discrete = gfxhost__gpu_discrete;
    out->integrated = gfxhost__gpu_integrated;
    out->device_local_bytes = gfxhost__gpu_device_local_bytes;
    return 1;
}
