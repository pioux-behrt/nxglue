// gfx-host: the setup / loading screen (CONTRACTS §1.21, r39, HOST_ABI 15: a minor step, new calls only). Shown before
// the game boots, only when the game cannot start yet: the player's own dump is missing or incomplete, or the game code
// built from it is missing or stale (the port's build hook then runs, with a progress screen), or that build failed.
// Ready: no screen at all and no window touched. Plain text rows drawn by the library into the port's window (the
// debug HUD's text box, as the in-game menu); the port pumps its own events and hands in the menu's pad bits and a few
// keys. The library has generic text only: the game's name, title id, version, sizes, paths and layout lines come
// from the port. The dump check and the build are the port's callbacks (the check can use sys-host's dump helper).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "gfxhost_menu.h"   // (GfxhostPadState, GFXHOST_PAD_*, GFXHOST_SO_EXPORT)

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// ---- states (gfxhost_setup_check's result, on_state's argument, gfxhost_setup_run's result: READY or QUIT)
#define GFXHOST_SETUP_READY       0u   // everything there: start the game (no screen was shown)
#define GFXHOST_SETUP_MISSING     1u   // the dump is missing or incomplete (GfxhostSetupCheck.dump says what)
#define GFXHOST_SETUP_NEED_BUILD  2u   // the dump is fine, the game code is missing or stale and the port can build it
#define GFXHOST_SETUP_BUILDING    3u   // the port's build hook runs (the loading screen)
#define GFXHOST_SETUP_FAILED      4u   // the build hook failed (the error screen names the log)
#define GFXHOST_SETUP_NO_BUILDER  5u   // the game code is missing or stale and this build of the port has no build hook
#define GFXHOST_SETUP_QUIT        6u   // the player quit, or the window was closed: the port ends without the game

// ---- what the port's check found (GfxhostSetupCheck.dump bits; 0: the dump is complete)
#define GFXHOST_SETUP_DUMP_NO_DIR       0x001u  // the data folder itself is not there
#define GFXHOST_SETUP_DUMP_NO_EXEFS     0x002u  // no exefs/ folder
#define GFXHOST_SETUP_DUMP_NO_MAIN      0x004u  // exefs/ without main (or main is not an executable)
#define GFXHOST_SETUP_DUMP_EXEFS_PART   0x008u  // exefs/ without a part the game needs (main.npdm, sdk, ...: .note names it)
#define GFXHOST_SETUP_DUMP_NO_ROMFS     0x010u  // no romfs/ folder
#define GFXHOST_SETUP_DUMP_ROMFS_SMALL  0x020u  // the romfs is smaller than the port's floor (half copied, or an update only)
#define GFXHOST_SETUP_DUMP_TITLE        0x040u  // another game (title id)
#define GFXHOST_SETUP_DUMP_VERSION      0x080u  // this game, another version (the executable's build id)
// (GfxhostSetupCheck.code)
#define GFXHOST_SETUP_CODE_OK           0u      // game code built for this version of the app
#define GFXHOST_SETUP_CODE_MISSING      1u      // none built yet
#define GFXHOST_SETUP_CODE_STALE        2u      // built for another version of the app (another GAMELIB_ID)

typedef struct GfxhostSetupCheck {
    uint32_t size;               // sizeof(GfxhostSetupCheck): set by the library before the check
    uint32_t dump;               // GFXHOST_SETUP_DUMP_* bits
    uint32_t code;               // GFXHOST_SETUP_CODE_*
    uint32_t reserved;           // 0
    uint64_t romfs_bytes;        // the romfs found (0: none, or not measured)
    char title_id[20];           // the title id found ("": not read)
    char version[24];            // the version found, as the port names it from the build id ("": unknown)
    char note[128];              // the port's own line for the screen ("": none), e.g. "exefs/sdk is missing"
} GfxhostSetupCheck;

// The build hook's side of the progress screen. progress: any thread, any time during the build; done of total units
// ("Building game code... done/total"; total 0: no count shown), permille: how far the whole build is, 0..1000, for
// the bar (< 0: done / total), step: a short text ("Recompiling the game code...", copied; NULL: keep the last one).
typedef struct GfxhostSetupBuildIo {
    uint32_t size;               // sizeof(GfxhostSetupBuildIo)
    uint32_t reserved;
    void (*progress)(const struct GfxhostSetupBuildIo *io, uint32_t done, uint32_t total, int32_t permille, const char *step);
    void *lib;                   // the library's: do not touch
} GfxhostSetupBuildIo;

// ---- input, as the port's poll hands it in
#define GFXHOST_SETUP_KEY_UP      0x01u  // keyboard, pressed since the last poll: Up arrow
#define GFXHOST_SETUP_KEY_DOWN    0x02u  // Down arrow
#define GFXHOST_SETUP_KEY_SELECT  0x04u  // Enter / Space: the cursor's action
#define GFXHOST_SETUP_KEY_RETRY   0x08u  // R / F5: check again (try the build again on the error screen)
#define GFXHOST_SETUP_KEY_PATH    0x10u  // P / Tab: show / hide the full folder paths
#define GFXHOST_SETUP_KEY_QUIT    0x20u  // Esc / Q: quit
#define GFXHOST_SETUP_KEY_BACK    0x40u  // Backspace: close the paths view
typedef struct GfxhostSetupInput {
    uint32_t size;               // sizeof(GfxhostSetupInput): set by the library
    uint32_t closed;             // 1: the window was closed (or the process was asked to end)
    uint32_t keys;               // GFXHOST_SETUP_KEY_* pressed since the last poll
    uint32_t reserved;
    GfxhostPadState pad;         // every controller's buttons held now, ORed (the menu's bits); sticks of any one
} GfxhostSetupInput;
// Pad: D-pad or left stick up / down move, EAST (Switch A) runs the cursor's action, SOUTH (Switch B) closes the paths
// view, L3 + R3 or Guide shows / hides the paths view (the menu chord), Back + Start quits. The build screen has
// nothing to select (A never stops a build): Back + Start or Esc quits there.

// ---- what the port supplies (all strings printable ASCII; copied at gfxhost_setup_run)
#define GFXHOST_SETUP_LAYOUT_LINES 6
#define GFXHOST_SETUP_F_NO_RESCAN  1u    // do not check again on its own every 5 s while the dump is missing
typedef struct GfxhostSetupPort {
    uint32_t size;               // sizeof(GfxhostSetupPort)
    uint32_t flags;              // GFXHOST_SETUP_F_*
    const char *game;            // the name the screen shows: "My Game" (at most 40 characters)
    const char *title_id;        // expected: "0100ABCD00002000"
    const char *version;         // expected: "1.2.0"
    uint64_t romfs_bytes;        // expected, about (shown in GB; 0: not shown)
    const char *data_dir;        // absolute: the folder exefs/ and romfs/ go into
    const char *layout[GFXHOST_SETUP_LAYOUT_LINES];   // the port's lines on what goes there (NULL ends; <= 56 chars each)
    const char *log_path;        // the log the build writes to: tailed on the progress screen, named on the error one
    void *ctx;
    // The dump and the game code, checked now (main thread; out zeroed, size set). Required.
    void (*check)(void *ctx, GfxhostSetupCheck *out);
    // The install-time build: blocks until done, on a thread of the library's. 0: built; anything else: failed, why
    // says why (one line). NULL: this port has no install-time build (stale code: GFXHOST_SETUP_NO_BUILDER).
    uint32_t (*build)(void *ctx, const GfxhostSetupBuildIo *io, char *why, size_t why_size);
    // The port's window and gfx-host's device in it (gfxhost_window_open), called once, only when a screen is
    // needed. Required. A window that is open already is fine.
    void (*open_window)(void *ctx);
    // Pump the port's events (main thread), about 30 times a second: in zeroed but size. Required.
    void (*poll)(void *ctx, GfxhostSetupInput *in);
    // Each state the screen enters (main thread), for the port's log or its own work. Optional.
    void (*on_state)(void *ctx, uint32_t state);
} GfxhostSetupPort;

// The port's check only, no window: GFXHOST_SETUP_READY, _MISSING, _NEED_BUILD or _NO_BUILDER (out may be NULL).
// GFXHOST_SETUP_QUIT for a port of a wrong size or without check.
GFXHOST_SO_EXPORT uint32_t gfxhost_setup_check(struct GfxhostInstance *inst, const GfxhostSetupPort *port,
                                               GfxhostSetupCheck *out);
// Before the game boots, on the main thread: the check; READY returns at once (no window, no frame). Otherwise the
// window is opened (open_window) and the screen runs until the game can start (READY: after a build that passed and a
// check that agrees, or after the player put the files there) or the player quits (QUIT). A build still running at a
// quit is left to the process's end. Not while the game runs. Test hooks: NXGLUE_DEBUG_SCRIPT=setup_script, NXGLUE_DEBUG_SHOT=setup_shots.
GFXHOST_SO_EXPORT uint32_t gfxhost_setup_run(struct GfxhostInstance *inst, const GfxhostSetupPort *port);

#ifdef __cplusplus
}
#endif
