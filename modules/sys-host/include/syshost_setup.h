// sys-host: the first-launch setup engine (proposal prop/main/setup-engine, 2026-11-18;
// milestone S1). Headless: it walks the player through finding their own
// extracted game files, the build-time options and the build itself (phases with progress, cancel, resume after a
// crash), and fills a plain-data view that a screen library draws (gfx-host's screen view, through a binder the port
// compiles). It draws nothing, links no SDL and needs no instance. Not part of SYSHOST_ABI: its own version below.
//
// Design rules: the dump is always used where it is (fixed storage, SD card or USB alike: never
// copied); the build runs on this device only (no device pack yet); a `setup` settings flag marks the option rows.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)
#include "syshost_dump.h"
#include "settings_desc.h"

#if defined(_WIN32)
#  define SYSHOST_SETUP_API
#else
#  define SYSHOST_SETUP_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif


// ---- results (plain ints; 0 = success)
#define SYSHOST_SETUP_OK            0
#define SYSHOST_SETUP_E_INVALID    -1   // NULL, a size below the version-1 size, a bad table
#define SYSHOST_SETUP_E_NO_MEMORY  -3
#define SYSHOST_SETUP_E_UNSUPPORTED -4  // this OS has no engine yet (Windows: v0.4.0)
#define SYSHOST_SETUP_E_CANCELLED  -8   // a CALL phase saw io->cancelled()
#define SYSHOST_SETUP_E_FAILED     -9   // a CALL phase failed (why says what)

// ---- syshost_setup_check results (SyshostSetupReport.state)
#define SYSHOST_SETUP_READY        0u   // boot now: no window, no frame
#define SYSHOST_SETUP_NEED_SETUP   1u   // no dump chosen yet (first launch, or the journal is gone)
#define SYSHOST_SETUP_DUMP_GONE    2u   // the chosen folder is not there now (a USB stick or SD card out)
#define SYSHOST_SETUP_NEED_BUILD   3u   // the dump is fine; a phase has to run (a setting that feeds it changed)
#define SYSHOST_SETUP_RESUME       4u   // a run was interrupted (quit, crash, power): the journal says where
#define SYSHOST_SETUP_UPDATE       5u   // the game code is stale only: this app needs another GAMELIB_ID (app update)
#define SYSHOST_SETUP_BUSY         6u   // another instance holds the setup lock

// ---- pages (SyshostSetupView.page)
#define SYSHOST_SETUP_PG_WELCOME   1u
#define SYSHOST_SETUP_PG_SCANNING  2u   // auto-scan of the known roots (time-boxed)
#define SYSHOST_SETUP_PG_FOUND     3u   // one or more dumps found: pick one
#define SYSHOST_SETUP_PG_PICK      4u   // the folder browser
#define SYSHOST_SETUP_PG_PROBLEM   5u   // view.problem says which (SYSHOST_SETUP_PR_*)
#define SYSHOST_SETUP_PG_OPTIONS   6u   // the settings rows flagged SETDESC_F_SETUP
#define SYSHOST_SETUP_PG_REVIEW    7u   // what will happen: phases, time, disk, jobs
#define SYSHOST_SETUP_PG_BUILDING  8u
#define SYSHOST_SETUP_PG_CANCEL    9u   // "Stop now? Finished work is kept."
#define SYSHOST_SETUP_PG_RESUME   10u   // "Setup was interrupted at N %. Continue?" (auto-continue after 10 s)
#define SYSHOST_SETUP_PG_FAILED   11u
#define SYSHOST_SETUP_PG_DONE     12u   // "Starting <game>...": syshost_setup_tick returns SYSHOST_SETUP_T_BOOT
#define SYSHOST_SETUP_PG_DETAILS  13u   // L3+R3 / Guide: log tail, jobs, temperature, paths
#define SYSHOST_SETUP_PG_UPDATE   14u   // the game code must be rebuilt for this app version (policy: see syshost_setup_update_policy)
#define SYSHOST_SETUP_PG_BUSY     15u   // "Setup is running in another window"

// ---- problems (SyshostSetupView.problem on PG_PROBLEM; design 4.3)
#define SYSHOST_SETUP_PR_NOT_FOUND     1u   // no exefs under the picked folder (depth 4)
#define SYSHOST_SETUP_PR_PACKAGED      2u   // a game file no installed plug-in reads (extract it first), or one a plug-in
                                            // reads but can't use (the page shows its reason)
#define SYSHOST_SETUP_PR_WRONG_GAME    3u   // another title id
#define SYSHOST_SETUP_PR_WRONG_VERSION 4u   // a build id outside the port's table (named when in SyshostSetupPort.other)
#define SYSHOST_SETUP_PR_UPDATE_ONLY   5u   // romfs under the floor: the update without the base game
#define SYSHOST_SETUP_PR_INCOMPLETE    6u   // a listed exefs part or the romfs is missing
#define SYSHOST_SETUP_PR_NO_SPACE      7u   // the data folder's drive has less free space than the build needs
#define SYSHOST_SETUP_PR_NO_ACCESS     8u   // EACCES on the folder
#define SYSHOST_SETUP_PR_NO_BUILDER    9u   // no builder found, or RAM under the port's floor
#define SYSHOST_SETUP_PR_PACK_MISMATCH 10u  // reserved (device packs are deferred)
#define SYSHOST_SETUP_PR_KEYS          11u  // a game file's plug-in needs a file the player has (their keys): not found
#define SYSHOST_SETUP_PR_DUMP_GONE     12u  // the saved folder is not there (re-checked every 5 s)

// ---- tick results
#define SYSHOST_SETUP_T_RUN   0u   // keep showing the view
#define SYSHOST_SETUP_T_BOOT  1u   // setup is complete: boot the game (the view shows "Starting <game>...")
#define SYSHOST_SETUP_T_QUIT  2u   // the player chose Quit (or quit during a build: the journal is written, exit rc 0)

// ---- phases (design 2.3, 5.1)
#define SYSHOST_SETUP_EXEC   1u   // a child process speaking the progress protocol on the pipe named by {progress} (gamebuild)
#define SYSHOST_SETUP_CALL   2u   // run() on the engine's worker thread with a SyshostSetupIo
#define SYSHOST_SETUP_IMPORT 3u   // reserved: no import (the dump is always used in place)
#define SYSHOST_SETUP_ROMFS  4u   // reserved (was the romfs.bin build; no port builds one, owner 12-05)
#define SYSHOST_SETUP_PH_OPTIONAL     (1u << 0)   // switched by `setting` (0 = off)
#define SYSHOST_SETUP_PH_NEEDS_DEVICE (1u << 1)   // run() needs the port's Vulkan device (the binder's ctx)
#define SYSHOST_SETUP_PH_RESUMABLE    (1u << 2)   // EXEC: a rerun after an interruption gets the {resume} argument
#define SYSHOST_SETUP_PH_CODE         (1u << 3)   // this phase writes lib_path + <lib_path>.id: its key holds lib_id
// CALL: the player may skip it (the building page's action row reads "Skip (finish while playing)"): cancelled() turns
// true, and a run() that then returns (any result) counts as done; the port finishes the work later itself (r35)
#define SYSHOST_SETUP_PH_SKIPPABLE    (1u << 4)

#define SYSHOST_SETUP_IO_DETAIL_ROWS 3u   // detail rows a CALL phase may set (r35)
typedef struct SyshostSetupIo SyshostSetupIo;
struct SyshostSetupIo {
    uint32_t size;
    void *engine;   // opaque
    // any thread; done <= total; total may grow; step: the sub-step label or NULL
    void (*progress)(const SyshostSetupIo *io, uint64_t done, uint64_t total, const char *step);
    int (*cancelled)(const SyshostSetupIo *io);    // poll at least every 100 ms of work
    void (*log)(const SyshostSetupIo *io, const char *line);
    // appended (r35; read when size covers it): a CALL phase's own facts for the details view, one line per row
    // (0 .. SYSHOST_SETUP_IO_DETAIL_ROWS - 1; text NULL or "" clears the row), shown under the build facts while it
    // runs ("Pipelines: 120 of 319 prepared"). Any thread; the text is copied.
    void (*detail)(const SyshostSetupIo *io, uint32_t row, const char *text);
};

typedef struct SyshostSetupPhase {
    uint32_t size, kind;           // SYSHOST_SETUP_EXEC | SYSHOST_SETUP_CALL
    uint32_t flags;                // SYSHOST_SETUP_PH_*
    const char *id, *label;        // "code", "Recompiling the game code"
    const char *setting;           // the ini key of a settings row that switches it or feeds its key (NULL: none)
    // EXEC: tool + arguments, NULL-ended. Expanded: {builder} {dump} {work} {jobs} {target} {lib} {id} {data} {progress} (the pipe the engine reads the protocol on, made per run);
    // an element that is exactly "{resume}" becomes "--resume" on a rerun of an interrupted phase, else is dropped.
    const char *const *argv;
    uint32_t (*run)(void *ctx, const SyshostSetupIo *io, char *why, size_t n);  // CALL: 0 ok, SYSHOST_SETUP_E_* else
    int (*needed)(void *ctx);      // optional: 0 = nothing to do on this device (not shown, not run)
} SyshostSetupPhase;

// A build id the port recognises but does not run ("1.3.0", "update only"). The table ends at label NULL.
typedef struct SyshostSetupKnown {
    uint8_t build_id[8];
    const char *label;
} SyshostSetupKnown;

typedef struct SyshostSetupHints {
    uint32_t size, reserved;
    uint64_t c_bytes, romfs_bytes; // expected work (C bytes the code phase compiles; romfs bytes)
    uint32_t shaders;              // expected shader count (S6)
    uint32_t job_mb;               // RAM one compile job needs (MB); 0: 900
    uint32_t ram_floor_mb;         // refuse to build under this MemAvailable (MB); 0: none
    uint32_t reserved2;
    uint64_t disk_bytes;           // free space the build needs in data_dir; 0: none
    const uint32_t *seconds;       // expected seconds per phase (n_phases entries) from our measured run; NULL: 60 each
} SyshostSetupHints;

typedef struct SyshostSetupPort {
    uint32_t size, flags;
    const char *game;              // display name
    const char *app_version;       // shown on the details page
    SyshostDumpExpect expect;      // title id, build ids, exefs parts, romfs marker + floor
    const char *const *version_names;  // one label per expect.build_ids entry ("1.4.0")
    const SyshostSetupKnown *other;    // optional, ends at label NULL
    const char *data_dir, *lib_path, *lib_id;  // the port's data folder; the game library; the GAMELIB_ID this exe needs
    const SyshostSetupPhase *phases;
    uint32_t n_phases;
    const SyshostSetupHints *hints;
    const char *const *copy_also;  // unused since the dump is used in place: kept so the design's table compiles
    void *ctx;
    // appended (Interface changes 11-18): the settings lists the port aggregated (defaults -> ini -> env); the engine
    // reads phase `setting` values from them and builds the options page from their SETDESC_F_SETUP items
    const SetdescList *const *lists;
    uint32_t n_lists;
    uint32_t reserved;
} SyshostSetupPort;

// Test and device-fact overrides (all optional; 0 / NULL = the real system).
typedef struct SyshostSetupFacts {
    uint32_t size;
    uint32_t cores;                // sysconf(_SC_NPROCESSORS_ONLN)
    uint64_t mem_available_mb;     // /proc/meminfo MemAvailable
    uint64_t disk_free_bytes;      // statvfs(data_dir)
    int32_t temp_c;                // hottest thermal zone (-1000 = none)
    uint32_t has_fan;              // 1: a fan was found (no 4-job cap)
    const char *mountinfo;         // a file in /proc/self/mountinfo form
    const char *sys_block;         // a folder in /sys/block form (removable flags)
    const char *home;              // the home folder for the Home / Downloads / Steam roots (NULL: $HOME; with `mountinfo` set and no `home`: none)
} SyshostSetupFacts;

typedef struct SyshostSetupCfg {
    uint32_t size, flags;
    const char *dump_dir;          // --dump <dir>, a dropped folder: checked at open, skips the welcome page when valid
    const char *const *roots;      // extra browser roots (the ini's last folder, $ROMS, ...), NULL-ended
    const char *const *builder_dirs;  // where {builder} is searched (first that has an executable argv[0]), NULL-ended
    const char *target;            // {target}: "x86_64-linux-gnu", "aarch64-linux-gnu"
    void (*log)(void *user, const char *line);   // "[setup] ..." lines (the page as "[setup] |" lines); NULL: stderr
    void *user;
    void (*dump_chosen)(void *user, const char *path);   // the port saves it (ini dump_dir); the journal keeps it too
    const SyshostSetupFacts *facts;
    uint32_t scan_ms;              // auto-scan time box (0: 10000)
    uint32_t quiet_ms, hang_ms;    // protocol silence: shown as quiet / FAILED as a hang (0: 30000 / 600000)
    uint32_t resume_ms;            // the resume page auto-continues after this (0: 10000)
    uint32_t recheck_ms;           // problem pages that name a folder re-check it (0: 5000)
    uint32_t show_hidden;          // the browser starts with dot folders listed (the port's saved choice; Select toggles it)
    void (*hidden_changed)(void *user, uint32_t on);   // the player toggled it: the port saves it (setup ini show_hidden)
} SyshostSetupCfg;

typedef struct SyshostSetupReport {
    uint32_t size;
    uint32_t state;                // SYSHOST_SETUP_READY .. BUSY
    uint32_t phases_todo;          // bit i: phase i must run
    uint32_t permille_done;        // RESUME: how far the interrupted run got
    char dump_dir[512];            // from the journal ("" none)
    char why[160];                 // one line for the log
    char lib[512];                 // the library to load for the dump's version (lib_path, or <stem>-<build id><ext>
                                   // when the port accepts more than one version: each version keeps its own library)
    uint8_t build_id[8];           // the dump's version (from the journal / the light check)
} SyshostSetupReport;

// ---- navigation (the binder turns the screen library's events into these)
#define SYSHOST_SETUP_NAV_UP       (1u << 0)
#define SYSHOST_SETUP_NAV_DOWN     (1u << 1)
#define SYSHOST_SETUP_NAV_LEFT     (1u << 2)
#define SYSHOST_SETUP_NAV_RIGHT    (1u << 3)
#define SYSHOST_SETUP_NAV_ACCEPT   (1u << 4)
#define SYSHOST_SETUP_NAV_BACK     (1u << 5)
#define SYSHOST_SETUP_NAV_X        (1u << 6)   // picker: "Use this folder"
#define SYSHOST_SETUP_NAV_Y        (1u << 7)   // picker: roots
#define SYSHOST_SETUP_NAV_PAGE_UP  (1u << 8)
#define SYSHOST_SETUP_NAV_PAGE_DN  (1u << 9)
#define SYSHOST_SETUP_NAV_DETAILS  (1u << 10)  // L3+R3, Guide
#define SYSHOST_SETUP_NAV_QUIT     (1u << 11)  // window close, SIGTERM, desktop Back+Start (a build asks first)
#define SYSHOST_SETUP_NAV_HOME     (1u << 12)
#define SYSHOST_SETUP_NAV_HIDDEN   (1u << 13)  // picker: show / hide dot folders (the pad's Select)
typedef struct SyshostSetupNav {
    uint32_t size;
    uint32_t events;               // SYSHOST_SETUP_NAV_* edges (repeat already applied by the screen library)
    int32_t select;                // >= 0: the cursor moves to this absolute row (mouse hover / click); -1 none
    uint32_t activate;             // 1: accept on `select` (click, double-click)
    const char *path;              // a pasted path or a folder dropped on the window (NULL none)
} SyshostSetupNav;

// ---- the view (plain data; the binder copies it into the screen library's own struct)
#define SYSHOST_SETUP_LAYOUT_PANEL 1u   // text inside the art's safe rect (welcome, progress, done)
#define SYSHOST_SETUP_LAYOUT_FULL  2u   // scrim over the art, the full text box (picker, options, details, problems)
#define SYSHOST_SETUP_TEXT   96
#define SYSHOST_SETUP_BODY   16
#define SYSHOST_SETUP_ROWS   32
#define SYSHOST_SETUP_ICON_NONE   0u
#define SYSHOST_SETUP_ICON_FOLDER 1u
#define SYSHOST_SETUP_ICON_UP     2u   // the ".." row
#define SYSHOST_SETUP_ICON_DRIVE  3u   // a root (mount, USB)
#define SYSHOST_SETUP_ICON_GAME   4u   // a folder that holds the game (badge)
#define SYSHOST_SETUP_ICON_ACTION 5u
#define SYSHOST_SETUP_ICON_OPTION 6u   // left / right change `value`
#define SYSHOST_SETUP_ROW_DISABLED (1u << 0)
#define SYSHOST_SETUP_ROW_REBUILD  (1u << 1)   // the option also carries SETDESC_F_REBUILD: shown with '#'
typedef struct SyshostSetupViewRow {
    char text[SYSHOST_SETUP_TEXT];
    char value[48];                // option rows: the value's label
    uint32_t icon, flags;
} SyshostSetupViewRow;
typedef struct SyshostSetupView {
    uint32_t size;
    uint32_t page, problem, layout;
    uint32_t seq;                  // changes whenever the page (or its rows) changes: the binder's shot trigger
    char title[SYSHOST_SETUP_TEXT];
    char body[SYSHOST_SETUP_BODY][SYSHOST_SETUP_TEXT];
    uint32_t n_body;
    SyshostSetupViewRow rows[SYSHOST_SETUP_ROWS];  // a window of the full list: rows[0] is row row_first
    uint32_t n_rows, row_first, row_total;
    int32_t cursor;                // absolute row index (-1: no row)
    char help[SYSHOST_SETUP_TEXT]; // the line under the cursor (option description, folder path)
    int32_t progress_permille;     // -1: no bar
    char phase[SYSHOST_SETUP_TEXT];    // "Step 2 of 3: Recompiling the game code"
    char count[48];                // "40 of 312"
    char eta[48];                  // "about 17 min left", "less than a minute left", ""
    char elapsed[24];              // "3:05"
    char footer[SYSHOST_SETUP_TEXT];   // button hints
} SyshostSetupView;

typedef struct SyshostSetup SyshostSetup;

// Cheap (stat + journal + <lib>.id + light dump check; no window, no thread). r->state READY: boot at once.
SYSHOST_SETUP_API int syshost_setup_check(const SyshostSetupPort *port, SyshostSetupReport *r);
// Opens the engine (takes the setup lock, starts the auto-scan or the resume page). cfg may be NULL.
SYSHOST_SETUP_API int syshost_setup_open(const SyshostSetupPort *port, const SyshostSetupCfg *cfg, SyshostSetup **out);
// Main thread. Navigation of one frame.
SYSHOST_SETUP_API int syshost_setup_input(SyshostSetup *s, const SyshostSetupNav *nav);
// Main thread, about 30 Hz: advances timers, reads the worker's progress, fills *view. Returns SYSHOST_SETUP_T_*. now_ns:
// CLOCK_MONOTONIC in ns (the clock open and the worker use: the script and page timers compare with it); 0 = read it here.
SYSHOST_SETUP_API uint32_t syshost_setup_tick(SyshostSetup *s, uint64_t now_ns, SyshostSetupView *view);
// Stops a running phase (TERM to its process group, KILL after 2 s), writes the journal, frees the lock.
SYSHOST_SETUP_API void syshost_setup_close(SyshostSetup *s);
// The update policy hook: what the engine does when only the game code is stale (an app update with a new GAMELIB_ID).
// App update policy: rebuild at once, code phases only,
// with a Cancel row and no prompt; never ask for the dump again while it is at the recorded path (a missing dump gets
// the "files not found" page, never the welcome page). ASK stays as a value for a port flag, unused today.
#define SYSHOST_SETUP_UPDATE_ASK     0u   // show PG_UPDATE: "Rebuild now" / "Quit"
#define SYSHOST_SETUP_UPDATE_REBUILD 1u   // start the code phase at once with a Cancel row (the default)
#define SYSHOST_SETUP_F_UPDATE_ASK   (1u << 0)   // SyshostSetupPort.flags: ask first (not the default)
SYSHOST_SETUP_API uint32_t syshost_setup_update_policy(const SyshostSetupPort *port);


// ---- the setup screen's own background loop and music (appended 11-19, setup S4: art v17d final,
// music r12_all, on by default). Our procedural art and music, CC BY 4.0 (assets/setup/LICENSE-assets, the text in
// LICENSES/CC-BY-4.0.txt): a port that shows them credits SYSHOST_SETUP_ASSET_CREDIT (its credits / licence page).
// Decoded on the first call (any thread), kept until syshost_setup_assets_free; the pointers stay valid until then.
#define SYSHOST_SETUP_ASSET_CREDIT "nxglue art and music, nxglue contributors, CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/)"
typedef struct SyshostSetupArt {
    uint32_t size;                 // in: the caller's sizeof(SyshostSetupArt)
    uint32_t w, h;                 // native pixels (384 x 216)
    uint32_t n_frames, frame_ms;   // the idle loop (32 frames x 167 ms, a 5.33 s loop)
    int32_t safe_x, safe_y, safe_w, safe_h;   // the always-dark text band in native pixels (PANEL text goes there)
    int32_t crop43_x0, crop43_x1;  // the x range a 4:3 window keeps
    const uint8_t *const *frames;  // n_frames pointers to w * h * 4 bytes RGBA8 (sRGB, rows top-down): the screen
                                   // library's background slot takes these as they are
    const char *credit;            // SYSHOST_SETUP_ASSET_CREDIT
} SyshostSetupArt;
typedef struct SyshostSetupMusic {
    uint32_t size;                 // in: the caller's sizeof(SyshostSetupMusic)
    uint32_t rate, channels;       // 48000, 2
    uint32_t reserved;
    uint64_t frames;               // sample frames; the loop is the whole buffer (frame `frames` follows frame 0)
    const int16_t *pcm;            // interleaved
    const char *credit;            // SYSHOST_SETUP_ASSET_CREDIT
} SyshostSetupMusic;
// SYSHOST_SETUP_OK; SYSHOST_SETUP_E_INVALID (NULL, size too small); SYSHOST_SETUP_E_FAILED (the embedded data did not
// decode, or no memory).
SYSHOST_SETUP_API int syshost_setup_art(SyshostSetupArt *out);
SYSHOST_SETUP_API int syshost_setup_music(SyshostSetupMusic *out);
// Frees both decodes (after the setup screen ended; a later call decodes again).
SYSHOST_SETUP_API void syshost_setup_assets_free(void);

// ---- settings migration with ini markers: run by the binder before the port loads its settings.
// Each step runs once: syshost_setup_migrate records "<name>=1" under [migrated] in the ini, and skips steps already
// marked. Built-in kinds rename or drop a key of a section; CALL hands the ini path to the port. Unknown keys stay.
#define SYSHOST_SETUP_MIG_RENAME 1u   // [section] from -> to (the value kept; an existing `to` wins, `from` is dropped)
#define SYSHOST_SETUP_MIG_DROP   2u   // [section] from is removed
#define SYSHOST_SETUP_MIG_CALL   3u   // fn(ctx, ini) (0 = done; anything else: not marked, tried again next start)
typedef struct SyshostSetupMigration {
    const char *name;              // the marker: lower_snake, unique for the port's life ("r0_2_2_vsync_rename")
    uint32_t kind, reserved;
    const char *section, *from, *to;
    int (*fn)(void *ctx, const char *ini);
} SyshostSetupMigration;
// Returns how many steps ran (>= 0), or SYSHOST_SETUP_E_*. A missing ini is not an error (nothing to migrate: every
// step is marked, so a fresh install never runs them later). The file is replaced by temp + rename.
SYSHOST_SETUP_API int syshost_setup_migrate(const char *ini, const SyshostSetupMigration *m, uint32_t n, void *ctx);

// ---- no screen (appended 11-22, H8): the problem page's text without the engine, and the exit codes
// A start that cannot show the setup screens (no display, a headless or scripted run, a launcher that only keeps the log)
// still tells the player what is wrong, in the words the problem page uses, and ends with a code that says why. The
// codes are the same in every port (CONTRACTS 4.3); 0 stays "the player quit a game that ran", 1 a fatal error, 2 an
// SDK/ABI mismatch (core/port).
#define SYSHOST_EXIT_NO_GAMEDATA 3   // the game files are missing or wrong (no folder, no exefs, another title or version)
#define SYSHOST_EXIT_NO_GAMECODE 4   // the game files are fine, the game code for this build is missing (and not built here)
#define SYSHOST_EXIT_DATA_ROOT   5   // the data folder cannot be made or written (syshost_paths_init)
// Validates dump_dir as the folder picker does (exefs/main, main.npdm, title, build id, parts, romfs marker + floor) and
// fills v (page SYSHOST_SETUP_PG_PROBLEM, problem, title, body) with the problem page's own text; dump_dir NULL or "":
// none chosen (the problem is SYSHOST_SETUP_PR_NOT_FOUND, the text asks for a folder). No lock, no journal, no folder
// made, no thread. Returns the SYSHOST_SETUP_PR_* (0: the files are fine, v->page SYSHOST_SETUP_PG_DONE), or
// SYSHOST_SETUP_E_INVALID (NULL, a size below the version-1 size).
SYSHOST_SETUP_API int syshost_setup_explain(const SyshostSetupPort *port, const char *dump_dir, SyshostSetupView *v);
#ifdef __cplusplus
}
#endif
