// SPDX-License-Identifier: MIT
// gfxhost_quit in the B2 library (HOST_ABI 18, CONTRACTS r47 §1.24). The B2 library has no process-wide backend: its
// instances end through gfxhost_destroy, so the call has nothing more to stop here. It exists so the B2 library defines
// every call gfxhost_next.h declares (symcheck --complete); the stage-A core (src/nvn/quit.c) does the real work.
#include "api.h"

struct GfxhostInstance;
void gfxhost_quit(struct GfxhostInstance *inst) { (void)inst; }
