// TRANSITIONAL (lib-rename S2L F10, owner lib-api-sdk-scope 12-06): an older port entry surface. core/port
// (nxglue_port.h) is the one port contract; this surface is frozen (fixes only, no new features, no new callers) and
// becomes private after the last port wave moves onto core/port. New port code calls core/port.
// nxglue binder for sys-host's platform layer (header only, compiled in the port's own file: libnxglue.a never
// includes a sys-host header, CONTRACTS 1). Includes syshost_plat.h (SYSHOST_ABI 4: the platform layer, which lands
// in the monorepo as its first module series; until then this binder is checked against that branch's headers).
// The signal handlers and the quit flag are sys-host's (SYSHOST_PLAT_F_QUIT_HANDLER); nxglue only reads the flag,
// every round and between drained events, and ends the process through sys-host's terminate.
// Call nxglue_syshost_bind before nxglue_init (nxglue copies the hooks there). No ABI of its own: it follows SYSHOST_ABI.
// SPDX-License-Identifier: MIT
#pragma once
#include "nxglue.h"
#include "syshost_plat.h"

// The port's earlier quit_requested is kept and still asked (CONTRACTS 8: either one true is a quit; review F26, 11-21);
// a second bind changes nothing. terminate is sys-host's: both would end the process, so an earlier one cannot run
// after it (that exception is a CONTRACTS 8 text item).
typedef struct NxglueSyshostState { bool (*prev_quit)(void *ctx); } NxglueSyshostState;
static inline NxglueSyshostState *nxglue_syshost__s(void) { static NxglueSyshostState s; return &s; }
static inline bool nxglue_syshost__quit_requested(void *ctx) {
    if (syshost_plat_quit_requested() != 0) return true;
    bool (*prev)(void *) = nxglue_syshost__s()->prev_quit;
    return prev && prev(ctx);
}
// Sets the two hooks sys-host answers: quit_requested and terminate. The others stay as the port set them.
static inline void nxglue_syshost_bind(NxglueHooks *h) {
    if (h->quit_requested != nxglue_syshost__quit_requested) nxglue_syshost__s()->prev_quit = h->quit_requested;
    h->quit_requested = nxglue_syshost__quit_requested;
    h->terminate = syshost_plat_terminate;
}
