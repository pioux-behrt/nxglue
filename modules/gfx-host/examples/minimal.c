// SPDX-License-Identifier: MIT
// examples/minimal.c: gfx-host used alone (no core/rt, no sys-host, no input-host). Link libgfxhost.a only.
// What a port does with it, in order:
//   1. create an instance (host table: every entry may be NULL, the library keeps its default; init: guest regions)
//   2. bind the guest's two NVN imports: nvnBootstrapLoader and nvnDeviceGetProcAddress. Today the port answers them
//      itself (nvnDeviceGetProcAddress(dev, name) -> gfxhost_proc(inst, name), the returned function is called with a
//      GfxhostArgs view of the guest's registers); a library-side lookup is queued
//      (proposals/gfx-host/20261118-QUEUED-nvn-proc-lookup.md)
//   3. call the procs from the guest's NVN calls
// This program does 1 and the lookup half of 2 with no guest: it exits 0 when the table is there.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfxhost.h"

static void host_log(void *ctx, int level, const char *msg) { (void)ctx; if (level <= 1) fprintf(stderr, "gfxhost: %s\n", msg); }
static void host_fatal(void *ctx, const char *msg) { (void)ctx; fprintf(stderr, "gfxhost fatal: %s\n", msg); exit(2); }

int main(void) {
    GfxhostHost host;
    memset(&host, 0, sizeof host);
    host.size = (uint32_t)sizeof host;
    host.log = host_log;
    host.fatal = host_fatal;
    GfxhostHostInit init;
    memset(&init, 0, sizeof init);
    init.size = (uint32_t)sizeof init;   // no guest regions in this example; a port lists its heap / code / data here
    GfxhostInstance *inst = gfxhost_create(&host, &init);
    if (!inst) { fprintf(stderr, "example: gfxhost_create failed\n"); return 1; }
    uint32_t n = gfxhost_proc_count(inst);
    GfxhostProc init_proc = gfxhost_proc(inst, "nvnDeviceInitialize");
    printf("example: %u NVN procs, nvnDeviceInitialize %s\n", n, init_proc ? "found" : "MISSING");
    gfxhost_destroy(inst);
    return n > 0 && init_proc ? 0 : 1;
}
