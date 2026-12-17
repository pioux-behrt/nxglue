// nxglue: the event loop (main thread). SPDX-License-Identifier: MIT
#include "nxglue_int.h"

static bool ev_wait(SDL_Event *e, uint32_t ms) {
    NxglueState *s = &nxglue__s;
    return s->have_src ? s->src.wait(s->src.u, e, ms) : SDL_WaitEventTimeout(e, (Sint32)ms);
}
static bool ev_poll(SDL_Event *e) {
    NxglueState *s = &nxglue__s;
    return s->have_src ? s->src.poll(s->src.u, e) : SDL_PollEvent(e);
}
static bool quit_asked(void) { return H.quit_requested && H.quit_requested(CTX); }
bool nxglue_focused(void) {
    return nxglue__s.window && (SDL_GetWindowFlags(nxglue__s.window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}
static bool is_window_event(uint32_t t) {
    return (t >= SDL_EVENT_WINDOW_FIRST && t <= SDL_EVENT_WINDOW_LAST) || (t >= SDL_EVENT_DISPLAY_FIRST && t <= SDL_EVENT_DISPLAY_LAST);
}

// One event through the hooks, in the order of CONTRACTS 4.2
static void dispatch(const SDL_Event *e) {
    atomic_fetch_add(&nxglue__s.events, 1);
    if (H.tick) H.tick(CTX, nxglue_focused());
    if (e->type == SDL_EVENT_QUIT) { nxglue_quit("window closed"); return; }
    if (H.event_filter && H.event_filter(CTX, e)) return;
    if (H.menu_event && H.menu_event(CTX, e)) return;
    if (H.window_event && is_window_event(e->type)) H.window_event(CTX, e);
    if (H.input_event) H.input_event(CTX, e);
    if (H.hotplug && (e->type == SDL_EVENT_GAMEPAD_ADDED || e->type == SDL_EVENT_GAMEPAD_REMOVED))
        H.hotplug(CTX, e->gdevice.which, e->type == SDL_EVENT_GAMEPAD_ADDED);
}

// The bounded drain. Never "while there are events": a pad that streams reports (a DS4 sends about 250 a second,
// stick noise included) keeps the queue non-empty for ever, and nothing after the drain would run (2026-11-16: SIGINT
// did nothing in eight ports). So: handle `got` and what is queued behind it for at most drain_ms, and stop at once
// when a quit was asked for. Returns true when it stopped with events possibly still queued.
static bool drain(SDL_Event *e, bool got) {
    const uint64_t end = nxglue__now() + (uint64_t)nxglue__s.cfg.drain_ms * 1000000ull;
    while (got) {
        dispatch(e);
        if (quit_asked() || nxglue_quitting()) return true;
        if (nxglue__now() >= end) { atomic_fetch_add(&nxglue__s.drains_cut, 1); return true; }
        got = ev_poll(e);
    }
    return false;
}

static void apply_window_requests(void) {
    NxglueState *s = &nxglue__s;
    int fs = atomic_exchange(&s->fullscreen_req, -1);
    if (fs >= 0 && s->window && !(s->window_flags & NXGLUE_WIN_HIDDEN)) {
        bool is = (SDL_GetWindowFlags(s->window) & SDL_WINDOW_FULLSCREEN) != 0;
        if (is != (fs != 0) && !SDL_SetWindowFullscreen(s->window, fs != 0))
            nxglue__log("[nxglue] fullscreen %d: %s\n", fs, SDL_GetError());
    }
    if (H.window_requests) H.window_requests(CTX, s->window);
}

int nxglue_run(void) {
    NxglueState *s = &nxglue__s;
    if (!s->inited || (!s->window && !s->no_window)) {
        nxglue__log("[nxglue] nxglue_run before nxglue_init / nxglue_window_open\n");
        return -1;
    }
    for (;;) {
        int reboot = H.reboot_requested ? H.reboot_requested(CTX) : 0;
        if (reboot) return reboot;
        uint64_t t0 = nxglue__now();
        if (H.tick) H.tick(CTX, nxglue_focused());
        SDL_Event e;
        bool got = ev_wait(&e, s->cfg.wait_ms);
        drain(&e, got);
        // the checks a full queue must never starve: the menu's Quit, the outside quit flag, window requests
        if (H.menu_quit && H.menu_quit(CTX)) {
            nxglue__log("quit from the menu\n");
            nxglue_quit("menu");
        }
        if (quit_asked()) nxglue_quit("signal");
        apply_window_requests();
        uint64_t dt = nxglue__now() - t0;
        if (dt > atomic_load(&s->max_round_ns)) atomic_store(&s->max_round_ns, dt);
        atomic_fetch_add(&s->rounds, 1);
    }
}

void nxglue_idle_pump(void) {
    NxglueState *s = &nxglue__s;
    if (!s->inited) return;
    const uint64_t end = nxglue__now() + (uint64_t)s->cfg.drain_ms * 1000000ull;
    SDL_Event e;
    // (events are not given to the input or menu hooks here: the game is not running)
    while (!quit_asked() && ev_poll(&e)) {
        if (e.type == SDL_EVENT_QUIT) nxglue_quit("window closed");
        if (nxglue__now() >= end) break;
    }
    if (quit_asked()) nxglue_quit("signal");
}

void nxglue_request_fullscreen(bool on) { atomic_store(&nxglue__s.fullscreen_req, on ? 1 : 0); }
void nxglue_presented(uint64_t frames) {
    if (nxglue__s.inited && H.frame) H.frame(CTX, frames);
}
