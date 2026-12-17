// core/port: the unit's hook rows (NxgluePort.hook_table, CONTRACTS core/port 6.9; core/rt nxglue_hookrows.h, CONTRACTS
// core/rt 16). The text is parsed at settings init (no guest needed: the gfx boot asks whether a row pins the game's
// DRS); the port's link installs the rows at kernel ready (NxgluePortLink.hooks_install, port.c h_on_boot).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "nxglue_hookrows.h"
#include "port_int.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)

static bool g_on;

int nxglue_port__hooks_add(const NxgluePort *p) {
    g_on = false;
    const char *t = p && NXGLUE_PORT_HAS(p, hook_table) ? p->hook_table : NULL;
    if (!t) { nxrt_hookrows_unload(); return 0; }
    int32_t rc = nxrt_hookrows_parse(t, strlen(t), "hooks.tsv");
    if (rc == NXRT_HOOKROWS_NONE) return 0;
    if (rc != NXRT_HOOKROWS_OK) { LOG("[hooks] the port's hook table was refused (%d): no hook rows\n", (int)rc); return -1; }
    g_on = true;
    return 0;
}
bool nxglue_port__hooks_on(void) { return g_on; }
bool nxglue_port__hooks_drs_lever(void) { return g_on && nxrt_hookrows_drs_lever(); }
