// gfx-host: the quick picker (CONTRACTS §1.44, r80 PROPOSED, HOST_ABI 36): a controller-first item picker drawn by the
// library over the game, for a port whose game has a long list the player picks from often (echoes, weapons, a bag).
// Two faces: a ring of up to 8 favourites picked with a stick (hold the hotkey, point, release) and the full list
// (favourites, recently used, sort orders, a letter filter, typed search). The port supplies the items (a callback the
// library calls each time the picker opens) and what a pick does (a callback); the library keeps the favourites and the
// recent list and hands them back to save. One picker per process. No game pause.
// The pad reaches it through gfxhost_menu_pad (as the on-screen keyboard, gfxhost_text.h): while it is up that call hands
// the game nothing; the in-game menu and an open keyboard come first.
// Includable next to either gfxhost.h (stage A) or gfxhost_next.h (forward declarations only), like gfxhost_menu.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_PICKER_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_PICKER_EXPORT
#endif
#ifdef __cplusplus
extern "C" {
#endif
struct GfxhostInstance;

#define GFXHOST_PICKER_RING 0u          // the ring: favourites (then recent, then the list's first items) around the centre
#define GFXHOST_PICKER_LIST 1u          // the full list
#define GFXHOST_PICKER_MAX_ITEMS 512u
#define GFXHOST_PICKER_MAX_SLOTS 8u     // ring slots (and favourites)
#define GFXHOST_PICKER_MAX_RECENT 8u
#define GFXHOST_PICKER_LABEL 40u        // bytes of a label, NUL included (printable ASCII shown; others as '?')

// item flags
#define GFXHOST_PICKER_ITEM_OFF 1u      // shown greyed ("-" mark), not pickable (an echo the game says cannot be used now)

typedef struct GfxhostPickerItem {
    uint32_t size;                      // sizeof(GfxhostPickerItem) (the library fills items of its own size)
    int32_t id;                         // the port's id (favourites and recent are kept by id)
    uint32_t flags;                     // GFXHOST_PICKER_ITEM_*
    int32_t order;                      // the game's own order (the "Game" sort: lowest first; ties by list position)
    int32_t cost;                       // a number shown right of the label and the "Cost" sort; < 0: none
    char label[GFXHOST_PICKER_LABEL];
} GfxhostPickerItem;

typedef struct GfxhostPickerSpec {
    uint32_t size;                      // sizeof(GfxhostPickerSpec)
    const char *title;                  // "Echoes" (at most 24 characters shown); NULL: "Pick"
    uint32_t hotkey;                    // GFXHOST_PAD_* chord (gfxhost_menu.h) that opens it while the menu is closed;
                                        // 0: only gfxhost_picker_open. Held past 250 ms: the ring, and releasing it picks
                                        // the pointed slot; a tap opens the list (the face in `face` if it is LIST)
    uint32_t face;                      // GFXHOST_PICKER_RING / _LIST: what a hold of the hotkey opens
    uint32_t slots;                     // ring slots, 4..8 (0: 8)
    // Fills out[0..max) and returns how many (at most max = GFXHOST_PICKER_MAX_ITEMS). Called at each open, on the thread
    // of gfxhost_menu_pad under the menu's lock (must not call gfxhost_menu_* / gfxhost_picker_*). 0 items: not opened.
    uint32_t (*items)(void *ctx, GfxhostPickerItem *out, uint32_t max);
    // A pick: called once, same thread and lock, after the picker closed (the game gets no input until every button is up)
    void (*select)(void *ctx, int32_t id);
    // The favourites or the recent list changed (ids, favourites in ring order, recent newest first): persist them.
    // Same thread and lock. NULL: not saved.
    void (*saved)(void *ctx, const int32_t *favs, uint32_t nfav, const int32_t *recent, uint32_t nrecent);
    void *ctx;
    const int32_t *favs;                // the saved favourites to start from (copied; at most `slots`); NULL: none
    uint32_t nfav;
    const int32_t *recent;              // the saved recent list (copied; at most GFXHOST_PICKER_MAX_RECENT); NULL: none
    uint32_t nrecent;
} GfxhostPickerSpec;

// In GfxhostMenuOut.events (gfxhost_menu.h): the picker closed with a pick since the previous gfxhost_menu_pad
#define GFXHOST_MENU_EV_PICKED 32u

// Register (or replace) the process's picker. Copied (title, the saved lists); the callbacks and ctx are kept. Any
// thread but a picker callback. Returns GFXHOST_OK or GFXHOST_E_INVALID (0x100: spec NULL, size too small, items or select
// NULL, face unknown, slots 1..3 or above 8). spec NULL with nothing registered: GFXHOST_E_INVALID; an open picker
// closes when it is replaced.
GFXHOST_PICKER_EXPORT uint32_t gfxhost_picker_register(struct GfxhostInstance *inst, const GfxhostPickerSpec *spec);
// Remove it (the hotkey stops; an open picker closes, nothing picked). GFXHOST_OK or GFXHOST_E_NOT_FOUND (0x108: none).
GFXHOST_PICKER_EXPORT uint32_t gfxhost_picker_unregister(struct GfxhostInstance *inst);
// Open it in a face (a keyboard key the port binds, a test) at the next gfxhost_menu_pad (where the items callback
// runs; with the menu up or no items it does not open, and the request is dropped). Any thread but a picker callback.
// GFXHOST_OK, GFXHOST_E_INVALID (face unknown), GFXHOST_E_NOT_FOUND (none registered) or GFXHOST_E_BUSY (0x10B: it is
// up, or an open is already pending).
GFXHOST_PICKER_EXPORT uint32_t gfxhost_picker_open(struct GfxhostInstance *inst, uint32_t face);
// Typed search (a keyboard's text while the list is up): UTF-8 appended to the search ("\b" deletes one character,
// "\x1b" clears it, "\r" / "\n" pick the cursor's item at the next gfxhost_menu_pad); the list shows the items whose label holds it (any case).
// GFXHOST_OK, GFXHOST_E_INVALID (NULL) or GFXHOST_E_NOT_FOUND (the list is not up: dropped).
GFXHOST_PICKER_EXPORT uint32_t gfxhost_picker_search(struct GfxhostInstance *inst, const char *utf8);

#ifdef __cplusplus
}
#endif
