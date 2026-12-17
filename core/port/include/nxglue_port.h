// nxglue port entry (core/port, libnxglue_port.a): the library's main() for a port. A port's whole entry is one file,
// runtime/port.c: an NxgluePort with its values (and the few hooks it still needs), then one include of
// nxglue_port_a64.h, which instantiates the guest-lifter parts and main(). The library does the rest: the arguments,
// sys-host's platform layer, the settings call order, the first-launch setup (Linux), core/rt with its host table and
// the sys-host / audio-host bridges, the boot / window loop / teardown cycle, the reboot request, the counters line
// and the quit order. Design: proposals/core-rt/20261122-port-entry.md (owner 11-22: Q1-Q4 a, defaults D1-D13).
// Contract: core/port/CONTRACTS.md (NXGLUE_ABI). core/rt's profile is embedded by value and does not change.
// SPDX-License-Identifier: MIT
#ifndef NXGLUE_PORT_H
#define NXGLUE_PORT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "nxglue_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

// NxgluePort.abi and NxgluePortLink.abi carry NXGLUE_ABI (nxglue_abi.h through nxglue_rt.h), the one library version:
// nxglue_port_main checks it once for the whole library (S2L F2). A shorter NxgluePort reads its tail as 0.

struct GfxhostInstance;
struct SyshostInstance;
struct InputhostInstance;
struct SetdescItem;

typedef struct NxgluePortNames {
    const char *env_prefix;      // "EXAMPLE": knobs <P>_*, settings prefix of both bridges, <P>_REEXEC, <P>_REBOOT_AT
    const char *app_name;        // window title, message boxes, the setup's game name ("example-recomp")
    const char *exe_label;       // the executable's name in backtrace lines
    const char *data_dir_name;   // Linux: ~/.local/share/<this>
    const char *log_name;        // the log file's name
    const char *bundle_id;       // macOS: ~/Library/Application Support/<this>
} NxgluePortNames;

typedef struct NxgluePortSetup {    // the first-launch setup; title id, build ids, versions, exefs parts come from .rt (D5)
    const char *romfs_marker;       // a file every good romfs has ("BootScene"); NULL: the setup engine's default
    const uint32_t *build_seconds;  // the game-code build time the setup page quotes (one entry; NULL: the engine's)
} NxgluePortSetup;

// The library does the settings layer, the window, the loop, the menu, the audio output and the IPC itself (NXGLUE_ABI 2,
// proposal multi/20261209-rebuild-unused-delete: the port-side overrides had no user).
typedef struct NxgluePortHooks {    // optional; called after the library's own work for that step
    void (*on_boot)(int stage);                 // NXRT_BOOT_*: the game's own boot steps (a port with extra boot steps)
} NxgluePortHooks;

// The player's input on scripted runs (field NxgluePort.input; proposal core-rt/20261206-port-setenv-fields, was each
// port's setenv("NXGLUE_DEBUG_SCRIPT:no_user_input") in runtime/input/glue.c). The knob NXGLUE_DEBUG_SCRIPT=no_user_input (environment, ini) always
// wins; else the player's keyboard, mouse and pads drive nothing on a warp run (one of warp_knobs set).
typedef struct NxgluePortInput {
    const char *const *warp_knobs;      // NULL-ended knob suffixes that make a warp run; NULL: {"PLACE", "DOORJUMP_TEST"}
} NxgluePortInput;

// The game data (appended field NxgluePort.gamedata): the profile's completeness floor, the "incomplete" message's
// game texts (the message itself is sys-host's; app name = names.app_name) and an observer of the RomFS files the game
// reads (any guest thread, never two at once, each time the file read changes). All 0 / NULL: no check, no observer.
typedef struct NxgluePortGamedata {
    uint32_t romfs_files_min;           // fewer files at the first RomFS open: the message + exit 3 (SYSHOST_EXIT_NO_GAMEDATA)
    uint32_t reserved;                  // 0
    const char *romfs_expected;         // "Example Game 1.0.0's has 1,234 (2.0 GB)"
    const char *romfs_extract;          // "Extract the base game with its 1.0.0 update applied."
    void (*romfs_file)(const char *path);   // the RomFS path ("Stage/Level1.szs"); NULL: none
} NxgluePortGamedata;


// The frame pacing, the game DRS lever and the post-pass rules (appended field NxgluePort.gfx; CONTRACTS core/port 6.3;
// was each port's hooks.on_boot calls gfxhost_frame_rate_declare / gfxhost_game_drs_lever / gfxhost_pass_set_rules).
// At NXRT_BOOT_KERNEL_READY (first boot, before the port's on_boot) the entry registers the lever (name "<env_prefix
// lowercased>_lever") and declares the frame rate; the default window sets pass_rules before the menu, adds the
// library Effects page (gfxhost_pass_rows) and keeps the player's choices as [video] post_effects. All 0: nothing.
typedef struct NxgluePortGfx {
    uint32_t timing_class;              // GFXHOST_TIMING_* (with frame_rate_flags and fps_max also 0: nothing is declared)
    uint32_t frame_rate_flags;          // GFXHOST_FR_*; the entry calls gfxhost_frame_rate_declare before the first present
    uint32_t fps_max;                   // 0: no limit
    uint32_t drs_lever_flags;           // GFXHOST_GAME_DRS_LEVER_*; 0 and drs_apply NULL: no lever
    void (*drs_apply)(void *ctx, bool off);   // optional: the game's own scale pin (GfxhostGameDrsLever.apply)
    void *drs_ctx;
    const char *pass_rules;             // post-pass rule table (gfxhost_passes.h text, hand-written, no hashes); NULL: none
} NxgluePortGfx;

// The port's sys-host warp backend (appended field NxgluePort.warp; CONTRACTS core/port 6.4; was each port's
// SyshostWarpPort boot block, its builds[] copy and its gfxhost_menu_add_settings(syshost_warp_unlock_settings(...))).
// At NXRT_BOOT_KERNEL_READY, after hooks.on_boot, the entry fills SyshostWarpPort (prefix = names.env_prefix, data
// root, frame = gfxhost_present_count, main's build id, the values below) and calls syshost_warp_init when the loaded
// main is one of .rt.builds. Unlocks: also the settings layer's and the menu's Gameplay > Cheats rows. A backend adds
// WARP and ROUTE to the input rule's default warp knobs. All 0: no warps.
struct SyshostWarpBackend;
struct SyshostWarpUnlock;
struct SyshostWarpPoint;
// The dialogue text driver (appended fields NxgluePort.text_driver + text_layout; CONTRACTS core/port 6.7, SHAPE
// text-crawl): an engine-lineage driver of core/rt's binders the entry installs at kernel ready, after the values table
// gate and before the port's on_boot. Its mode is the values table's `text_speed` row (enum normal fast instant, kind
// hook; nxrt_cheat_get per call): no such row = the driver is not installed (one log line). Not found in the running
// main (or A32): one log line, the row shows locked, nothing is hooked. text_layout NULL: the driver's default layout.
enum {
    NXGLUE_TEXT_NONE = 0,
    // the letter-animation text crawl of the UI middleware shared by one engine lineage (core/rt binders
    // nxglue_rt_textcrawl.h; fast = the update's time step x3, instant = the game's own flush state)
    NXGLUE_TEXT_LETTER_ANIM = 1,
};
struct NxrtTextLayout;   // core/rt binders nxglue_rt_textcrawl.h
// The game values (appended field NxgluePort.values; CONTRACTS core/port 6.6, SHAPE game-values): the port's
// hand-written table in the core/rt cheats format (nxglue_cheats.h, top-level CONTRACTS 5 "Cheats table": toggle / enum /
// range / action rows on the page each row names; `write` rows poke a typed value at module.main + off or
// anchor.<name> + off each game tick while on, and an optional off value once when switched off; `hook` rows are read
// by the port with nxrt_cheat_handle(id) once + nxrt_cheat_get(handle); `call` rows go to apply). The library parses it
// at settings init, keeps the rows in the settings layer ([cheats] or the table's `#section`) and the in-game menu, opens
// the build-ID gate once the main is loaded (kernel ready), and runs the writes on the game tick before on_game_tick.
// Was each port's "store to a volatile, poke at the next frame" opts file. The port embeds runtime/values.tsv with the
// SDK make rule (nxglue-sdk.mk NXGLUE_VALUES_TSV). table NULL: none.
typedef struct NxgluePortValues {
    const char *table;                                    // the table text (NUL-ended, at most 64 KiB); NULL: none
    void *ctx;                                            // handed to the four callbacks
    uint64_t (*anchor)(void *ctx, const char *name);      // as NxrtCheatPort (nxglue_cheats.h); all four optional
    int64_t  (*value)(void *ctx, const char *name);
    void     (*apply)(void *ctx, uint32_t id, int32_t v);
    int      (*in_play)(void *ctx);
} NxgluePortValues;

typedef struct NxgluePortWarpFile {     // one generated RomFS file of the armed warp point (NxgluePortWarp.files)
    const char *path;                   // the RomFS path ("ini/dist.ini"): relative, no "." / ".." parts, under 512 bytes
    const void *data;                   // its bytes (copied before files returns to the entry's caller)
    uint64_t size;
} NxgluePortWarpFile;
#define NXGLUE_PORT_WARP_FILES_MAX 8u   // NxgluePortWarp.files' cap
typedef struct NxgluePortWarp {
    const struct SyshostWarpBackend *backend;
    const struct SyshostWarpUnlock *unlocks;      // static; also the Gameplay > Cheats rows
    uint32_t nunlocks;                            // <= SYSHOST_WARP_MAX_UNLOCKS
    uint32_t arrive_hold, arrive_timeout;         // 0: the sys-host defaults
    uint32_t reserved;                            // 0
    // optional: the generated RomFS files of the armed point (a warp that is a game file: a boot ini). Called once per
    // boot, after syshost_warp_init armed a point and before the first RomFS open, with the point due at boot
    // (syshost_warp_due(); a point armed for a later frame gets none); fills out (cap NXGLUE_PORT_WARP_FILES_MAX) and
    // returns the count. It may call syshost_warp_requested (the file is the request). The library serves the files as
    // the top RomFS layer (over the mods) for this run only: never in the player's mods folder, never on the Mods page,
    // a run with no warp armed never sees them (a private run folder <data root>/.warp-run, removed at boot and at quit).
    uint32_t (*files)(const struct SyshostWarpPoint *armed, NxgluePortWarpFile *out, uint32_t cap);
} NxgluePortWarp;

// The catch-up driver's game callbacks (core/rt binder NxrtCatchup; cpu = the tick's Cpu): active / before_extra for a
// game the driver repeats the tick of, game_clock for a game that pays its own time debt (it calls body(cpu) once).
typedef struct NxgluePortCatchup {
    uint32_t max_steps;                         // 0: GFXHOST_CATCHUP_MAX_STEPS
    uint32_t reserved;                          // 0
    bool (*active)(void *cpu);
    void (*before_extra)(void *cpu, uint32_t k);
    uint32_t (*game_clock)(void *cpu, uint32_t max_steps, void (*body)(void *cpu));
} NxgluePortCatchup;

typedef struct NxgluePort {
    uint32_t size, abi;                         // sizeof(NxgluePort), NXGLUE_ABI; a shorter struct reads its tail as 0
    NxgluePortNames names;
    NxrtGame rt;                             // core/rt's profile, unchanged (title, builds, layout, modules, nargs, flags, gamelib)
    uint64_t audren_work_buffer;                // 0: audio-host's default; the knob <P>_AUDREN_WORK_BYTES overrides (D9)
    const char *mods_note;                      // the fatal box's mods paragraph; NULL: the generic text (D8)
    const char *host_thread_prefix;             // put before every runtime host thread name ("rt-"); NULL: none
    uint32_t stdalloc_cap_mb;                   // H3 heaps row (0: off)
    uint32_t reserved0;                         // 0
    NxgluePortSetup setup;
    NxgluePortHooks hooks;
    // Typed values for what ports set with setenv before (owner 12-06: a port never configures a library through the
    // environment; the environment is the player's and the launcher's, and still wins). Proposal
    // core-rt/20261206-port-setenv-fields.
    const char *services;       // sys-host's library services (NxrtHosBridgeConfig.services): "on", "off", "auto" or a
                                // list ("acc,nfp"); NULL: auto. NXGLUE_DEBUG_TEST=services wins
                                // (was a constructor's setenv("NXGLUE_DEBUG_TEST:services"))
    NxgluePortInput input;      // scripted runs (was the port's setenv("NXGLUE_DEBUG_SCRIPT:no_user_input"))
    // (proposal sys-host/20261206-fs-open-hook): the game data's completeness check and
    // file-opened observer, handed to sys-host's library services (SyshostServicesConfig v4; was each port's
    // services/fs.c rom_index and its route / LOG_FILES code)
    NxgluePortGamedata gamedata;
    // 24 bytes no port fills any more (ports-as-data M2a: a port's own settings rows are values.tsv rows, `#section
    // game`); kept so that no later field moves (NXGLUE_ABI unchanged)
    const void *reserved1[3];
    // (proposal multi/20261207-port-rebuild SHAPE port-table, CONTRACTS core/port 6.3-6.5): the frame pacing, DRS lever
    // and post-pass rules; the warp backend; the game-thread tick. Each left 0: nothing (a port that still makes those
    // calls itself keeps working).
    NxgluePortGfx gfx;
    NxgluePortWarp warp;
    // the one game-thread tick: on the guest thread at the game's first pad-state poll (nn::hid GetNpadState(s), any
    // style) after each presented frame: at most once per frame, never before the first present. cpu = that thread's
    // Cpu (guest calls and guest memory are allowed); frame = gfxhost_present_count(). NULL: none.
    void (*on_game_tick)(void *cpu, uint64_t frame);
    // (SHAPE game-values, CONTRACTS core/port 6.6): the game values table (settings rows ->
    // game values, built-in cheats)
    NxgluePortValues values;
    // (SHAPE text-crawl, CONTRACTS core/port 6.7): the dialogue text driver (NXGLUE_TEXT_*;
    // 0: none) and its field layout (NULL: the driver's default)
    uint32_t text_driver;
    const struct NxrtTextLayout *text_layout;
    // ---- appended (size-gated; proposal core-rt/20261210-rt-kernel-neutral, CONTRACTS core/port 6.8, core/rt 15): the
    // kernel personality (its SVC table and gate values), handed to nxrt_personality_set right after nxrt_init. NULL:
    // the NX kernel, as before. Filled by the library that implements the personality (sys-host), never per port by hand.
    const NxrtPersonality *kernel;
    // ---- appended (size-gated; ports-as-data M2a, CONTRACTS core/port 6.9, core/rt 16): the unit's hook rows (its
    // runtime/hooks.tsv text; the skeleton embeds it and NxglueUnit.hooks_tsv fills this when NULL) and the catch-up
    // driver's game callbacks for the table's catchup_tick row (all 0 / NULL: the driver's own). The entry installs the
    // rows at NXRT_BOOT_KERNEL_READY after the values gate and before hooks.on_boot.
    const char *hook_table;
    NxgluePortCatchup catchup;
    // ---- appended (size-gated; play-tables 12-15, CONTRACTS core/port 6.4, sys-host 4.18.1): the level select, the
    // unit's runtime/warps.tsv text (the skeleton embeds it and NxglueUnit.warps_tsv fills this when NULL). Read only with
    // a warp backend: sys-host's Gameplay > Level select rows and the env's point ids (<P>_WARP=<id>). NULL: none.
    const char *warp_levels;
} NxgluePort;

// ---- what the instantiation header hands the archive: the parts that live in the port's link (guest-lifter's
// runtime, the reset section, the port's paths.c until H5). Library-internal: both sides are the same SDK.
typedef struct NxgluePortLink {
    uint32_t size, abi;                                     // sizeof(NxgluePortLink), NXGLUE_ABI
    const NxrtCpuOps *cpu;
    volatile int *preempt_word;
    void *(*hle_alloc)(void *ctx, uint64_t size);
    uint64_t (*host_symbol)(const char *name);              // a host implementation's fake address, 0 if none
    uint64_t (*stub_symbol)(const char *name);              // a logging stub's fake address
    void (*entry_args)(uint32_t thread_handle, uint32_t nargs, uint64_t args[5]);   // the rtld callbacks
    void (*dispatch_init)(void);                            // NXRT_BOOT_KERNEL_READY
    void (*guest_heap_prepare)(void);                       // gfx-host backend_guest_heap_prepare (not in HOST_ABI yet)
    void (*fatal_trace)(void);                              // must not return
    bool (*fault_watch)(uint64_t fault_addr, uint64_t host_pc);
    void (*fault_report)(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr);
    const char *(*host_fn_name)(uint64_t pc, uint64_t *offset);
    const NxrtResetFn *resets;
    uint32_t nresets, guest_abi;                            // SYSHOST_GUEST_*
    // the port's runtime/paths.c, if it has one (weak references); NULL (r2): sys-host paths with the port's names
    void (*paths_init)(void);
    const char *(*data_root)(void);
    bool (*resource)(const char *name, const char *dev_rel, char *out, size_t cap);
    // r2: the library's gfx-host instance over the default host table (the guest-side half lives in the port's link);
    // called once, by the entry
    struct GfxhostInstance *(*gfxhost_default)(void);
    // r2: how many services the port answers itself (its NXRT_SERVICE entries; the header counts them): 0 = the
    // library services answer (sys-host syshost_services.h, NXGLUE_DEBUG_TEST=services auto)
    uint32_t port_services;
    // r2: the port's gfx-host defaults (origin port), "GFXHOST_<X>=<value>" strings, NULL-ended, or NULL: the port's
    // NXGLUE_PORT_NVN_DEFAULTS (nxglue_port_a64.h). Over the library defaults; the environment and the ini still win
    const char *const *nvn_defaults;
    // SHAPE text-crawl: the dialogue text driver in the port's link (the A64 instantiation header: core/rt binders
    // nxglue_rt_textcrawl.h); NULL: none (A32). Returns the sites hooked (0: not found, logged)
    uint32_t (*text_install)(uint32_t driver, const struct NxrtTextLayout *layout, int32_t handle, int log);
    // ports-as-data M2a: the hook rows (core/rt nxglue_hookrows.h, parsed from NxgluePort.hook_table at settings init)
    // into hook sites, and the catch-up driver for a catchup_tick row (binder nxrt_hook_rows_install). Returns rows in
    uint32_t (*hooks_install)(const NxgluePort *p);
} NxgluePortLink;

// The rtld callbacks' order (CONTRACTS core/port 4): the modules whose init runs at each argument register; the
// instantiation header runs them. 4 args: x2 sdk, x3 the other modules then main. 5 args, 64-bit: x2 nothing, x3 sdk then
// the others then main, x4 the fini log. 5 args, 32-bit: x2 sdk, x3 the rest, x4 fini
typedef struct NxgluePortRtldPlan {
    const char *x2[NXRT_MAX_MODULES]; uint32_t n2;   // after nnosInitialize
    const char *x3[NXRT_MAX_MODULES]; uint32_t n3;   // after nninitStartup, right before nnMain
    bool fini;                                       // x4: the fini log (5 args)
} NxgluePortRtldPlan;
void nxglue_port_rtld_plan(const NxgluePort *p, uint32_t nargs, NxgluePortRtldPlan *out);

// The entry: never returns on a quit (the process ends in nxglue's quit sequence); returns the exit code of
// --list-settings, --prepare-shaders, --build-romfs and the setup's quit. NXGLUE_ABI mismatch: a message, rc 2.
int nxglue_port_run(const NxgluePort *port, const NxgluePortLink *link, int argc, char **argv);
const NxgluePort *nxglue_port_profile(void);    // the running port's values (NULL before nxglue_port_run)

// ---- port units (ports-in-monorepo 9.1, CONTRACTS core/port 2.4): one app holds one or more ports. The width header
// (nxglue_port_a64.h / _a32.h) turns the port's NxgluePort into a unit `nxglue_unit_<code>` and lists it in the link's
// unit section; the one main() (the port archive, src/app_main.c) picks the unit (nxglue_app_select) and runs it.
// A unit's HLE and reset rows sit in sections named after its code (compat/hle.h, NXGLUE_UNIT): only the selected
// unit's rows are registered, so one game never gets another game's hooks.
#ifdef __APPLE__
#define NXGLUE_UNIT_SECTION "__DATA,__nxglue_units"
#elif defined(__linux__)
#define NXGLUE_UNIT_SECTION "nxglue_units"
#else
#define NXGLUE_UNIT_SECTION ".nxu$m"   // (PE/COFF: .nxu$a < .nxu$m < .nxu$z)
#endif
typedef struct NxglueUnit {
    uint32_t size, abi;                       // sizeof(NxglueUnit), NXGLUE_ABI
    const char *code;                         // the port code (--port <code>; ports/<code>)
    const NxgluePort *port;
    // the width instantiation's entry: registers the unit's rows and module aliases, then nxglue_port_run
    int (*run)(const struct NxglueUnit *u, int argc, char **argv);
    const char *module_aliases;               // guestlifter.profile module_alias pairs "<alias>=<target> ..."; "" none
    const char *const *nvn_defaults;          // the port's gfx-host defaults ("GFXHOST_<X>=<v>", NULL-ended) or NULL
    const char *values_tsv;                   // the unit's runtime/values.tsv text (NULL: none); fills .values.table when NULL
    const char *hooks_tsv;                    // the unit's runtime/hooks.tsv text (NULL: none); fills .hook_table when NULL
    const char *warps_tsv;                    // (appended) the unit's runtime/warps.tsv text (NULL: none); fills .warp_levels
} NxglueUnit;
// The app's units (the link's unit section, in link order) and their count; none = NULL, 0.
const NxglueUnit *const *nxglue_app_units(uint32_t *count);
// The unit for a run (no side effects; tests call it): code = --port's value (matches .code or .port->names.exe_label;
// NULL = not given), title_id = the game folder's main.npdm program id (0 = none read). A code picks its unit; no code:
// one unit = that one, else the unit whose .rt.title_id is title_id. NULL = none fits, *why says why (static text);
// when the game folder's title id belongs to another unit than the one the code picked (or than none), *other = it.
const NxglueUnit *nxglue_app_select(const NxglueUnit *const *units, uint32_t n, const char *code, uint64_t title_id,
                                    const NxglueUnit **other, const char **why);
// main.npdm's ACI0 program id under <game folder>/exefs (0: none / unreadable)
uint64_t nxglue_app_npdm_title_id(const char *game_folder);
// The first 8 bytes of <game folder>/exefs/main's build id (NSO header + 0x40): 0; -1 none / unreadable / not an NSO.
int nxglue_app_main_build_id(const char *game_folder, uint8_t out[8]);
// id is one of u's builds (.rt.builds; a unit without a build table: true). The app refuses a game folder whose main
// build is none of the selected unit's (a message naming the versions it plays, rc 2).
bool nxglue_app_build_known(const NxglueUnit *u, const uint8_t id[8]);
// The unit's data folder in an app package: <exe folder>/../share/nxglue/ports/<code> when it exists (0), else -1 and "".
int nxglue_app_unit_dir(const NxglueUnit *u, char *out, size_t n);
// The app's main() (the port archive's src/app_main.c defines main as this): takes --port <code> (or --port=<code>)
// out of argv, reads the game folder argument's title id (positional, --build-dir), selects, runs the unit. No unit
// fits: a message naming the units (and the right one for that game folder), rc 2.
int nxglue_app_main(int argc, char **argv);
// The port profile file (nxglue.profile) of the coming run, before nxglue_port_run (CONTRACTS section 3 step 0): an app
// of many port units names the selected unit's file; nxglue_port_run hands it to every library's reader before any
// library call (NXGLUE_PROFILE, the player's or launcher's, still wins). NULL = the libraries' default (the file beside
// the executable). 0; -1 the path is too long (nothing changes).
int nxglue_port_profile_file(const char *path);
// The selected unit's data folder of an app package (nxglue_app_main calls it before the unit runs; U2): its nxglue.profile
// becomes the run's profile file (as nxglue_port_profile_file) when present, and the setup page's game code build reads
// gamebuild.profile (+ gamebuild-src/) there (NXGLUE_DEBUG_TEST=gamebuild.profile, the player's, still wins). NULL / "" = none (the
// files beside the executable, as a port executable). 0; -1 the path is too long (nothing changes).
int nxglue_port_unit_dir(const char *dir);
// ---- the app's game list (ports-in-monorepo U3, OWNER 12-09; CONTRACTS core/port 2.5): `nxglue` with no --port opens the
// list of the player's added games and "Add game"; `nxglue --port <code>` goes straight into one game. A game is added
// from the player's own dump: its own title id (exefs/main.npdm) and main build id pick the unit, never the folder name.
#define NXGLUE_APP_GAME_OK            0
#define NXGLUE_APP_GAME_E_INVALID    -1   // NULL out
#define NXGLUE_APP_GAME_E_NOT_FOUND   1   // nothing there, or no exefs/ in the folder (to 3 levels down)
#define NXGLUE_APP_GAME_E_UNSUPPORTED 2   // a title no unit of this executable plays
#define NXGLUE_APP_GAME_E_VERSION     3   // the unit's title, a main build it does not play (the message names the versions)
#define NXGLUE_APP_GAME_E_DAMAGED     4   // main.npdm / main unreadable, a part or the romfs missing, unreadable folder
#define NXGLUE_APP_GAME_E_PACKAGED    5   // a game file no installed plug-in reads (or one that needs the player's keys)
#define NXGLUE_APP_GAME_E_UPDATE_ONLY 6   // an update or add-on, not the base game
#define NXGLUE_APP_GAME_MSGS 6
typedef struct NxglueAppGame {
    int status;                    // NXGLUE_APP_GAME_*
    const NxglueUnit *unit;        // the unit whose title it is (NULL: none; registry rows: NULL)
    char code[32];                 // its port code
    uint64_t title_id;             // the dump's own (a game file: the unit's)
    uint8_t build[8];              // exefs/main's build id, first 8 bytes (a game file: zero)
    const char *version;           // the unit's name for that build ("1.0.0"; NULL unknown)
    char version_text[32];         // registry rows: the version as written
    char dump[1024];               // the path the player gave
    char root[1024];               // the dump root found under it (the folder holding exefs/; a game file: the file)
    char title[256];               // the official title from <root>/control (section 11); else the port's app_name
    char icon[1024];               // <root>/control/icon_<Language>.dat ("" none): read where it is, never copied
    char msg[NXGLUE_APP_GAME_MSGS][200];   // the player's words: a title line, then the body (as the setup's problem page)
    uint32_t n_msg;
} NxglueAppGame;
// Identifies path (a folder or a game file) against the units. probe_dir: a scratch folder of the player's for sys-host's
// game-file check (a per-unit subfolder is made; a file's plug-in writes its gamedata.src there). Returns out->status.
int nxglue_app_identify(const NxglueUnit *const *units, uint32_t n, const char *path, const char *probe_dir, NxglueAppGame *out);
// The game list folder: given (--library), else $XDG_CONFIG_HOME/nxglue, else ~/.config/nxglue (made). 0; -1 none.
int nxglue_app_library_dir(const char *given, char *out, size_t n);
// <library>/games.tsv: rows read (at most cap); put adds or replaces the row of g->code (temporary file + rename): 0 / -1.
int nxglue_app_games_load(const char *library, NxglueAppGame *rows, int cap);
int nxglue_app_games_put(const char *library, const NxglueAppGame *g);
const char *nxglue_app_game_status_name(int status);
// NxgluePort.on_game_tick's gate (CONTRACTS core/port 6.5): the instantiation headers' nn::hid on_state slot calls it on
// every pad-state poll (cpu = the polling guest thread's Cpu); it calls the port's tick when gfxhost_present_count()
// moved past the last tick (at most once per presented frame, never before the first present). Ports never call it.
void nxglue_port__game_tick(void *cpu);

// ---- the runtime's names for the entry the instantiation headers call (compat/rt.h and rt_port.h declare the old
// ones; the archive defines both). The entry's own steps (reboot request, quit, counters line, the defaults for the
// window, loop, paths and settings) are private to the archive (src/port_int.h).
void nxglue_port_reboot_test_frame(uint64_t frame);   // <P>_REBOOT_AT=<frame>[,...] (D13): the presenter, every frame
// the mod runtime (core/rt nxmod): nxmod_init at the first call (gfx-host toasts, HUD layer 7), nxmod_frame at each;
// the default host table's frame_end calls it (a port with its own host table calls it from its frame_end)
void nxglue_port_mods_frame(void);
struct GfxhostInstance *nxglue_port_gfxhost(void);                 // the running gfx-host instance
struct InputhostInstance *nxglue_port_inputhost(void);             // the default window's input-host instance (or NULL)
// r2: the library services (sys-host syshost_services.h): on for this run; the sys-host instance; an SDK row
// environment over the bridge host table (guest memory) for library instance lib (the instantiation header binds the
// SDK functions with it)
int nxglue_port_lib_services(void);
struct SyshostInstance *nxglue_port_hos(void);
struct NxSdkEnv;
void nxglue_port_sdk_env(struct NxSdkEnv *out, void *lib);
// gfx-host's knob lookup for the default host table (GfxhostHost.setting): <P>_<X> through nxglue_port_env;
// GFXHOST_<X> from the environment, the ini's port knobs and the library defaults (FAST_GPU_TIME 256)
const char *nxglue_port_nvn_setting(const char *name);
// a knob by suffix (D10): the settings layer, then the environment <P>_<suffix> (r2: public; was entry-internal)
const char *nxglue_port_env(const char *suffix);
// core/rt compat's ENV(name) for a port on the defaults (rt_port.h: #define NXRT_COMPAT_ENV_NAMED nxglue_port_env_named):
// "<P>_X" or "X" -> nxglue_port_env("X")
const char *nxglue_port_env_named(const char *name);

#ifdef __cplusplus
}
#endif
#endif
