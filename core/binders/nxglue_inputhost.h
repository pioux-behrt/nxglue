// TRANSITIONAL (lib-rename S2L F10, owner lib-api-sdk-scope 12-06): an older port entry surface. core/port
// (nxglue_port.h) is the one port contract; this surface is frozen (fixes only, no new features, no new callers) and
// becomes private after the last port wave moves onto core/port. New port code calls core/port.
// nxglue binder for input-host (header only, compiled in the port's own file: libnxglue.a never includes an
// input-host header, CONTRACTS 1). Includes inputhost.h and its SDL3 back end, sdl/inputhost_sdl.h (-I<input-host>/include).
// It replaces the per-event input glue every port used to copy (CONTRACTS 8.2):
//   input_event        every event that reaches it goes to inputhost_sdl_event (the back end opens and closes the pads,
//                      any pad, hotplug). The back end is attached on the first event, on the loop's thread. An event
//                      the library consumed (a binding capture took the press) is not passed on; the others go to the
//                      port's own input_event, if it set one.
//   tick(focused)      input focus: GAME while the window has the focus, NONE when it lost it (the library stops the
//                      motors and withholds game input); TEXT while an on-screen keyboard is up (with nxglue_menu.h: SDL
//                      text input on, Return / Escape / Backspace are text, input-host rule 6b). A window that never had the focus (hidden test runs, a
//                      frontend that reports none) stays GAME, so a headless run's host script still reaches the game.
//   frame(frames)      inputhost_frame (timed rumble stops, host scripts), on the presenting thread.
//   quit_stop_outputs  inputhost_rumble_stop_all.
// A hook the port set before nxglue_inputhost_bind runs after the binder's part. nxglue_inputhost_bind goes before
// nxglue_init (nxglue copies the hooks there); the instance usually exists only later: nxglue_inputhost_set(ih), any
// thread. Until then the binder hands every event to the port's hook only. Include this header (or nxglue_menu.h)
// in one file of the port: the binder's state is that file's. No ABI of its own: it follows INPUTHOST_ABI.
// SPDX-License-Identifier: MIT
#pragma once
#include <string.h>
#include "nxglue.h"
#include "inputhost.h"
#include "sdl/inputhost_sdl.h"

typedef struct NxglueInputhostState {
    SDL_AtomicInt bound;
    void *ih;                    // InputhostInstance * (SDL_SetAtomicPointer: set from any thread)
    InputhostSdl *sdl;           // (loop thread only)
    bool attach_failed, ever_focused;
    int focus_was;               // 0: not set yet, 1: GAME, 2: NONE, 3: TEXT
    NxglueHooks prev;            // the port's hooks the binder wraps
    // nxglue_menu.h's feed (NULL without the menu binder): after a pad event, a key event (changed_only) and each frame
    void (*feed)(void *ctx, bool changed_only);
    // nxglue_menu.h (nxglue_text.h): true while an on-screen keyboard is up (NULL: never). tick then sets focus TEXT
    bool (*text_up)(void *ctx);
    bool text_on;                // (loop thread) SDL text input started for it
} NxglueInputhostState;
static inline NxglueInputhostState *nxglue_inputhost__s(void) { static NxglueInputhostState s; return &s; }
static inline InputhostInstance *nxglue_inputhost_instance(void) { return (InputhostInstance *)SDL_GetAtomicPointer(&nxglue_inputhost__s()->ih); }
static inline void nxglue_inputhost_set(InputhostInstance *ih) { SDL_SetAtomicPointer(&nxglue_inputhost__s()->ih, ih); }
// The attached back end (NULL before the first event, without an instance, or when inputhost_sdl_attach failed).
static inline InputhostSdl *nxglue_inputhost_sdl(void) { return nxglue_inputhost__s()->sdl; }

// SDL text input (keyboard text and the IME) on while up, off otherwise; *state: whether it is on (main thread).
static inline void nxglue_inputhost_text_input(bool up, bool *state) {
    if (up == *state) return;
    SDL_Window *w = nxglue_window();
    if (w) { if (up) SDL_StartTextInput(w); else SDL_StopTextInput(w); }
    *state = up;
}

static inline void nxglue_inputhost__log(void *ctx, const char *line) {
    NxglueInputhostState *s = nxglue_inputhost__s();
    if (s->prev.log) s->prev.log(ctx, line); else SDL_Log("%s", line);
}
// The back end, attached once on the loop's thread at the first tick or event with an instance: it adds the pads
// already connected. Not only on an event: SDL's start-up GAMEPAD_ADDED events may have gone to an earlier screen's
// own poll (the setup screens, 12-10), and a pad nobody opened sends none, so the first event could be the pad's unplug.
static inline void nxglue_inputhost__attach(void *ctx, InputhostInstance *ih) {
    NxglueInputhostState *s = nxglue_inputhost__s();
    if (!ih || s->sdl || s->attach_failed) return;
    if (inputhost_sdl_attach(ih, &s->sdl) != INPUTHOST_OK || !s->sdl) {
        s->attach_failed = true, s->sdl = NULL;
        nxglue_inputhost__log(ctx, "nxglue: inputhost_sdl_attach failed: no pads (keyboard only)\n");
    } else if (s->feed) s->feed(ctx, false);
}
static inline void nxglue_inputhost__event(void *ctx, const SDL_Event *e) {
    NxglueInputhostState *s = nxglue_inputhost__s();
    InputhostInstance *ih = nxglue_inputhost_instance();
    int consumed = 0;
    if (ih) {
        nxglue_inputhost__attach(ctx, ih);
        if (s->sdl) consumed = inputhost_sdl_event(s->sdl, e);
    }
    if (consumed) return;
    if (ih && s->feed) {
        switch (e->type) {
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT: s->feed(ctx, true); break;   // (text: the pump)
        case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_REMOVED: case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: s->feed(ctx, false); break;
        default: break;
        }
    }
    if (s->prev.input_event) s->prev.input_event(ctx, e);
}
static inline void nxglue_inputhost__tick(void *ctx, bool focused) {
    NxglueInputhostState *s = nxglue_inputhost__s();
    InputhostInstance *ih = nxglue_inputhost_instance();
    if (ih) {
        nxglue_inputhost__attach(ctx, ih);   // (the pads already connected, without waiting for an event)
        if (focused) s->ever_focused = true;
        bool game = focused || !s->ever_focused;
        bool text = game && s->text_up && s->text_up(ctx);   // (an on-screen keyboard: typed text, input-host rule 6b)
        int was = text ? 3 : game ? 1 : 2;
        if (s->focus_was != was) {
            nxglue_inputhost__log(ctx, text ? "nxglue: input focus text (the on-screen keyboard)\n" : game ? "nxglue: input focus game\n"
                                            : "nxglue: input focus none (the window lost the focus: motors stopped, game input withheld)\n");
            s->focus_was = was;
        }
        nxglue_inputhost_text_input(text, &s->text_on);
        inputhost_focus_set(ih, text ? INPUTHOST_FOCUS_TEXT : game ? INPUTHOST_FOCUS_GAME : INPUTHOST_FOCUS_NONE);
    }
    if (s->prev.tick) s->prev.tick(ctx, focused);
}
static inline void nxglue_inputhost__frame(void *ctx, uint64_t frames) {
    NxglueInputhostState *s = nxglue_inputhost__s();
    InputhostInstance *ih = nxglue_inputhost_instance();
    if (ih) {
        if (s->feed) s->feed(ctx, false);   // (once per presented frame: the menu's Start hold is timed from these)
        uint32_t f = inputhost_frame(ih, frames);
        if (s->feed && (f & INPUTHOST_FRAME_UI_CHANGED)) s->feed(ctx, false);   // (a host script moved the UI pad)
    }
    if (s->prev.frame) s->prev.frame(ctx, frames);
}
static inline void nxglue_inputhost__stop(void *ctx) {
    InputhostInstance *ih = nxglue_inputhost_instance();
    if (ih) inputhost_rumble_stop_all(ih);
    if (nxglue_inputhost__s()->prev.quit_stop_outputs) nxglue_inputhost__s()->prev.quit_stop_outputs(ctx);
}

// Sets input_event, tick, frame and quit_stop_outputs (the port's earlier ones run after the binder's part). A
// second call changes nothing.
static inline void nxglue_inputhost_bind(NxglueHooks *h) {
    NxglueInputhostState *s = nxglue_inputhost__s();
    if (SDL_GetAtomicInt(&s->bound)) return;
    s->prev = *h;
    h->input_event = nxglue_inputhost__event;
    h->tick = nxglue_inputhost__tick;
    h->frame = nxglue_inputhost__frame;
    h->quit_stop_outputs = nxglue_inputhost__stop;
    SDL_SetAtomicInt(&s->bound, 1);
}
