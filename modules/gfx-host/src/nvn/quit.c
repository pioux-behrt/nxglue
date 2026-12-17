// SPDX-License-Identifier: MIT
// gfxhost_quit (HOST_ABI 18, CONTRACTS r47 §1.24): the core's backend_quit as a public call, so a port's loop (or nxglue's
// quit sequence, hook quit_backend) does not call the internal name.
#include "gfxhost_menu.h"   // (GFXHOST_SO_EXPORT; not gfxhost_next.h: it clashes with gfxhost.h, which rqueue.h pulls in)
#include "rqueue.h"
#include "text.h"

struct GfxhostInstance;
GFXHOST_SO_EXPORT void gfxhost_quit(struct GfxhostInstance *inst) {
    (void)inst;   // (the backend is process-wide; NULL is fine, also before gfxhost_create or after gfxhost_destroy)
    gfxhost__text_quit();   // (an open keyboard closes as cancelled: a guest waiting in gfxhost_text_run goes on)
    backend_quit();
}
