// nxglue: the shared port glue between a recompiled game and the host libraries. Stage 1: the SDL3
// window, the event loop on the main thread with a bounded drain, and the one quit sequence. CONTRACTS.md is the
// contract; this header and that file are all a test needs.
// The library core includes SDL3 only. It never includes a sibling library's header (gfx-host, sys-host, input-host):
// the port hands their entry points in as hooks, or includes one of the header-only binders (nxglue_gfxhost.h,
// nxglue_syshost.h, nxglue_inputhost.h), which are compiled in the port's own file.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "nxglue_abi.h"   // NXGLUE_ABI: the one library version (S2L F2); NxglueConfig.abi carries it
#define NXGLUE_VERSION_STRING "0.3.0-rc.1"   // the framework version (top-level VERSION; tools/version_sync.sh)
#define NXGLUE_HAS(s, T, field) ((s)->size >= offsetof(T, field) + sizeof(((T *)0)->field))

typedef enum NxglueErr {
    NXGLUE_OK = 0,
    NXGLUE_E_ARG = 1,        // NULL, a wrong size, or an abi that is not NXGLUE_ABI
    NXGLUE_E_STATE = 2,      // called in the wrong order (CONTRACTS 2)
    NXGLUE_E_SDL = 3,        // SDL failed: nxglue_error() has SDL's text
} NxglueErr;

// ---- hooks. Every hook is optional (NULL: skipped). ctx is NxglueConfig.ctx. Threads: CONTRACTS 3.
typedef struct NxglueHooks {
    uint32_t size;           // sizeof(NxglueHooks)
    uint32_t reserved;       // 0
    // -- asked every round of the loop and between drained events (main thread). Must be cheap and must not block.
    // A quit was asked for from outside (sys-host's flag: syshost_plat_quit_requested; the signal handlers are
    // sys-host's, nxglue installs none). Also read by nxglue_idle_pump.
    bool (*quit_requested)(void *ctx);
    // The in-game menu's Quit was confirmed (gfx-host: GFXHOST_MENU_EV_QUIT seen by whoever feeds gfxhost_menu_pad).
    bool (*menu_quit)(void *ctx);
    // Nonzero: nxglue_run returns this value (the port tears the game down and boots it again).
    int (*reboot_requested)(void *ctx);
    // -- events, main thread, in this order for each event (CONTRACTS 4.2):
    // 1. true: the event is dropped (scripted runs that ignore the user). Not asked for SDL_EVENT_QUIT.
    bool (*event_filter)(void *ctx, const SDL_Event *e);
    // 2. true: the menu / overlay UI took it; the next hooks do not see it.
    bool (*menu_event)(void *ctx, const SDL_Event *e);
    // 3. window and display events only (SDL_EVENT_WINDOW_* and SDL_EVENT_DISPLAY_*), after nxglue's own handling.
    void (*window_event)(void *ctx, const SDL_Event *e);
    // 4. every event that got here: the input layer (input-host: inputhost_sdl_event; it opens and closes the pads).
    void (*input_event)(void *ctx, const SDL_Event *e);
    // 5. after input_event for SDL_EVENT_GAMEPAD_ADDED (added true) and SDL_EVENT_GAMEPAD_REMOVED (false).
    void (*hotplug)(void *ctx, SDL_JoystickID which, bool added);
    // -- once at the top of every round and once before every event (main thread): periodic work (rumble refresh).
    void (*tick)(void *ctx, bool focused);
    // -- once at the end of every round (main thread): the port's own window requests (the menu's), after nxglue
    // applied a pending nxglue_request_fullscreen.
    void (*window_requests)(void *ctx, SDL_Window *window);
    // -- nxglue_presented() passes its count through, on the caller's thread (the presenting thread).
    void (*frame)(void *ctx, uint64_t frames);
    // -- the quit sequence (CONTRACTS 5), on the thread that called nxglue_quit, in this order:
    void (*quit_save)(void *ctx);           // settings to disk
    void (*quit_stop_outputs)(void *ctx);   // rumble off, audio stopped
    void (*quit_backend)(void *ctx);        // the graphics library's close (GPU idle, pipeline cache saved)
    // Ends the process and does not return (sys-host: syshost_plat_terminate). NULL: _exit(0). No atexit handlers
    // and no C++ static destructors may run after a quit: drivers crash in them.
    void (*terminate)(void);
    // One line, with its newline (NULL: stderr). Any thread.
    void (*log)(void *ctx, const char *line);
} NxglueHooks;

// ---- config (copied by nxglue_init; the string too)
typedef struct NxglueConfig {
    uint32_t size;           // sizeof(NxglueConfig)
    uint32_t abi;            // NXGLUE_ABI (nxglue_abi.h) the port was built against
    const char *app_name;    // the window's default title, the thread names
    uint32_t wait_ms;        // the round's one wait (0: 16)
    uint32_t drain_ms;       // the most time one round spends on queued events after the wait (0: 16)
    uint32_t quit_watchdog_ms;    // a quit sequence slower than this is cut short by terminate (0: 2000)
    uint32_t reserved;       // 0
    void *ctx;
    NxglueHooks hooks;
} NxglueConfig;

// ---- the window (given at nxglue_window_open: the port's settings are usually read after nxglue_init)
#define NXGLUE_WIN_HIDDEN       0x01u  // SDL_WINDOW_HIDDEN (headless runs with SDL's offscreen driver)
#define NXGLUE_WIN_FULLSCREEN   0x02u  // start fullscreen (ignored with HIDDEN)
#define NXGLUE_WIN_NO_ACTIVATE  0x04u  // do not take the focus when shown (scripted runs)
#define NXGLUE_WIN_NO_VULKAN    0x08u  // no SDL_WINDOW_VULKAN (tests on the dummy video driver)
#define NXGLUE_WIN_NO_GAMEPAD   0x10u  // do not start SDL's gamepad subsystem (the input layer starts it itself)
#define NXGLUE_WIN_EXCLUSIVE    0x20u  // fullscreen (at the start and every later toggle) takes the display's own mode
                                       // (exclusive fullscreen) instead of a borderless desktop-size window (the default)
typedef struct NxglueWindowConfig {
    uint32_t size;           // sizeof(NxglueWindowConfig)
    uint32_t flags;          // NXGLUE_WIN_*
    int32_t w, h;            // logical size (<= 0: 1280 x 720)
    const char *title;       // NULL: app_name
} NxglueWindowConfig;

// ---- lifecycle (CONTRACTS 2). One instance per process: the process has one main thread and one window.
NxglueErr nxglue_init(const NxglueConfig *cfg);            // any thread, once, before everything else
// The window (main thread, once; a second call is NXGLUE_OK and changes nothing). Starts SDL video (+ gamepad).
// win NULL: 1280 x 720, no flags.
NxglueErr nxglue_window_open(const NxglueWindowConfig *win);
SDL_Window *nxglue_window(void);                            // NULL before nxglue_window_open
const char *nxglue_error(void);                             // the last NXGLUE_E_SDL text ("" when none)
const char *nxglue_version_string(void);

// ---- the loop (main thread). Runs until a reboot is requested (returns reboot_requested's value) or a quit
// (does not return). nxglue_window_open must have succeeded.
int nxglue_run(void);
// While the port is busy on the main thread outside nxglue_run (teardown before a reboot, a long load): keeps the
// window alive. Handles at most drain_ms of queued events; a window close or quit_requested starts the quit.
void nxglue_idle_pump(void);

// ---- quit. Any thread, any time after nxglue_init (before it: nothing happens). Only the first call runs the
// sequence, and that call does not return; a later call returns at once. why: a short word for the log ("window closed", "menu", "signal", the port's own).
void nxglue_quit(const char *why);
bool nxglue_quitting(void);                                 // a quit sequence has started

// ---- window helpers
// Fullscreen on / off, asked from any thread (the menu's row); applied by the loop on the main thread.
void nxglue_request_fullscreen(bool on);
bool nxglue_focused(void);                                  // main thread
// The drawable size in pixels (any thread once the window is open). A fullscreen window within 2 pixels of the
// display's native mode gets exactly the native size (Wayland fractional scales round one row up: 2560x1601).
// Returns true when it changed SDL's answer.
bool nxglue_pixel_size(int *w, int *h);
double nxglue_refresh_hz(uint32_t *display);                // 60.0 when unknown
const char *const *nxglue_vk_instance_extensions(uint32_t *n);
bool nxglue_vk_create_surface(void *vk_instance, uint64_t *surface, const char **why);
bool nxglue_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why);
// The presenting thread reports each presented frame count: the frame hook runs on that thread.
void nxglue_presented(uint64_t frames);

// ---- counters (tests, diagnostics): any thread
typedef struct NxglueStats {
    uint32_t size;           // sizeof(NxglueStats): set by the caller
    uint32_t reserved;
    uint64_t rounds;         // loop rounds completed
    uint64_t events;         // events dispatched
    uint64_t drains_cut;     // rounds whose drain hit drain_ms with events still queued
    uint64_t max_round_ns;   // the longest round (wait + drain + checks)
} NxglueStats;
void nxglue_stats(NxglueStats *out);

#ifdef __cplusplus
}
#endif
