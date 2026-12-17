// core/port: the entry's flow (nxglue_port_run). The order is the first ports' main.c of 11-22, which every port
// moves to (proposal section 3, D1-D13):
//   sys-host's platform layer (log, quit handler, CPU check) -> the port's loop (nxglue) -> the arguments -> the data
//   root -> the settings -> --list-settings / --prepare-shaders -> core/rt (profile, host table, CPU binder) with the
//   audio-host and sys-host bridges -> the first-launch setup (Linux) -> for (;;) { boot; window loop; teardown;
//   counters line }.
// The quit is nxglue's sequence (the port's loop_init binds nxglue_port_bind_quit): it never returns here.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include <SDL3/SDL.h>

#include "config.h"              // core/port/config: the settings aggregator (cfg_env, cfg_list_settings, ...)
#include "syshost_gamedata.h"
#include "syshost_plat.h"
#include "nxglue.h"
#include "nxglue_rt_bridge.h"
#include "audiohost_out_sdl.h"
#include "syshost.h"
#include "syshost_movie_loop.h"   // (syshost_movie_profile_use: the movie archive's embedder-facing header)
#include "inputhost.h"
#include "port_int.h"
#if defined(__linux__)
#include "gfxhost.h"
#include "nxglue_setup.h"
#endif

static const NxgluePort *P;
static const NxgluePortLink *L;
// the effective pieces (r2): the port's, or the library defaults for the NULL ones (defaults.c)
static const NxgluePortSettings *S;

// The port profile file of this run (CONTRACTS section 3 step 0; shared/profile; set in app.c): the entry hands it to
// every library's reader before any library call.
// libsyshost_movie.a is linked only by ports that play movies (NXGLUE_USE sys-host-movie)
#pragma weak syshost_movie_profile_use

static void profile_hand_in(void) {
    const char *p = nxglue_port__profile_path();
    int rs = syshost_profile_use(p);
    int rg = nxglue_port__gfx_profile_use(p);   // (defaults_nvnset.c: gfx-host's util header is not included here)
    int ri = (int)inputhost_profile_use(p);
    int rm = syshost_movie_profile_use ? syshost_movie_profile_use(p) : 0;
    if (rs || rg || ri || rm)   // (a port whose constructor made an instance read the profile first: that file stays)
        fprintf(stderr, "[port] profile %s: not taken by every library (sys-host %d, gfx-host %d, input-host %d, movie %d)\n",
                p ? p : "(default)", rs, rg, ri, rm);
    else if (p) fprintf(stderr, "[port] profile %s\n", p);
}
static void (*X_paths_init)(void);
static const char *(*X_data_root)(void);
static bool (*X_resource)(const char *, const char *, char *, size_t);
static struct GfxhostInstance *g_nvn;
struct GfxhostInstance *nxglue_port_gfxhost(void) { return g_nvn; }
static char g_root[1200];        // the game folder nxrt_boot reads exefs/ from (the setup may change it)

#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define FATAL(...) (fprintf(stderr, "FATAL: " __VA_ARGS__), L->fatal_trace(), exit(1))

bool nxglue_port_quit_signalled(void) { return syshost_plat_quit_requested() != 0; }
bool rt_quit_signalled(void);
bool rt_quit_signalled(void) { return nxglue_port_quit_signalled(); }   // (compat: the port's om_window.c, input glue)

// ---- the guest window (D12): before anything else can map there (the instantiation header's constructor)
void nxglue_port_reserve_guest(const NxgluePort *p) { nxglue_port__reserve_window(p, p->rt.layout.guest_lo, p->rt.layout.guest_hi); }
void nxglue_port__reserve_window(const NxgluePort *p, uint64_t lo, uint64_t hi) {
    if (syshost_plat_reserve_guest(lo, hi)) return;
    char name[128];
    nxglue_port_knob_name(p, "REEXEC", name, sizeof name);
    const char *tries = getenv(name);
    int n = tries ? atoi(tries) : 0;
    if (n >= 20) {
        fprintf(stderr, "FATAL: guest address range %llx-%llx is not free\n", (unsigned long long)lo, (unsigned long long)hi);
        exit(1);
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", n + 1);
#ifdef _WIN32
    _putenv_s(name, buf);
#else
    setenv(name, buf, 1);
#endif
    syshost_plat_exec(NULL);
    perror("re-exec");
    exit(1);
}

// ---- sys-host's platform layer with this port's names (D2 the quit handler, D3 the x86-64-v3 check)
static const char *fatal_extra(const char *fatal_line) {
    (void)fatal_line;
    return nxrt_mods_applied() ? nxglue_port_mods_note(P) : NULL;   // (D8)
}
#ifndef _WIN32
static void show_fatal(const char *title, const char *text) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, text, NULL); }
#endif
static void plat_init(void) {
    SyshostPlatConfig c = {
        .size = sizeof c, .abi = NXGLUE_ABI,
        .flags = SYSHOST_PLAT_F_QUIT_HANDLER
#if defined(__x86_64__) || defined(_M_X64)
               | SYSHOST_PLAT_F_REQUIRE_X86V3   // (the lifted code is built for x86-64-v3)
#endif
        ,
        .env_prefix = P->names.env_prefix, .app_name = P->names.app_name, .exe_label = P->names.exe_label,
        .data_dir_name = P->names.data_dir_name, .bundle_id = P->names.bundle_id, .log_name = P->names.log_name,
        .fault_watch = L->fault_watch, .fault_report = L->fault_report, .fatal_trace = L->fatal_trace,
        .host_fn_name = L->host_fn_name, .fatal_extra = fatal_extra,
#ifndef _WIN32
        .show_fatal = show_fatal,   // (Windows: sys-host's MessageBox)
#endif
    };
    int e = syshost_plat_init(&c);
    if (e != SYSHOST_OK) { fprintf(stderr, "FATAL: sys-host platform layer: init failed (%d)\n", e); exit(1); }
}

// ---- core/rt's host table
static void h_fatal(void *ctx, const char *text) { (void)ctx; fprintf(stderr, "FATAL: %s", text); L->fatal_trace(); }
static const char *h_env(void *ctx, const char *suffix) { (void)ctx; return nxglue_port_env(suffix); }
static uint64_t h_now_ns(void *ctx) { (void)ctx; return syshost_plat_now_ns(); }
static void h_commit(void *ctx, uint64_t addr, uint64_t size) { (void)ctx; syshost_plat_commit(addr, size); }
static bool h_reset_guest(void *ctx, uint64_t lo, uint64_t hi) { (void)ctx; return syshost_plat_reset_guest(lo, hi); }
static void h_thread_name(void *ctx, const char *name) {
    (void)ctx;
    if (!P->host_thread_prefix) { syshost_plat_thread_name(name); return; }
    char b[64];
    snprintf(b, sizeof b, "%s%s", P->host_thread_prefix, name);
    syshost_plat_thread_name(b);
}
static void h_thread_class(void *ctx, int prio) { (void)ctx; syshost_plat_thread_guest(prio); }   // (big cores)
static void h_quit(void *ctx, const char *why) { (void)ctx; nxglue_quit(why); }
static bool h_quitting(void *ctx) { (void)ctx; return nxglue_quitting() || nxglue_port_quit_signalled(); }
static uint64_t h_host_symbol(void *ctx, const char *name) { (void)ctx; return L->host_symbol(name); }
static uint64_t h_stub_symbol(void *ctx, const char *name) { (void)ctx; return L->stub_symbol(name); }
static bool h_resource_path(void *ctx, const char *name, char *out, size_t cap) { (void)ctx; return X_resource(name, NULL, out, cap); }
static void h_entry_args(void *ctx, uint32_t thread_handle, uint32_t nargs, uint64_t args[5]) {
    (void)ctx;
    L->entry_args(thread_handle, nargs, args);
}
// The library audio output's values (r2 default, NxrtAudioBridgeConfig getters): sys-host's [audio] menu rows; before
// sys-host exists (the output is made first) the rows' defaults
static const char *a_device(void *ctx) {
    (void)ctx;
    static _Thread_local char d[256];
    struct SyshostInstance *h = nxrt_bridge_hos();
    if (!h || syshost_menu_get(h, "audio_device", NULL, d, sizeof d, NULL) != SYSHOST_OK) d[0] = 0;
    return d;
}
static uint32_t a_volume(void *ctx) {
    (void)ctx;
    int32_t v = 100;
    struct SyshostInstance *h = nxrt_bridge_hos();
    if (h && syshost_menu_get(h, "volume", &v, NULL, 0, NULL) != SYSHOST_OK) v = 100;
    return v < 0 ? 0 : (uint32_t)v;
}
static int a_reverb(void *ctx) {
    (void)ctx;
    int32_t v = 1;
    struct SyshostInstance *h = nxrt_bridge_hos();
    if (h && syshost_menu_get(h, "reverb", &v, NULL, 0, NULL) != SYSHOST_OK) v = 1;
    return v != 0;
}
// The window and gfx-host's device first, then gfx-host's guest-memory decisions before any game thread runs; the
// settings once the modules are in; the dispatcher's tables once the kernel is. Then the port's own step.
static void h_on_boot(void *ctx, int stage) {
    (void)ctx;
    if (stage == NXRT_BOOT_BEFORE_LOAD) { nxglue_port_default_window_init(); if (L->guest_heap_prepare) L->guest_heap_prepare(); }
    else if (stage == NXRT_BOOT_LOADED) { S->load(); if (nxrt_bridge_audio_output()) nxrt_bridge_audio_apply(); }
    else if (stage == NXRT_BOOT_KERNEL_READY) L->dispatch_init();
    nxglue_port__table_boot(stage, false, NULL);       // NxgluePort.gfx: the lever, the frame rate (kernel ready)
    if (stage == NXRT_BOOT_KERNEL_READY) nxglue_port__text_boot(P, L);   // NxgluePort.text_driver (after the values gate)
    if (stage == NXRT_BOOT_KERNEL_READY && nxglue_port__hooks_on() && L->hooks_install) {   // .hook_table
        nxglue_port__game_size_bind();   // (the game size rows: gfx-host's pick)
        L->hooks_install(P);
    }
    if (P->hooks.on_boot) P->hooks.on_boot(stage);
    nxglue_port__table_boot(stage, true, X_data_root());   // NxgluePort.warp: syshost_warp_init (kernel ready)
}
// the menu's Mods tab: which mods are switched off (the settings file; loads once)
static bool h_mod_off(void *ctx, const char *id) {
    (void)ctx;
    S->load();
    return S->mod_off ? S->mod_off(id) : false;
}
static void h_mod_set_off(void *ctx, const char *id, bool off) {
    (void)ctx;
    if (!S->mod_set_off) return;
    S->mod_set_off(id, off);
    S->save();
}
static NxrtHost g_host;

static void rt_start(const char *root) {
    snprintf(g_root, sizeof g_root, "%s", root);
    g_host = (NxrtHost){
        .size = sizeof(NxrtHost), .abi = NXGLUE_ABI,
        .fatal = h_fatal, .env = h_env, .now_ns = h_now_ns, .commit = h_commit, .reset_guest = h_reset_guest,
        .thread_name = h_thread_name, .thread_class = h_thread_class, .quit = h_quit, .quitting = h_quitting,
        .host_symbol = h_host_symbol, .stub_symbol = h_stub_symbol, .resource_path = h_resource_path,
        .entry_args = h_entry_args, .on_boot = h_on_boot, .mod_off = h_mod_off, .mod_set_off = h_mod_set_off,
        .hle_alloc = L->hle_alloc,
    };
    NxrtConfig cfg = {
        .size = sizeof(NxrtConfig), .abi = NXGLUE_ABI,
        .profile = &P->rt, .cpu = L->cpu, .host = &g_host, .data_root = g_root,
        .preempt_word = L->preempt_word, .resets = L->resets, .nresets = L->nresets,
    };
    NxrtErr e = nxrt_init(&cfg);
    if (e) FATAL("core/rt: nxrt_init failed (error %d)\n", (int)e);
    // the kernel personality (CONTRACTS 6.8): before any guest thread
    if (NXGLUE_PORT_HAS(P, kernel) && P->kernel && (e = nxrt_personality_set(P->kernel)))
        FATAL("core/rt: the kernel personality was refused (error %d)\n", (int)e);
    // audio-host (one instance for the process) on the kernel with the port's output, then sys-host, which forwards
    // the audio services to it and is the IPC provider. Both read the port's knobs (<P>_ prefix). The bridge makes audio-host's library output (SDL3) and keeps it on sys-host's [audio] rows
    // (Audio output, Volume, Reverb: at the settings load and before each RequestUpdate).
    {
        NxrtAudioBridgeConfig ac = {
            .size = sizeof ac, .abi = NXGLUE_ABI, .settings_prefix = P->names.env_prefix, .guest_abi = L->guest_abi,
            .work_buffer = nxglue_port_work_buffer(P, nxglue_port_env("AUDREN_WORK_BYTES")),
            .backend = audiohost_out_backend_sdl(), .data_root = g_root,
            .audio_device = a_device, .volume_percent = a_volume, .reverb = a_reverb,
        };
        if ((e = nxrt_bridge_audio_init(&ac))) FATAL("audio-host: the core/rt bridge did not start (error %d)\n", (int)e);
    }
    NxrtHosBridgeConfig hc = {
        .size = sizeof hc, .abi = NXGLUE_ABI, .settings_prefix = P->names.env_prefix, .guest_abi = L->guest_abi,
        .services = NXGLUE_PORT_HAS(P, services) ? P->services : NULL,   // (NXGLUE_DEBUG_TEST=services wins)
    };
    if ((e = nxrt_bridge_hos_init(&hc))) FATAL("sys-host: the core/rt bridge did not start (error %d)\n", (int)e);
    nxglue_port__services_setup(P, L, g_root);   // (sys-host: the library services, on for a port without copies)
}

// ---- the game files (D4 / D5): the dump's exefs/main is a known build, its romfs/ has the marker, game code exists
static bool setup_ready(const char *root) {
    char p[1300], why[600];
    // a game file through a plug-in (gamedata.src or NXGLUE_GAMEDATA): its code files to exefs/ first (design s6)
    const char *ov = getenv("NXGLUE_GAMEDATA");
    if (ov && !*ov) ov = NULL;
    if (syshost_gamedata_exefs(root, ov, why, sizeof why) < 0) LOG("[setup] gamedata: %s\n", why);
    snprintf(p, sizeof p, "%s/exefs/main", root);
    if (!nxrt_peek_build(p)) { LOG("[setup] %s: not a supported version of %s\n", p, P->names.app_name); return false; }
    struct stat st;
    snprintf(p, sizeof p, "%s/romfs/%s", root, P->setup.romfs_marker ? P->setup.romfs_marker : "");
    if (stat(p, &st) != 0 && syshost_gamedata_has(root, ov, P->setup.romfs_marker ? P->setup.romfs_marker : "") != 1) {
        LOG("[setup] %s: no romfs/ folder and no game file (gamedata.src)\n", root);
        return false;
    }
    if (!nxrt_gamelib_present(root)) { LOG("[setup] no game code for this build: make gen && make\n"); return false; }
    return true;
}

// ---- the game's identity (sys-host CONTRACTS 6.3): official title and icon from <root>/control in the player's own
// dump, read at run time and never shipped. No control data (normal: extraction tools do not always write it): the
// port's own name stays, nothing is logged. The title goes to the window; <data root>/identity/<log_name>.png + .title
// are written for the OS menu (on the player's machine only).
static SyshostGameIdentity g_ident;
const char *nxglue_port__window_title(void) {
    return g_ident.title[0] ? g_ident.title : nxglue_port__list_library() ? "nxglue" : P->names.app_name;   // (U3: the game list's window)
}
static void game_identity(const char *root) {
    struct SyshostInstance *h = nxrt_bridge_hos();
    char dir[1300];
    if (!h || (size_t)snprintf(dir, sizeof dir, "%s/control", root) >= sizeof dir) return;
    SyshostGameIdentity id = {.size = sizeof id};
    if (syshost_game_identity_dir(h, dir, 0, &id) != SYSHOST_OK) return;
    g_ident = id;
    syshost_system_game_identity(h, &g_ident);
    if (nxglue_window()) SDL_SetWindowTitle(nxglue_window(), g_ident.title);   // (the setup screens opened it)
    const char *data = X_data_root();
    if (!data || (size_t)snprintf(dir, sizeof dir, "%s/identity", data) >= sizeof dir) return;
#ifdef _WIN32
    _mkdir(dir);        // (exists already: fine; the export reports a missing folder)
#else
    mkdir(dir, 0755);   // (exists already: fine; the export reports a missing folder)
#endif
    syshost_game_identity_export(h, dir, P->names.log_name);
}

#if defined(__linux__)
// Linux: the first-launch setup (core/binders/nxglue_setup.h: sys-host's engine, gfx-host's screens) with the facts
// derived from the profile. 1: boot with root set; 0: the player quit.
static void s_log(void *user, const char *line) { (void)user; LOG("%s\n", line); }
static void s_music_changed(void *user, uint32_t on) { (void)user; cfg_set("setup.setup_music", (int32_t)on); cfg_save_now(); }
static void s_open_window(void *user) { (void)user; nxglue_port_default_window_init(); }
static SDL_Window *s_window(void *user) { (void)user; return nxglue_window(); }
static int s_quit(void *user) { (void)user; return nxglue_port_quit_signalled(); }
const struct SetdescList *nxglue_port_setup_settings(void) { return nxglue_setup_settings(NXGLUE_SETUP_LIST_NO_JOBS); }   // (Build speed: sys-host's [system] setup_jobs row, defaults.c)
static int port_setup(const char *dump_arg, char *root, size_t n) {
    static char data[1100], builder[1100];
    static const SetdescList *lists[32];
    static NxgluePortSetupFacts f;
    snprintf(data, sizeof data, "%s", X_data_root());
    const char *be = nxglue_port_env("NXGLUE_DEBUG_TEST:gamebuild.builder");   // (a dev tree's builder folder)
    snprintf(builder, sizeof builder, "%s", be ? be : "");
    uint32_t nl = 0;
    for (uint32_t i = 0; i < cfg_list_count() && nl < 32; i++)
        if (cfg_wrapped(i)) lists[nl++] = cfg_wrapped(i);
    nxglue_port_setup_facts(P, nxglue_port_env("NXGLUE_DEBUG_TEST:dev_versions") != NULL, &f);
    // gamebuild.profile: the player's NXGLUE_DEBUG_TEST=gamebuild.profile, else an app unit's folder, else "" (beside the executable)
    static char gb_profile[1100];
    const char *gp = nxglue_port_env("NXGLUE_DEBUG_TEST:gamebuild.profile"), *ud = nxglue_port__unit_dir_path();
    if (gp) snprintf(gb_profile, sizeof gb_profile, "%s", gp);
    else if (ud) snprintf(gb_profile, sizeof gb_profile, "%s/gamebuild.profile", ud);
    else gb_profile[0] = 0;
    NxglueSetupGame g = {
        .size = sizeof g, .game = P->names.app_name, .lib_id = P->rt.gamelib_id,
        .expect = {.size = sizeof(SyshostDumpExpect), .n_build_ids = f.n_builds, .title_id = f.title_id,
                   .build_ids = (const uint8_t (*)[8])f.build_ids, .exefs_parts = f.parts, .romfs_marker = P->setup.romfs_marker},
        .version_names = f.versions, .data_dir = data, .lib_name = P->rt.gamelib_name,
        .profile = gb_profile, .builder = builder,
        .hints = {.size = sizeof(SyshostSetupHints), .job_mb = 1024, .ram_floor_mb = 2048, .disk_bytes = 2000000000ull,
                  .seconds = P->setup.build_seconds},
        .lists = lists, .n_lists = nl,
    };
    const char *shots = nxglue_port_env("NXGLUE_DEBUG_SHOT:setup_shots");
    const char *api = getenv("NXGLUE_AUDIO_API");   // (null: no device stream, so no setup music either)
    NxglueSetupRun run = {
        .size = sizeof run,
#if defined(__x86_64__)
        .flags = NXGLUE_SETUP_F_DESKTOP,   // (boards: the OS owns Back + Start)
#endif
        .inst = g_nvn, .open_window = s_open_window, .window = s_window,
        .music = (uint32_t)(cfg_int("setup.setup_music", 1) != 0 && !(api && !strcmp(api, "null"))),
        .music_changed = s_music_changed, .quit_signalled = s_quit, .shots = shots, .log = s_log,
    };
    NxglueSetupBoot b;
    int rc = nxglue_setup_boot(&g, &run, dump_arg, &b);
    if (b.screens) cfg_save_now();   // (the options page's values: written before the game starts)
    if (rc != 1) return 0;
    snprintf(root, n, "%s", b.dump_dir);
    nxglue_port__set_setup_gamelib(b.lib);
    return 1;
}
#else
const struct SetdescList *nxglue_port_setup_settings(void) { return NULL; }
#endif

int nxglue_port_run(const NxgluePort *port, const NxgluePortLink *link, int argc, char **argv) {
    char why[300];
    if (nxglue_port_check(port, link, why, sizeof why)) { fprintf(stderr, "FATAL: nxglue port entry: %s\n", why); return 2; }
    P = port, L = link;
    nxglue_port__set(port, link);
    profile_hand_in();   // before any library call: each library reads its profile at its first lookup
    S = &nxglue_port_default_settings;
    nxglue_port__settings = S;
    const bool own_paths = L->paths_init != NULL;
    X_paths_init = own_paths ? L->paths_init : nxglue_port_default_paths_init;
    X_data_root = own_paths ? L->data_root : nxglue_port_default_data_root;
    X_resource = own_paths ? L->resource : nxglue_port_default_resource;
    nxglue_port__cfg_env = cfg_env;
    for (int i = 1; i < argc; i++)   // --help: the terminal, before anything starts (no window, no log)
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            const char *me = argv[0] ? argv[0] : P->names.app_name;
            const char *s = strrchr(me, '/');
            printf(nxglue_port_usage, s ? s + 1 : me);
            return 0;
        }
    int list_fd = -1;   // --list-settings: the terminal, before the platform layer sends stdout to the log (Windows: the log)
#ifndef _WIN32
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--list-settings") && list_fd < 0) list_fd = dup(1);
#endif
    // --data-root (absolute, args.c) as NXGLUE_DATA_ROOT before the platform layer: its log policy puts the log in
    // <data root>/logs (12-10: the list's and the game's log went into the install's usr/bin/logs)
    static char arg_root[4096];
    NxgluePortArgs a;
    nxglue_port_parse_args(P, argc, argv, &a, arg_root, sizeof arg_root);
    if (a.data_root) {
#ifdef _WIN32
        _putenv_s("NXGLUE_DATA_ROOT", a.data_root);
#else
        setenv("NXGLUE_DATA_ROOT", a.data_root, 1);
#endif
    }
    plat_init();
    // gfx-host instance: the library over the default host table
    g_nvn = L->gfxhost_default();
    if (!g_nvn) FATAL("gfx-host: no instance (gfxhost_create failed)\n");
    nxglue_port_default_loop_init();   // (nxglue core: the window, the loop, the quit sequence; before the setup screens, which may quit)
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);  // the Windows CRT treats _IOLBF as full buffering
#else
    setvbuf(stderr, NULL, _IOLBF, 0);
#endif
    X_paths_init();                  // the data root becomes the working directory (sys-host paths by default)
    // --fullscreen / --windowed: the video.fullscreen setting for this run, as a --set after the player's own
    static char *set_argv[260];
    int set_argc = argc;
    char **sargv = argv;
    if (a.fullscreen >= 0 && argc + 3 <= (int)(sizeof set_argv / sizeof *set_argv)) {
        memcpy(set_argv, argv, (size_t)argc * sizeof *argv);
        set_argv[set_argc++] = (char *)"--set";
        set_argv[set_argc++] = (char *)(a.fullscreen ? "video.fullscreen=1" : "video.fullscreen=0");
        set_argv[set_argc] = NULL;
        sargv = set_argv;
    }
    S->init(set_argc, sargv);   // the settings: defaults, ini, env, --set
    if (a.list_settings) {           // (no window, no device; to the terminal, not the log)
        FILE *o = list_fd >= 0 ? fdopen(list_fd, "w") : NULL;
        if (S->list) S->list(o ? o : stdout);
        else cfg_list_settings(o ? o : stdout);
        if (o) fclose(o);
        return 0;
    }
    if (a.prepare) { LOG("--prepare-shaders: not in this build\n"); return 1; }
    if (a.build_romfs) { LOG("--build-romfs: not in this build\n"); return 1; }
    const char *root = a.root;
    rt_start(root);   // core/rt: profile, host table, CPU binder, the bridges; the setup reads its builds
#if defined(__linux__)
    if (nxglue_port__list_library()) {   // `nxglue` with no --port (U3): the game list in this window, then the chosen unit
        static char code[64], dump[1100];
        char why[200];
        if (!nxglue_setup__display(why, sizeof why)) {
            LOG("[games] the game list needs a display (%s): start a game with --port <code>, or nxglue --games\n", why);
            return 2;
        }
        NxglueListUi ui = {.inst = g_nvn, .open_window = s_open_window, .window = (struct SDL_Window * (*)(void *))s_window,
                           .quit_signalled = s_quit, .library = nxglue_port__list_library(), .shots = nxglue_port__list_shots(),
                           .shot_add = nxglue_port__list_shot_add()};
#if defined(__x86_64__)
        ui.desktop = true;   // (boards: the OS owns Back + Start)
#endif
        int rc = nxglue_port__games_screen(&ui, code, sizeof code, dump, sizeof dump);
        cfg_save_now();
        if (rc == 1) nxglue_app__exec_unit(code, dump);   // (returns only when the start failed)
        nxglue_quit(rc == 1 ? "game list: the game did not start" : "game list: quit");
        return rc == 1 ? 1 : 0;
    }
    static char setup_root[1200];
    if (a.dump || !setup_ready(root)) {   // (--dump: that folder, through the setup, never the data root's default)
        if (!port_setup(a.dump, setup_root, sizeof setup_root)) { nxglue_quit("setup screens: quit"); return 0; }
        root = setup_root;
        snprintf(g_root, sizeof g_root, "%s", root);   // (nxrt_init had the default folder: boot from the setup's)
        nxglue_port__services_game_root(g_root);       // (and the RomFS: rt_start gave the services the default folder; 12-10)
    }
#else
    if (!setup_ready(root)) {
        LOG("[setup] the game files in %s are not ready (no setup page in this build): see README.md\n", root);
        return a.build_only ? 1 : 0;
    }
#endif
    if (a.build_only) {   // (the setup ran when it was needed: the game files are ready)
        LOG("[setup] --build-only: the game files in %s are ready\n", root);
        nxglue_quit("--build-only: done");
        return 0;
    }
    if (!g_romfs_dir) {
        char romfs[1300];
        snprintf(romfs, sizeof romfs, "%s/romfs", root);
        g_romfs_dir = strdup(romfs);
    }
    // the CPU / GPU governors for the game run (sys-host plat, owner 12-12): boards, when the process may write them;
    // put back when the process ends on any path. Here, not before the game list or the setup: only the game runs on them
    syshost_plat_governors_start();
    game_identity(root);
    for (;;) {
        NxrtErr e = nxrt_boot(g_root);   // the window, the game code library, the modules, the kernel, the main thread
        if (e) FATAL("the game could not be started (core/rt error %d)\n", (int)e);
        nxglue_port_default_run();       // window and input on the main thread; returns when a reboot is requested
        // stop every guest thread, the reset hooks (services, HLE features, audio, gfx-host's reset), sys-host's
        // reset (the bridge), a fresh kernel, guest memory wiped; nxglue keeps the window alive meanwhile
        nxrt_teardown(nxglue_idle_pump);
        nxglue_port__reboot_done();
        nxglue_port_log_stats("after teardown");
    }
}
