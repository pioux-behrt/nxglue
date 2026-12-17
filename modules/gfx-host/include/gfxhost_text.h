// gfx-host: text entry, the on-screen keyboard (CONTRACTS §1.36, r71, HOST_ABI 30). A modal keyboard drawn by the
// library over everything (the window image, the HUD, the menu), opened by the port or by an SDK row (the guest's
// nn::swkbd::ShowKeyboard) whether or not the menu is up. The pad reaches it through gfxhost_menu_pad (while it is up
// that call hands the game nothing and the menu chord does nothing); typed text (a keyboard, an IME, a test) through
// gfxhost_text_feed. One keyboard at a time per process. No game pause.
// Includable next to either gfxhost.h (stage A) or gfxhost_next.h (forward declarations only), like gfxhost_menu.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_TEXT_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_TEXT_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// flags
#define GFXHOST_TEXT_UPPER_FIRST 1u   // start on upper case for one letter (names)
#define GFXHOST_TEXT_ASCII       2u   // ASCII only: typed text outside 32..126 is dropped
#define GFXHOST_TEXT_DIGITS      4u   // digits only: the number pad, typed text other than 0-9 is dropped
#define GFXHOST_TEXT_SECRET      8u   // the text is shown as '*'

typedef struct GfxhostTextEntry {
    uint32_t size;                   // sizeof(GfxhostTextEntry)
    uint32_t flags;                  // GFXHOST_TEXT_*
    const char *title;               // "Name": at most 40 characters shown, printable ASCII (others show as '?'); NULL: "Text"
    const char *initial;             // UTF-8, the text to start from (NULL: ""); cut to max_chars, invalid bytes dropped
    uint32_t min_chars, max_chars;   // code points; OK is refused below min_chars; max 0: 64; at most 255 bytes in all
    // gfxhost_text_run only: called on the run's thread once per loop turn (about every 16 ms) before the state is read,
    // outside every library lock. A binder feeds the pad (gfxhost_menu_pad) and the typed text (gfxhost_text_feed)
    // here, since the game's own frames, which usually drive those feeds, stop while the guest waits. NULL: none.
    void (*pump)(void *ctx);
    void *pump_ctx;
} GfxhostTextEntry;

// states (gfxhost_text_poll, gfxhost_text_run)
#define GFXHOST_TEXT_OPEN      0u     // up: the player is typing
#define GFXHOST_TEXT_OK        1u     // closed with OK: text is the answer
#define GFXHOST_TEXT_CANCELLED 2u     // closed without an answer (B on an empty text, Esc, gfxhost_text_cancel, the quit
                                      // sequence): the caller keeps its initial text, as Switch titles do
typedef struct GfxhostTextResult {
    uint32_t size;                   // sizeof(GfxhostTextResult)
    uint32_t state;                  // GFXHOST_TEXT_*
    char text[256];                  // UTF-8, NUL-terminated: the text now (OPEN), the answer (OK), the initial (CANCELLED)
} GfxhostTextResult;

// In GfxhostMenuOut.events (gfxhost_menu.h): the keyboard closed (OK or cancelled) since the previous gfxhost_menu_pad.
#define GFXHOST_MENU_EV_TEXT_DONE 16u

// Open the keyboard. Copied (title, initial). Any thread. Returns GFXHOST_OK, GFXHOST_E_INVALID (0x100: e NULL, a size
// too small, min_chars > max_chars, max_chars over 255) or GFXHOST_E_BUSY (0x10B: a keyboard is up). After the quit
// sequence started (gfxhost_quit) it opens closed: the state is CANCELLED at once.
GFXHOST_TEXT_EXPORT uint32_t gfxhost_text_open(struct GfxhostInstance *inst, const GfxhostTextEntry *e);
// The state now, and with out (may be NULL; out->size at least sizeof) the text. Any thread. Returns the state
// (GFXHOST_TEXT_OPEN / OK / CANCELLED: the last keyboard's until the next open), GFXHOST_E_NOT_FOUND (0x108: no
// keyboard was opened yet) or GFXHOST_E_INVALID (out's size too small).
GFXHOST_TEXT_EXPORT uint32_t gfxhost_text_poll(struct GfxhostInstance *inst, GfxhostTextResult *out);
// Typed text in, UTF-8 (a binder feeds input-host's text queue here; a test its own). Control characters act as keys:
// "\b" Backspace (deletes before the cursor), "\r" or "\n" OK, "\x1b" (Esc) cancel, "\x7f" Delete (after the cursor);
// other control characters are dropped, as are invalid bytes and what the flags or max_chars refuse. Any thread.
// Returns GFXHOST_OK, GFXHOST_E_INVALID (NULL) or GFXHOST_E_NOT_FOUND (no keyboard is up: the text is dropped).
GFXHOST_TEXT_EXPORT uint32_t gfxhost_text_feed(struct GfxhostInstance *inst, const char *utf8);
// Close the keyboard as CANCELLED. Any thread. GFXHOST_OK or GFXHOST_E_NOT_FOUND (none is up).
GFXHOST_TEXT_EXPORT uint32_t gfxhost_text_cancel(struct GfxhostInstance *inst);
// The blocking form, for a guest call on the game's thread (ShowKeyboard blocks the caller): opens, then until the
// player finishes runs e->pump and, while the game presents nothing itself (100 ms without a frame), presents the last
// game image again (about 60 times a second) so the keyboard is drawn and the window stays alive; returns the state
// (GFXHOST_TEXT_OK or GFXHOST_TEXT_CANCELLED) with out filled. The quit sequence ends the wait with CANCELLED. Returns
// GFXHOST_E_INVALID (as open, or out NULL / too small), GFXHOST_E_BUSY (as open) or GFXHOST_E_WRONG_LANE (0x10D: called
// from inside gfxhost_menu_pad, a menu row's callback, or on the library's render thread: it would wait on itself).
GFXHOST_TEXT_EXPORT uint32_t gfxhost_text_run(struct GfxhostInstance *inst, const GfxhostTextEntry *e, GfxhostTextResult *out);

#ifdef __cplusplus
}
#endif
