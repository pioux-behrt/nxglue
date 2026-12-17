// gfx-host: the library's settings as settings-descriptor lists (CONTRACTS §1.20, r36, HOST_ABI 12; settings_desc.h
// v1). One list today, [video]: render scale, upscaler, anti-aliasing, Vsync, GPU, frame rate cap, the HUD and its
// size (player), plus the advanced / debug rows src/settings/settings.tsv marks. A port's config code walks the static
// list before create (ini parsing, --list-settings), sets the resolved values on the instance list after create, and
// hands a wrapped copy to the menu (gfxhost_menu_add_settings, gfxhost_menu.h). A port that never calls these gets
// the v0.2.1 behaviour unchanged: its own values through GfxhostHost.option and the menu's bound rows.
// Built into the stage-A core (libgfxhost.a), like the menu. Includable next to gfxhost.h or gfxhost_next.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
// libgfxhost.so.0 is built with hidden visibility: these calls are exported like the stage-A ones.
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_SO_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_SO_EXPORT
#endif
#include "settings_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// The static lists: items only, ctx and every callback NULL. Valid without an instance, from load to process end.
// *list_count (when not NULL) = the number of lists (1). Never NULL.
GFXHOST_SO_EXPORT const SetdescList *gfxhost_settings_static(uint32_t *list_count);

// The instance lists, with callbacks: out[0 .. min(cap, *n) - 1] = pointers to them, *n = the number of lists (1).
// cap 0 asks for the count. Returns 0 (GFXHOST_OK), or GFXHOST_E_INVALID (0x100: n NULL, or out NULL with cap > 0).
// After the first successful call the library holds render scale, upscaler and anti-aliasing itself: its stored
// values replace what GfxhostHost.option returns for GFXHOST_OPT_RES_MODE / _UPSCALER / _ANTIALIAS (the port stops
// owning them). One set of values per process (inst may be NULL), like the menu and the HUD.
GFXHOST_SO_EXPORT uint32_t gfxhost_settings_lists(struct GfxhostInstance *inst, const SetdescList **out, uint32_t cap, uint32_t *n);

#ifdef __cplusplus
}
#endif
