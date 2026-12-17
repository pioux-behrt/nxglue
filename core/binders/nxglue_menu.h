// nxglue binder for the in-game menu: input-host's UI pad into gfx-host's menu (header only, compiled in the port's own
// file; CONTRACTS 8.3). Includes nxglue_inputhost.h and gfxhost_menu.h, the two siblings the menu joins.
// The route (input-host CONTRACTS 1.6, design 5.1): after every pad event, every key event that changed the menu's
// buttons, and every presented frame: inputhost_ui_state -> gfxhost_menu_pad (the chord: L3 + R3, Back + Start, the
// Start hold, Guide; the ini's menu_combo) -> inputhost_ui_result (what the game may have: nothing while the menu is
// up or while the port's own UI holds the controls). GFXHOST_MENU_EV_QUIT makes menu_quit true, and nxglue's loop
// runs the quit sequence ("menu"). The instance needs INPUTHOST_CFG_UI_GATE, or input-host does not wait for the menu.
// Text entry (gfx-host CONTRACTS §1.36, nxglue_text.h): each feed first hands input-host's typed text to an open
// on-screen keyboard; the tick sets focus TEXT while one is up; NXGLUE_MENU_TEXT_DEFINE gives the SDK rows' blocking call.
// Use: nxglue_inputhost_bind(&cfg.hooks); nxglue_menu_bind(&cfg.hooks, &menu_hooks or NULL); nxglue_init(&cfg); later,
// when they exist, nxglue_inputhost_set(ih) and nxglue_menu_set(gfxhost_inst). Feeds are serialised by one lock
// (events come on the main thread, frames on the presenting one). The port's earlier menu_quit is still asked.
// SPDX-License-Identifier: MIT
#pragma once
#include "nxglue_inputhost.h"
#include "gfxhost_menu.h"
#include "nxglue_text.h"

// The port's side, all optional (NULL: none). Both run on the feeding thread, inside the feed lock: keep them short.
typedef struct NxglueMenuHooks {
    uint32_t size;                                   // sizeof(NxglueMenuHooks)
    uint32_t reserved;                               // 0
    void (*events)(void *ctx, uint32_t events);      // GFXHOST_MENU_EV_* of one feed, when nonzero (opened: pause;
                                                     // closed: save the ini)
    bool (*captured)(void *ctx);                     // true: the port's own UI (a name entry, an ImGui page) has the
                                                     // controls, the game gets none
} NxglueMenuHooks;

#define NXGLUE_MENU_BITS 0x37FFFu   // (positions 0-14 and the two triggers: the bits gfx-host's menu pad has)
typedef struct NxglueMenuState {
    SDL_Mutex *mu;
    void *inst;                  // struct GfxhostInstance * (SDL_SetAtomicPointer)
    SDL_AtomicInt quit, open, masked;
    uint32_t last_fed;
    NxglueMenuHooks hooks;
    bool (*prev_menu_quit)(void *ctx);
    void *ctx;                   // (the hooks' ctx of the last feed: the keyboard's pump feeds with it)
} NxglueMenuState;
static inline NxglueMenuState *nxglue_menu__s(void) { static NxglueMenuState s; return &s; }
static inline void nxglue_menu_set(struct GfxhostInstance *inst) { SDL_SetAtomicPointer(&nxglue_menu__s()->inst, inst); }
static inline bool nxglue_menu_open(void) { return SDL_GetAtomicInt(&nxglue_menu__s()->open) != 0; }       // the menu is up
static inline bool nxglue_menu_masked(void) { return SDL_GetAtomicInt(&nxglue_menu__s()->masked) != 0; }   // the game gets no input

static inline void nxglue_menu__feed_locked(void *ctx, bool changed_only) {
    NxglueMenuState *m = nxglue_menu__s();
    InputhostInstance *ih = nxglue_inputhost_instance();
    InputhostPadState ui;
    memset(&ui, 0, sizeof ui);
    ui.size = sizeof ui;
    if (!ih) return;
    m->ctx = ctx;
    nxglue_text_pump(ih, (struct GfxhostInstance *)SDL_GetAtomicPointer(&m->inst));   // (typed text into an open keyboard)
    if (inputhost_ui_state(ih, &ui) != INPUTHOST_OK) return;
    if (changed_only && (ui.buttons & NXGLUE_MENU_BITS) == m->last_fed) return;
    GfxhostPadState in;
    GfxhostMenuOut o;
    memset(&in, 0, sizeof in), memset(&o, 0, sizeof o);
    in.size = sizeof in, in.buttons = ui.buttons & NXGLUE_MENU_BITS, in.lx = ui.lx, in.ly = ui.ly, in.rx = ui.rx, in.ry = ui.ry;
    o.size = sizeof o;
    struct GfxhostInstance *inst = (struct GfxhostInstance *)SDL_GetAtomicPointer(&m->inst);
    if (!inst || gfxhost_menu_pad(inst, &in, &o) != 0) o.game = in, o.open = o.mask_game = 0, o.events = 0;   // (no menu: pass through)
    if (o.events & GFXHOST_MENU_EV_QUIT) SDL_SetAtomicInt(&m->quit, 1);
    if (o.events && m->hooks.events) m->hooks.events(ctx, o.events);
    bool mask = o.mask_game || (m->hooks.captured && m->hooks.captured(ctx));
    InputhostPadState game;
    memset(&game, 0, sizeof game);
    game.size = sizeof game, game.buttons = o.game.buttons, game.lx = o.game.lx, game.ly = o.game.ly, game.rx = o.game.rx,
    game.ry = o.game.ry, game.lt = ui.lt, game.rt = ui.rt;
    inputhost_ui_result(ih, &game, (mask ? (uint32_t)INPUTHOST_UI_MASK_GAME : 0u) | (o.open ? (uint32_t)INPUTHOST_UI_OPEN : 0u));
    SDL_SetAtomicInt(&m->open, o.open != 0), SDL_SetAtomicInt(&m->masked, mask);
    m->last_fed = ui.buttons & NXGLUE_MENU_BITS;
}
static inline void nxglue_menu__feed(void *ctx, bool changed_only) {
    NxglueMenuState *m = nxglue_menu__s();
    SDL_LockMutex(m->mu);
    nxglue_menu__feed_locked(ctx, changed_only);
    SDL_UnlockMutex(m->mu);
}
// Feed once more now (the port changed something the menu shows). Any thread.
static inline void nxglue_menu_feed(void *ctx) { nxglue_menu__feed(ctx, false); }
static inline bool nxglue_menu__quit(void *ctx) {
    NxglueMenuState *m = nxglue_menu__s();
    return SDL_GetAtomicInt(&m->quit) != 0 || (m->prev_menu_quit && m->prev_menu_quit(ctx));
}

static inline bool nxglue_menu__text_up(void *ctx) {
    (void)ctx;
    return gfxhost_text_poll((struct GfxhostInstance *)SDL_GetAtomicPointer(&nxglue_menu__s()->inst), NULL) == GFXHOST_TEXT_OPEN;
}
// The on-screen keyboard's pump (gfxhost_text_run, on the waiting thread): the pad and the typed text, about every 16 ms
static inline void nxglue_menu__text_pump(void *ctx) { (void)ctx; nxglue_menu__feed(nxglue_menu__s()->ctx, false); }
// A blocking keyboard on this thread with the pad and the text routed (the SDK rows' call, nxglue_text.h): define
// NXGLUE_MENU_TEXT_DEFINE in the one file that includes this header to give nxglue_text_entry_plain.
#ifdef NXGLUE_MENU_TEXT_DEFINE
NXGLUE_TEXT_ENTRY_DEFINE((struct GfxhostInstance *)SDL_GetAtomicPointer(&nxglue_menu__s()->inst), nxglue_menu__text_pump)
#endif

// After nxglue_inputhost_bind (it wraps the input binder's hooks). Sets menu_quit. menu: copied (NULL: none).
// false: the lock could not be made (SDL_GetError()). A second call changes nothing.
static inline bool nxglue_menu_bind(NxglueHooks *h, const NxglueMenuHooks *menu) {
    NxglueMenuState *m = nxglue_menu__s();
    if (m->mu) return true;
    if (!(m->mu = SDL_CreateMutex())) return false;
    memset(&m->hooks, 0, sizeof m->hooks);
    if (menu) memcpy(&m->hooks, menu, menu->size < sizeof m->hooks ? menu->size : sizeof m->hooks);
    if (h->menu_quit != nxglue_menu__quit) m->prev_menu_quit = h->menu_quit;
    h->menu_quit = nxglue_menu__quit;
    nxglue_inputhost__s()->feed = nxglue_menu__feed;
    nxglue_inputhost__s()->text_up = nxglue_menu__text_up;   // (tick: focus TEXT while a keyboard is up)
    return true;
}
