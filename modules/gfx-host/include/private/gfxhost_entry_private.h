// gfx-host calls only the library itself makes (core/port's default window: the Effects page): not in the SDK bundle
// (tools/sdk/mksdk.sh ships modules/gfx-host/include/*.h, not this folder), so a port never reaches them (proposal
// multi/20261209-rebuild-unused-delete, group G: no port caller). SPDX-License-Identifier: MIT
#pragma once
#include "gfxhost_menu.h"
#include "gfxhost_passes.h"
#ifdef __cplusplus
extern "C" {
#endif
// A page of n rows (at most 24), after the pages added before it and before the library's own (Display, Performance,
// Controls, Debug). Everything is copied except ctx and value. The callbacks run on the thread of gfxhost_menu_pad,
// under the menu's lock: they must not call gfxhost_menu_*. Returns 0, GFXHOST_E_INVALID (NULL title / rows, a row of a
// wrong size or type, a CHOICE without choices, a RANGE with max < min) or GFXHOST_E_LIMIT (0x113: more than 12
// pages or 24 rows).
GFXHOST_SO_EXPORT uint32_t gfxhost_menu_add_page(struct GfxhostInstance *inst, const char *title, const GfxhostMenuRow *rows, uint32_t n);
// The player's saved choices (the gfxhost_pass_effects() form), after gfxhost_pass_set_rules; NXGLUE_DEBUG_TUNE=pass_effects
// in the environment wins. Returns the number of labels set.
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_set_effects(struct GfxhostInstance *inst, const char *effects);
// One GFXHOST_MENU_TOGGLE row per rule label (On = the game's effect is drawn), at most cap, in the rules file's order;
// get / set are the library's (live: the next draw of the pass follows), apply is NULL: a port that persists sets its
// own apply on the copies and saves gfxhost_pass_effects(). Returns the number of rows (0: no rules file or no rules).
// The rows' strings belong to the library and live for the process.
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_rows(struct GfxhostInstance *inst, GfxhostMenuRow *rows, uint32_t cap);
#ifdef __cplusplus
}
#endif
