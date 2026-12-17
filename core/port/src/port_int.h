// core/port's own pieces, split so each can be tested without a window, a GPU or a game (tests/t_port_*.c):
// the checks and the derived facts (derive.c), the arguments (args.c), the entry state with the reboot / quit /
// counters (state.c) and the flow (port.c). Not installed in the SDK. SPDX-License-Identifier: MIT
#pragma once
#include "nxglue_port.h"

// an appended NxgluePort field is there (a shorter struct reads it as 0 / NULL)
#define NXGLUE_PORT_HAS(p, field) ((p)->size >= offsetof(NxgluePort, field) + sizeof((p)->field))

struct NxglueHooks;
struct SetdescList;

// ---- the entry's own steps (were in nxglue_port.h until NXGLUE_ABI 2; only the archive calls them)
// The settings layer the entry runs (nxglue_port_default_settings: core/port/config (cfg_*) over the library lists and
// the port's values table rows, ini <data root>/<env_prefix lowercased>.ini, env <P>_*); list NULL:
// cfg_list_settings; env NULL: cfg_env, then the environment <P>_<suffix> (D10).
typedef struct NxgluePortSettings {
    void (*init)(int argc, char **argv);        // defaults, ini, env, --set (after the data root)
    int (*list)(FILE *out);                     // --list-settings
    void (*load)(void);                         // the settings file (at NXRT_BOOT_LOADED, and by mod_off)
    void (*save)(void);                         // at quit (D1) and by mod_set_off
    bool (*mod_off)(const char *id);
    void (*mod_set_off)(const char *id, bool off);
    const char *(*env)(const char *suffix);     // a knob by suffix ("NXGLUE_DEBUG_TEST:game_lib")
} NxgluePortSettings;
// The guest window (the profile's layout): reserved before anything else can map there; on a collision the process
// re-executes for a fresh layout, at most 20 times (<P>_REEXEC, D12). The app's constructor (src/app_main.c) calls
// it for each distinct unit layout of the link, before main.
void nxglue_port_reserve_guest(const NxgluePort *p);
enum { NXGLUE_PORT_REBOOT_NONE = 0, NXGLUE_PORT_REBOOT_GAME = 1 };
void nxglue_port_request_reboot(int kind);       // any thread: the window loop returns and the entry boots again
int nxglue_port_reboot_requested(void);
bool nxglue_port_quit_signalled(void);           // sys-host's quit handler saw SIGINT / SIGTERM / SIGHUP (D2)
void nxglue_port_log_stats(const char *when);    // the core/rt counters line (D11)
// D1: the quit sequence's steps for nxglue (NxglueHooks): quit_save = the counters line, then the settings;
// quit_stop_outputs = rumble off (rt_rumble_stop_hook). The default loop_init calls this on its hooks.
void nxglue_port_bind_quit(struct NxglueHooks *hooks);
const char *nxglue_port_setup_gamelib(void);     // the game code library the setup made (NULL: none)
// the setup's own settings rows ([setup] Build speed, Setup music) for the settings layer (NULL off Linux)
const struct SetdescList *nxglue_port_setup_settings(void);
// the library defaults the entry runs (CONTRACTS core/port 2.1)
extern const NxgluePortSettings nxglue_port_default_settings;
void nxglue_port_default_loop_init(void);       // nxglue_init with the loop hooks (before the setup screens)
void nxglue_port_default_window_init(void);     // the window and gfx-host's device in it (NXRT_BOOT_BEFORE_LOAD, setup)
int nxglue_port_default_run(void);              // the window loop; returns the reboot kind requested
void nxglue_port_default_paths_init(void);      // link paths_init (sys-host paths)
const char *nxglue_port_default_data_root(void);   // link data_root
bool nxglue_port_default_resource(const char *name, const char *dev_rel, char *out, size_t n);   // link resource
// The player's input on this run (NxgluePortInput): 1 off, 0 on (the knob NXGLUE_DEBUG_SCRIPT=no_user_input says so), -1 no rule
// applies (input-host's own: off while a script is set). p NULL: the library rule; env: a knob by suffix
int nxglue_port_no_user_input(const NxgluePort *p, const char *(*env)(const char *suffix));

#define NXGLUE_PORT_MAX_BUILDS 8

// ---- derive.c
// 0: the struct is usable; else a message in why (size or abi out of range, a required name / hook / setting missing)
int nxglue_port_check(const NxgluePort *p, const NxgluePortLink *link, char *why, size_t n);
// the setup's facts from the profile (D5): the title id text, the build ids and versions (NXRT_BUILD_DEV rows only
// with dev_versions), the exefs parts (every module but main that is not OPTIONAL / ONLY_IF_LIFTED)
typedef struct NxgluePortSetupFacts {
    char title_id[17];
    uint8_t build_ids[NXGLUE_PORT_MAX_BUILDS][8];
    const char *versions[NXGLUE_PORT_MAX_BUILDS];
    uint32_t n_builds;
    const char *parts[NXRT_MAX_MODULES + 1];         // NULL-ended
} NxgluePortSetupFacts;
void nxglue_port_setup_facts(const NxgluePort *p, bool dev_versions, NxgluePortSetupFacts *out);
// D8: the fatal box's mods paragraph
const char *nxglue_port_mods_note(const NxgluePort *p);
extern const char nxglue_port_mods_note_default[];
// D9: the audren work buffer (the knob's text wins when it is a number > 0)
uint64_t nxglue_port_work_buffer(const NxgluePort *p, const char *knob);

// ---- args.c (D6)
typedef struct NxgluePortArgs {
    bool list_settings, build_romfs;
    bool build_only, help;   // --build-only, --help / -h
    int fullscreen;          // --fullscreen 1, --windowed 0, neither -1 (the last one wins)
    const char *prepare;     // --prepare-shaders <x>
    const char *dump;        // --dump <dir>
    const char *data_root;   // --data-root <dir> (the entry sets NXGLUE_DATA_ROOT)
    const char *root;        // the game folder: a positional argument or --build-dir (realpath when it exists), else the dev marker
} NxgluePortArgs;
extern const char nxglue_port_usage[];   // --help (a printf format: %s the program's name)
// root_buf holds a resolved positional root (n bytes, PATH_MAX is enough)
void nxglue_port_parse_args(const NxgluePort *p, int argc, char **argv, NxgluePortArgs *out, char *root_buf, size_t n);

// ---- state.c
// set the running port (nxglue_port_run, and tests); the env lookup and the knob names use it
void nxglue_port__set(const NxgluePort *p, const NxgluePortLink *link);
const NxgluePortLink *nxglue_port__link(void);
// D10: the settings layer, then cfg_env (no settings env hook), then the environment <P>_<suffix>; GAME_LIB falls back
// to the library the setup made
const char *nxglue_port_env(const char *suffix);
void nxglue_port__set_setup_gamelib(const char *lib);
// the environment name <P>_<suffix> in buf
const char *nxglue_port_knob_name(const NxgluePort *p, const char *suffix, char *buf, size_t n);
// tests: the env lookup without the core/port/config aggregator (state.c calls it through this pointer; port.c sets cfg_env)
extern const char *(*nxglue_port__cfg_env)(const char *suffix);
void nxglue_port__reboot_done(void);   // the entry, after a teardown
// the window's title: the game's official title from the player's own control data (port.c, sys-host CONTRACTS 6.3)
// once the game files are ready, else names.app_name
const char *nxglue_port__window_title(void);
// defaults_nvnset.c: gfxhost_util_profile_use (its header and gfxhost.h are not included together)
void nxglue_port__game_size_bind(void);   // the hook rows' game size kinds: gfx-host's pick (core/rt CONTRACTS 16.1)
int nxglue_port__gfx_profile_use(const char *path);
// app.c: the run's profile file (nxglue_port_profile_file / the unit folder's; NULL = the libraries' default) and the
// selected unit's data folder (nxglue_port_unit_dir; NULL = none)
const char *nxglue_port__profile_path(void);
const char *nxglue_port__unit_dir_path(void);
extern const char *g_romfs_dir;        // (compat: <root>/romfs, state.c; the port's fs / movie / gfx-host glue read it)

// ---- hooktable.c (NxgluePort.hook_table; CONTRACTS core/port 6.9): core/rt's hook rows parsed at settings init
int nxglue_port__hooks_add(const NxgluePort *p);   // 0: none or parsed; -1: refused (logged)
bool nxglue_port__hooks_on(void);                   // rows parsed (the link installs them at kernel ready)
bool nxglue_port__hooks_drs_lever(void);            // a write_while row on drs_off: the library registers the lever

// ---- the port-table fields (NxgluePort.gfx / .warp / .on_game_tick; CONTRACTS core/port 6.3-6.5)
// derive.c (no other library: the gfx-host / sys-host values by value, checked in defaults.c)
#define NXGLUE_PORT_TIMING_LAST      3u   // GFXHOST_TIMING_MIXED
#define NXGLUE_PORT_FR_KNOWN         3u   // GFXHOST_FR_LIBRARY_PACES | GFXHOST_FR_CATCHUP
#define NXGLUE_PORT_DRS_GPU_TIMER    1u   // GFXHOST_GAME_DRS_LEVER_GPU_TIMER
#define NXGLUE_PORT_DRS_FROZEN       2u   // GFXHOST_GAME_DRS_LEVER_GPU_FROZEN (gap drs-lever-frozen)
#define NXGLUE_PORT_DRS_KNOWN        (NXGLUE_PORT_DRS_GPU_TIMER | NXGLUE_PORT_DRS_FROZEN)   // every GFXHOST_GAME_DRS_LEVER_* bit
#define NXGLUE_PORT_WARP_MAX_UNLOCKS 32   // SYSHOST_WARP_MAX_UNLOCKS
int nxglue_port__table_check(const NxgluePort *p, char *why, size_t n);         // 0 ok, else 1 and why
const char *nxglue_port_lever_name(const NxgluePort *p, char *buf, size_t n);   // "<prefix lowercased>_lever"
bool nxglue_port_tick_due(uint64_t frame, uint64_t last);                       // the tick's once-per-present rule
bool nxglue_port_warp_path_ok(const char *path);                                 // a NxgluePortWarpFile path is safe
// defaults.c: this boot's warp-files folder for the RomFS open's top layer (services.c), NULL: none (no warp armed)
const char *nxglue_port__warp_romfs(void);
// state.c: run at the end of the quit's save step (defaults.c: the warp-files folder goes); NULL: none
extern void (*nxglue_port__quit_cleanup)(void);
// defaults.c: at NXRT_BOOT_KERNEL_READY, before the port's on_boot (after_port false: the lever, the frame rate) and
// after it (true: syshost_warp_init with the data root); other stages: nothing
void nxglue_port__table_boot(int stage, bool after_port, const char *data_root);

// ---- values.c (NxgluePort.values; CONTRACTS core/port 6.6): the game values table over core/rt's cheats engine
#define NXGLUE_PORT_VALUES_MAX_BYTES 65536u   // = NXRT_CHEATS_MAX_BYTES (checked in values.c)
const NxgluePortValues *nxglue_port__values(const NxgluePort *p);   // NULL: no table (or a shorter struct)
int nxglue_port__values_check(const NxgluePort *p, char *why, size_t n);   // 0 ok, else 1 and why (derive.c)
// settings init, before cfg_resolve: parse (build not known yet: address rows locked) + cfg_add_list. 0 ok / none, -1
int nxglue_port__values_add(const NxgluePort *p);
void nxglue_port__values_bind(void);   // after cfg_resolve: the saved values into the table (cfg_bind_library)
// kernel ready (the main is loaded): the same table again with the main's build ID and base (the gate opens or stays shut)
void nxglue_port__values_boot(const uint8_t *build_id, uint32_t build_id_len, uint64_t main_base);
bool nxglue_port__values_on(void);    // a table is loaded
void nxglue_port__values_tick(void);  // the game tick: the write rows (before the port's on_game_tick)
void nxglue_port__values_reset_for_tests(void);
// NxgluePort.text_driver (CONTRACTS core/port 6.7; SHAPE text-crawl): the field checks (derive.c), and the kernel-ready
// install after nxglue_port__values_boot: needs the table's `text_speed` row and the link's text_install
int nxglue_port__text_check(const NxgluePort *p, char *why, size_t n);
uint32_t nxglue_port__text_boot(const NxgluePort *p, const NxgluePortLink *link);

// ---- derive.c (r2 defaults)
const char *nxglue_port_default_ini_name(const NxgluePort *p, char *buf, size_t n);
// gfx-host's port-origin defaults (defaults_nvnset.c): the library's list, then the port's (NxgluePortLink
// .nvn_defaults), both NULL-ended "GFXHOST_<X>=<value>"; the port's replaces the library's of the same key. Writes
// the keys (copied) and the values (pointers into the lists); returns the count (<= cap); *bad = entries skipped
uint32_t nxglue_port_nvn_defaults(const char *const *lib, const char *const *port, char (*keys)[64], const char **vals,
                                  uint32_t cap, uint32_t *bad);
// the NXGLUE_WIN_* bits (nxglue.h) by value: derive.c includes no nxglue header (checked in t_port_defaults)
#define NXGLUE_PORT_WIN_HIDDEN      0x01u
#define NXGLUE_PORT_WIN_FULLSCREEN  0x02u
#define NXGLUE_PORT_WIN_NO_ACTIVATE 0x04u
void nxglue_port_default_window_cfg(const char *(*env)(const char *suffix), bool fullscreen, uint32_t *flags, int32_t *w, int32_t *h);
// state.c: the settings layer the quit saves through (port.c sets the effective one: the port's or the default)
extern const NxgluePortSettings *nxglue_port__settings;

// ---- services.c: the library services (sys-host syshost_services.h) once the bridge runs; game_root is the entry's
// game-folder buffer (read at the first RomFS open)
void nxglue_port__services_setup(const NxgluePort *p, const NxgluePortLink *link, const char *game_root);
// the setup chose another game folder (--dump, the setup page): the RomFS opens there (12-10: it kept the default
// "extracted" of the data root); _root: the folder the RomFS opens from
void nxglue_port__services_game_root(const char *game_root);
const char *nxglue_port__services_root(void);
// args.c: a path made absolute (realpath when it exists, else the working directory + path); out or path itself
const char *nxglue_port__abs_path(const char *path, char *out, size_t n);

// ---- defaults_rt.c (shape entry-defaults d + e): what the default entry hands core/rt
// the library mods list for this port (prefix names.env_prefix, mods-state.ini in ini_path's folder; NULL: the data root)
void nxglue_port__mods_optin(const NxgluePort *p, const char *ini_path);
void nxglue_port__mods_reset_for_tests(void);
// the movie binder's player input (core/rt bridge NxrtMovieInput) over this input-host instance and sys-host's row
struct InputhostInstance;
void nxglue_port__movie_input_register(struct InputhostInstance *ih);

// ---- buttons.c (burndown row 73): button prompts follow player 1's pad. push = nxglue_buttons_push + one run-log line;
// pump drains input-host's event queue and pushes once when a family / capture / device event came (1 = pushed)
struct SyshostInstance;
void nxglue_port__buttons_push(struct SyshostInstance *hos, struct InputhostInstance *ih, const char *why);
int nxglue_port__buttons_pump(struct SyshostInstance *hos, struct InputhostInstance *ih);

// ---- games.c + games_ui.c (ports-in-monorepo U3): the app's game list
// the command line without a window (app.c): --games, --add-game <path> [--no-build], --write-launchers <target> [--launcher-dir d]
typedef struct NxglueAppCli {
    const char *library;           // --library <dir> (NULL: the default folder, nxglue_app_library_dir)
    const char *add;               // --add-game <path>
    const char *write_launchers;   // --write-launchers board|desktop
    const char *launcher_dir;      // --launcher-dir <dir> (NULL: the ports folder / ~/.local/share/applications)
    const char *code;              // --port <code>: write that game's entry only
    bool no_build;                 // --no-build: add only (else the unit's setup runs with the dump: nxglue_app__exec_unit)
    int (*exec_unit)(const char *code, const char *dump);
} NxglueAppCli;
int nxglue_app_games_cli(const NxglueAppCli *c);
// per-game frontend entries from the launcher template in the app (share/nxglue/launcher): entries written, -1 a failure
int nxglue_app_write_launchers(const char *library, const char *target, const char *out_dir, const char *only_code, FILE *report);
// app.c: run a unit in place of this process (execv of the executable holding it: --port <code> [--dump <dump>] + the
// run's --fullscreen / --windowed); returns only on failure (1)
int nxglue_app__exec_unit(const char *code, const char *dump);
// its argv (exe --port <code> --data-root <list root>/games/<code> [--dump <absolute dump>] [window flag]); cap >= 12;
// the argument count, -1 no data folder (CONTRACTS core/port 2.5)
int nxglue_app__unit_argv(const char *exe, const char *code, const char *dump, char **av, int cap);
// app.c: the app's guest windows (CONTRACTS core/port 2.4): every unit's layout window, the ones that overlap or touch
// merged (A64 units: one range, lowest guest_lo .. highest guest_hi; an A32 unit: the low 4 GB, a range of its own), sorted,
// into lo[] / hi[] (at most cap; -1: more); the count. *first: the first unit's port (its knobs name the re-exec counter),
// NULL when the link holds no unit (count 0)
int nxglue_app__guest_windows(uint64_t *lo, uint64_t *hi, int cap, const NxgluePort **first);
// port.c: reserve lo..hi as the guest window (nxglue_port_reserve_guest with a given range; app_main.c's constructor)
void nxglue_port__reserve_window(const NxgluePort *p, uint64_t lo, uint64_t hi);
// app.c -> the entry: the list instead of the setup (the host unit only lends its window); NULL: no list
const char *nxglue_port__list_library(void);
const char *nxglue_port__list_shots(void);
const char *nxglue_port__list_shot_add(void);
struct GfxhostInstance;
struct SDL_Window;
typedef struct NxglueListUi {
    struct GfxhostInstance *inst;
    void *user;
    void (*open_window)(void *user);
    struct SDL_Window *(*window)(void *user);
    int (*quit_signalled)(void *user);
    bool desktop;                  // Back + Start quits (boards: the OS owns that chord)
    const char *library, *shots, *shot_add;
} NxglueListUi;
// games_ui.c (Linux): 1 = run unit `code` (with `dump` for a game just added), 0 = the player quit
int nxglue_port__games_screen(const NxglueListUi *ui, char *code, size_t code_n, char *dump, size_t dump_n);
