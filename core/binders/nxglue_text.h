// nxglue binder for text entry, the on-screen keyboard: input-host's text queue into gfx-host's keyboard
// (modules/gfx-host/include/gfxhost_text.h, gfx-host CONTRACTS §1.36; input-host CONTRACTS rule 6b). Header only,
// compiled in the port's own file (CONTRACTS 8.6). nxglue_menu.h includes it and does all of this itself; a port that
// still feeds gfxhost_menu_pad from its own glue uses the pieces directly:
//   - nxglue_text_pump(ih, inst) in its feed, before anything else (any thread): the typed text (SDL text, Return,
//     Escape, Backspace, Delete as control characters) goes to the open keyboard;
//   - nxglue_text_focus(inst, game_focused, &state) in its main-thread tick instead of its own GAME / NONE choice: TEXT
//     while a keyboard is up (SDL text input started, IME included), GAME / NONE otherwise;
//   - NXGLUE_TEXT_ENTRY_DEFINE(inst_expr, pump_fn) in one file: nxglue_text_entry_plain, the call the SDK rows make
//     (core/rt/binders/nxglue_rt_swkbd.h), as gfxhost_text_run with the port's pump (its feed, once per turn).
// No ABI of its own: it follows HOST_ABI 30 and INPUTHOST_ABI.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "nxglue_inputhost.h"
#include "gfxhost_menu.h"
#include "gfxhost_text.h"

// The typed text queued since the last call into the open keyboard. Any thread. true while a keyboard is up (the text
// queue is left alone otherwise).
static inline bool nxglue_text_pump(InputhostInstance *ih, struct GfxhostInstance *inst) {
    if (!ih || gfxhost_text_poll(inst, NULL) != GFXHOST_TEXT_OPEN) return false;
    char t[64];
    while (inputhost_text_next(ih, t, (int)sizeof t) == INPUTHOST_OK) gfxhost_text_feed(inst, t);
    return true;
}

// The input focus for this round (main thread, once per loop round): TEXT while a keyboard is up and the window has the
// focus, else GAME / NONE as game_focused says. Starts / stops SDL text input on a change (state: the port's, false at
// first). Returns the INPUTHOST_FOCUS_* to set.
static inline uint32_t nxglue_text_focus(struct GfxhostInstance *inst, bool game_focused, bool *state) {
    bool up = game_focused && gfxhost_text_poll(inst, NULL) == GFXHOST_TEXT_OPEN;
    nxglue_inputhost_text_input(up, state);
    return !game_focused ? (uint32_t)INPUTHOST_FOCUS_NONE : up ? (uint32_t)INPUTHOST_FOCUS_TEXT : (uint32_t)INPUTHOST_FOCUS_GAME;
}

// The SDK rows' entry point (core/rt/binders/nxglue_rt_swkbd.h declares it): a blocking keyboard on the calling (game)
// thread. title / initial as GfxhostTextEntry; out gets the answer (OK) or initial (otherwise), NUL-terminated.
// Returns GFXHOST_TEXT_OK, GFXHOST_TEXT_CANCELLED, or an GFXHOST_E_* (out = initial then).
uint32_t nxglue_text_entry_plain(const char *title, const char *initial, uint32_t min_chars, uint32_t max_chars, uint32_t flags,
                                 char *out, size_t cap);
#define NXGLUE_TEXT_ENTRY_DEFINE(INST, PUMP)                                                                          \
    uint32_t nxglue_text_entry_plain(const char *title, const char *initial, uint32_t min_chars, uint32_t max_chars, \
                                     uint32_t flags, char *out, size_t cap) {                                          \
        GfxhostTextEntry e;                                                                                            \
        memset(&e, 0, sizeof e);                                                                                       \
        e.size = sizeof e, e.flags = flags, e.title = title, e.initial = initial, e.min_chars = min_chars;             \
        e.max_chars = max_chars, e.pump = (PUMP), e.pump_ctx = NULL;                                                   \
        GfxhostTextResult r;                                                                                           \
        memset(&r, 0, sizeof r);                                                                                       \
        r.size = sizeof r;                                                                                             \
        uint32_t st = gfxhost_text_run((INST), &e, &r);                                                               \
        if (out && cap) snprintf(out, cap, "%s", st == GFXHOST_TEXT_OK || st == GFXHOST_TEXT_CANCELLED ? r.text : (initial ? initial : "")); \
        return st;                                                                                                     \
    }
