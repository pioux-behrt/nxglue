// SPDX-License-Identifier: MIT
// gfxhost_device_memory (r55): 0 and zeroed before the device facts exist; then the recorded values; small / NULL out refused.
#include <stdio.h>
#include <string.h>
#include "gfxhost_entry.h"

#include "host.h"   // (the globals are host.c's)

int main(void) {
    int fails = 0;
    GfxhostDeviceMemory m; memset(&m, 0xAA, sizeof m); m.size = sizeof m;
    if (gfxhost_device_memory(NULL, &m) != 0 || m.discrete || m.device_local_bytes || m.size != sizeof m) { printf("FAIL before device\n"); fails++; }
    gfxhost__gpu_integrated = 1; gfxhost__gpu_device_local_bytes = 12229640192ull; gfxhost__gpu_memory_known = 1;
    memset(&m, 0xAA, sizeof m); m.size = sizeof m;
    if (gfxhost_device_memory(NULL, &m) != 1 || m.discrete != 0 || m.integrated != 1 || m.device_local_bytes != 12229640192ull) { printf("FAIL integrated\n"); fails++; }
    gfxhost__gpu_integrated = 0; gfxhost__gpu_discrete = 1; gfxhost__gpu_device_local_bytes = 8ull << 30;
    m.size = sizeof m;
    if (gfxhost_device_memory(NULL, &m) != 1 || m.discrete != 1 || m.integrated != 0 || m.device_local_bytes != (8ull << 30)) { printf("FAIL discrete\n"); fails++; }
    m.size = 8;
    if (gfxhost_device_memory(NULL, &m) != 0) { printf("FAIL small size\n"); fails++; }
    if (gfxhost_device_memory(NULL, NULL) != 0) { printf("FAIL NULL\n"); fails++; }
    printf(fails ? "FAIL\n" : "PASS t_core_devmem\n");
    return fails != 0;
}
