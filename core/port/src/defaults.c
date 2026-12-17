// core/port: the library defaults a port gets for every NxgluePort field it leaves NULL (r2, CONTRACTS core/port 2.1):
// the settings layer (the core/port/config aggregator over the library lists), the loop (nxglue core with the
// sys-host, gfx-host, input-host and menu binders), the window and gfx-host's device in it, the window loop, and the
// data root (sys-host paths). A port that sets a field keeps its own; one that sets none needs no glue for these.
// The guest-side half (gfx-host's host table and entry points, which need the guest CPU) is the instantiation
// header's (nxglue_port_a64.h, NxgluePortLink.gfxhost_default). SPDX-License-Identifier: MIT
#include <errno.h>
#include <stdatomic.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "config.h"              // core/port/config: cfg_*
#include "syshost_paths.h"
#include "syshost_plat.h"        // syshost_plat_remove_tree: the warp-files run folder
#include "syshost_setup.h"       // SYSHOST_EXIT_DATA_ROOT
#include "syshost_setdesc.h"     // sys-host's menu rows as settings lists ([audio], [system])
#include "inputhost.h"
#include "inputhost_setdesc.h"
#include "switch_layout.h"       // input-host profiles: inputhost_switch_layout
#include "gfxhost.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "gfxhost_entry.h"
#include "gfxhost_menu.h"
#include "gfxhost_passes.h"      // NxgluePort.gfx.pass_rules: the rules, rows and saved choices
#include "gfxhost_drs.h"         // NxgluePort.gfx: the game DRS lever
#include "gfxhost_camera.h"      // gfxhost_present_count: the warp frame and the game tick
#include "gfxhost_settings.h"
#include "nxglue.h"
#include "nxglue_syshost.h"
#include "nxglue_gfxhost.h"
#include "nxglue_rt_bridge.h"     // nxrt_bridge_mods_page
#include "syshost_warp.h"        // NxgluePort.warp
#define NXGLUE_MENU_TEXT_DEFINE
#include "nxglue_menu.h"         // (includes nxglue_inputhost.h and nxglue_text.h)
#include "nxglue_hookrows.h"     // nxrt_game_size_live / _tick: the hook rows' live game size
#include "port_int.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)
_Static_assert(NXGLUE_PORT_WIN_HIDDEN == NXGLUE_WIN_HIDDEN && NXGLUE_PORT_WIN_FULLSCREEN == NXGLUE_WIN_FULLSCREEN &&
               NXGLUE_PORT_WIN_NO_ACTIVATE == NXGLUE_WIN_NO_ACTIVATE, "derive.c's window bits are nxglue's");

#ifdef GFXHOST_GAME_DRS_LEVER_GPU_FROZEN
#define NXGLUE_PORT__DRS_ALL (GFXHOST_GAME_DRS_LEVER_GPU_TIMER | GFXHOST_GAME_DRS_LEVER_GPU_FROZEN)
#else
#define NXGLUE_PORT__DRS_ALL GFXHOST_GAME_DRS_LEVER_GPU_TIMER
#endif
_Static_assert(NXGLUE_PORT_TIMING_LAST == GFXHOST_TIMING_MIXED && NXGLUE_PORT_FR_KNOWN == (GFXHOST_FR_LIBRARY_PACES | GFXHOST_FR_CATCHUP) &&
               NXGLUE_PORT_DRS_GPU_TIMER == GFXHOST_GAME_DRS_LEVER_GPU_TIMER && NXGLUE_PORT_DRS_KNOWN == NXGLUE_PORT__DRS_ALL &&
               NXGLUE_PORT_WARP_MAX_UNLOCKS == SYSHOST_WARP_MAX_UNLOCKS, "derive.c's port-table values are gfx-host's / sys-host's");

static const NxgluePort *dp(void) { return nxglue_port_profile(); }

// ---- settings (group E default): the aggregator over the library lists and the port's values rows (values.c);
// ini <data root>/<prefix lowercased>.ini
static const CfgPage k_pages[] = {
    {"display", "Display", SETDESC_AUD_PLAYER}, {"audio", "Audio", SETDESC_AUD_PLAYER},
    {"controls", "Controls", SETDESC_AUD_PLAYER}, {"system", "System", SETDESC_AUD_PLAYER},
    {"debug", "Debug", SETDESC_AUD_PLAYER},
};
static CfgPort g_cfg;
static char g_ini[96], g_ini_env[96], g_header[200];
atomic_int nxglue_port__cfg_ready;
#define g_cfg_ready nxglue_port__cfg_ready

static void on_ui(void *u, uint32_t ev) {
    (void)u;
    LOG("[config] settings UI %s\n", ev == CFG_UI_OPENED ? "opened: game input masked" : "closed: saving");
}

// ---- the port-table fields (CONTRACTS core/port 6.3-6.5), NULL for a shorter struct
static const NxgluePortGfx *pgfx(void) { const NxgluePort *p = dp(); return p && NXGLUE_PORT_HAS(p, gfx) ? &p->gfx : NULL; }
static const NxgluePortWarp *pwarp(void) {
    const NxgluePort *p = dp();
    return p && NXGLUE_PORT_HAS(p, warp) && p->warp.backend ? &p->warp : NULL;
}
// NxgluePort.warp_levels: the level select's table text (only with a warp backend; NULL: none)
static const char *pwarp_levels(void) {
    const NxgluePort *p = dp();
    return pwarp() && NXGLUE_PORT_HAS(p, warp_levels) ? p->warp_levels : NULL;
}

// ---- the port's post-pass rules (NxgluePort.gfx.pass_rules): the player's choices are [video] post_effects, a key no
// list owns (the gfxhost_pass_effects() string). The ini is read before the window: the saved string waits here until
// the rules are set.
static char g_fx_saved[256];
static atomic_int g_fx_ready;
static const char *pass_rules(void) { const NxgluePortGfx *g = pgfx(); return g ? g->pass_rules : NULL; }
static int fx_load(void *u, const char *sec, const char *key, const char *val) {
    (void)u;
    if ((*sec && strcmp(sec, "video")) || strcmp(key, "post_effects") || !pass_rules()) return 0;
    snprintf(g_fx_saved, sizeof g_fx_saved, "%s", val);
    struct GfxhostInstance *inst = nxglue_port_gfxhost();
    if (atomic_load(&g_fx_ready) && inst) gfxhost_pass_set_effects(inst, g_fx_saved);
    return 1;
}
static void fx_save(void *u, const char *sec, FILE *f) {
    (void)u;
    if (strcmp(sec, "video") || !pass_rules()) return;
    struct GfxhostInstance *inst = nxglue_port_gfxhost();
    const char *s = atomic_load(&g_fx_ready) && inst ? gfxhost_pass_effects(inst) : g_fx_saved;
    if (s && *s) fprintf(f, "post_effects = %s\n", s);
}
static void fx_mark(void *ctx, int32_t id, int32_t v) { (void)ctx, (void)id, (void)v; cfg_mark_dirty(); }
// (window init, before the menu is set): the rules, the saved choices, the Effects page
static void fx_menu(struct GfxhostInstance *inst) {
    const char *rules = pass_rules();
    if (!rules || !*rules) return;
    if (!gfxhost_pass_set_rules(inst, rules)) LOG("[effects] no post-pass rules taken\n");
    atomic_store(&g_fx_ready, 1);
    if (g_fx_saved[0]) gfxhost_pass_set_effects(inst, g_fx_saved);
    GfxhostMenuRow rows[24];
    uint32_t n = gfxhost_pass_rows(inst, rows, 24);
    for (uint32_t i = 0; i < n; i++) rows[i].apply = fx_mark;   // (the ini is written at the menu's close when dirty)
    if (n && gfxhost_menu_add_page(inst, "Effects", rows, n)) LOG("[effects] menu page not added\n");
}
static void d_settings_init(int argc, char **argv) {
    if (atomic_load(&g_cfg_ready)) return;
    const NxgluePort *p = dp();
    nxglue_port_default_ini_name(p, g_ini, sizeof g_ini);
    nxglue_port_knob_name(p, "SETTINGS", g_ini_env, sizeof g_ini_env);
    snprintf(g_header, sizeof g_header, "%s settings (edited from the in-game menu: F1, Esc, L3 + R3)", p->names.app_name);
    g_cfg = (CfgPort){
        .size = sizeof(CfgPort), .prefix = p->names.env_prefix, .ini_name = g_ini, .ini_env = g_ini_env,
        .header = g_header, .pages = k_pages, .page_count = sizeof k_pages / sizeof k_pages[0], .ui = on_ui,
        .extra_load = fx_load, .extra_save = fx_save,   // ([video] post_effects: the port's pass rules, if any)
    };
    uint32_t n = 0;
    const SetdescList *st = gfxhost_settings_static(&n);
    for (uint32_t i = 0; i < n; i++) cfg_add_list(&st[i], 0);
    const SetdescList *in = inputhost_setdesc_static(&inputhost_switch_layout);
    if (in) cfg_add_list(in, 0);
    // sys-host's menu rows: [audio] (volume, output device, reverb, movie audio) and [system] (language, region, ...),
    // registered before the ini is read; bound to the sys-host instance in menu_init (was each port's audio / system rows)
    for (int s = 0; s < SYSHOST_MENU_SECTIONS; s++) {
        const SetdescList *sh = syshost_setdesc_static(s);
        if (sh) cfg_add_list(sh, 0);
    }
    if (nxglue_port_setup_settings()) cfg_add_list(nxglue_port_setup_settings(), 1);   // ([setup] rows, Linux)
    nxglue_port__values_add(p);   // NxgluePort.values: the game values table ([cheats] / its #section; refusals logged)
    nxglue_port__hooks_add(p);    // NxgluePort.hook_table: the hook rows (installed at kernel ready; refusals logged)
    const NxgluePortWarp *w = pwarp();   // NxgluePort.warp.unlocks: sys-host's Gameplay > Cheats rows (bound in menu_init)
    const SetdescList *cheats = w && w->unlocks ? syshost_warp_unlock_settings(w->unlocks, w->nunlocks) : NULL;
    if (cheats && cfg_add_list(cheats, 0)) LOG("[warp] the settings layer refused the cheats (unlock) list\n");
    const SetdescList *levels = pwarp_levels() ? syshost_warp_level_settings(pwarp_levels()) : NULL;   // Level select rows
    if (levels && cfg_add_list(levels, 0)) LOG("[warp] the settings layer refused the level select list\n");
    if (cfg_resolve(&g_cfg, NULL, 0, argc, argv) != 0) LOG("[config] the settings tables have problems (config-check)\n");
    nxglue_port__values_bind();   // (the table's saved values into the engine; its rows reach the menu with the others)
    atomic_store(&g_cfg_ready, 1);
    // the library mods list (the Mods page in menu_init; the scan runs at its first use): mods-state.ini
    // beside the settings ini (was each port's mods init)
    nxglue_port__mods_optin(p, cfg_ini_path());
}
static void d_settings_load(void) {}   // (cfg_resolve read the ini; the library lists read their values when bound)
static void d_settings_save(void) { if (atomic_load(&g_cfg_ready)) cfg_save_now(); }
static int d_settings_list(FILE *out) { return cfg_list_settings(out); }
static const char *d_settings_env(const char *suffix) { return atomic_load(&g_cfg_ready) ? cfg_env(suffix) : NULL; }
const NxgluePortSettings nxglue_port_default_settings = {
    .init = d_settings_init, .list = d_settings_list, .load = d_settings_load, .save = d_settings_save,
    .env = d_settings_env,
};

// ---- the data root (H5 default): sys-host paths with the port's names; a root that cannot be used ends the process
// with SYSHOST_EXIT_DATA_ROOT and the reason (stderr and a message box)
void nxglue_port_default_paths_init(void) {
    const NxgluePort *p = dp();
    SyshostPathsConfig c = {
        .size = sizeof c, .env_prefix = p->names.env_prefix, .app_name = p->names.app_name,
        .data_dir_name = p->names.data_dir_name, .bundle_id = p->names.bundle_id,
        .flags = nxglue_port__unit_dir_path() ? SYSHOST_PATHS_F_PORTABLE_SUBDIR : 0,   // an app package's unit: its own folder
    };
    char why[1400] = "";
    int r = syshost_paths_init(&c, why, sizeof why);
    if (r == SYSHOST_PATHS_OK) return;
    if (!why[0]) snprintf(why, sizeof why, "The data folder cannot be used (%d)", r);
    LOG("FATAL: %s\n", why);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, p->names.app_name, why, NULL);
    exit(r == SYSHOST_PATHS_E_ROOT ? SYSHOST_EXIT_DATA_ROOT : 1);
}
const char *nxglue_port_default_data_root(void) { return syshost_paths_data_root(); }
bool nxglue_port_default_resource(const char *name, const char *dev_rel, char *out, size_t n) {
    return syshost_paths_resource(name, dev_rel, out, n) != 0;   // (1: found)
}

// ---- the loop (H4 step 3 default): nxglue core with the entry's quit steps and the four binders
static int h_reboot(void *ctx) { (void)ctx; return nxglue_port_reboot_requested(); }
static void h_log(void *ctx, const char *line) { (void)ctx; fputs(line, stderr); }
static void m_events(void *ctx, uint32_t ev) {
    (void)ctx;
    if (ev & GFXHOST_MENU_EV_OPENED) cfg_ui_event(CFG_UI_OPENED);
    if (ev & GFXHOST_MENU_EV_CLOSED) cfg_ui_event(CFG_UI_CLOSED);   // (saves the ini)
}
static void (*g_prev_frame)(void *, uint64_t);
// The display that shows the window, to audio-host's output (its default Audio output is that display's device,
// owner 12-10): at the first frame with a window and whenever the window moves to another display (main thread).
static void display_publish(void) {
    static SDL_DisplayID last;
    SDL_Window *w = nxglue_window();
    SDL_DisplayID d = w ? SDL_GetDisplayForWindow(w) : 0;
    if (!d || d == last) return;
    last = d;
    const char *name = SDL_GetDisplayName(d);
    nxrt_bridge_audio_display(name ? name : "");
}
static void h_buttons_frame(void *ctx, uint64_t frames) {   // (after the binders' frame: input-host has run its frame)
    if (g_prev_frame) g_prev_frame(ctx, frames);
    (void)nxglue_port__buttons_pump(nxglue_port_hos(), nxglue_port_inputhost());
    display_publish();
}
void nxglue_port_default_loop_init(void) {
    NxglueConfig c = {
        .size = sizeof c, .abi = NXGLUE_ABI, .app_name = dp()->names.app_name,
        .hooks = {.size = sizeof(NxglueHooks), .reboot_requested = h_reboot, .log = h_log},
    };
    static const NxglueMenuHooks mh = {.size = sizeof mh, .events = m_events};
    nxglue_port_bind_quit(&c.hooks);      // quit_save: counters line, settings; quit_stop_outputs: rumble (D1)
    nxglue_syshost_bind(&c.hooks);        // quit_requested: sys-host's signal flag; terminate
    nxglue_gfxhost_bind(&c.hooks);        // quit_backend: gfxhost_quit
    nxglue_inputhost_bind(&c.hooks);      // events, focus, rumble, frames (input-host's SDL back end)
    nxglue_menu_bind(&c.hooks, &mh);      // the in-game menu's pad (L3 + R3) and its Quit
    g_prev_frame = c.hooks.frame;         // the button prompts: input-host's family / rebind / device events -> sys-host
    c.hooks.frame = h_buttons_frame;
    if (nxglue_init(&c) != NXGLUE_OK) { LOG("FATAL: nxglue_init failed\n"); exit(1); }
}

// ---- input-host's instance (the window step: the settings are read by then)
static void ih_log(void *ctx, int level, const char *msg) { (void)ctx, (void)level; fputs(msg, stderr); }
static uint64_t ih_now(void *ctx) { (void)ctx; return SDL_GetTicksNS(); }
static void ih_dirty(void *ctx) { (void)ctx; cfg_mark_dirty(); }
static InputhostInstance *g_ih;
static void input_create(void) {
    static const InputhostHost host = {.size = sizeof(InputhostHost), .abi = NXGLUE_ABI, .log = ih_log, .now_ns = ih_now,
                                       .settings_dirty = ih_dirty};
    static char prefix[64];
    snprintf(prefix, sizeof prefix, "%s_", dp()->names.env_prefix);
    InputhostConfig cfg = {
        .size = sizeof cfg, .abi = NXGLUE_ABI, .host = &host, .layout = &inputhost_switch_layout, .max_players = 8,
        .port_prefix = prefix, .flags = INPUTHOST_CFG_UI_GATE,
    };
    if (inputhost_create(&cfg, &g_ih) != INPUTHOST_OK) { LOG("FATAL: [input] inputhost_create failed\n"); exit(1); }
    // NxgluePortInput: the port's value or a warp run turns the player's input off (a port default: the environment's
    // and the ini's no_user_input still win; was each port's setenv("NXGLUE_DEBUG_SCRIPT:no_user_input"))
    if (nxglue_port_no_user_input(dp(), nxglue_port_env) == 1 &&
        inputhost_setting_set(g_ih, "no_user_input", "1", INPUTHOST_ORIGIN_PORT) == INPUTHOST_OK)
        LOG("[input] scripted run (port value or warp): the player's input is off (%s_NO_USER_INPUT=0 keeps it)\n",
            dp()->names.env_prefix);
    const SetdescList *l = inputhost_setdesc_list(g_ih, &inputhost_switch_layout);
    if (l && !cfg_bind_library(l)) LOG("[config] input-host list not aggregated\n");
    nxglue_inputhost_set(g_ih);
    nxglue_port__buttons_push(nxglue_port_hos(), g_ih, "start");   // (the bridge started before the window: before the game asks for fonts)
    nxglue_port__movie_input_register(g_ih);   // the movie binder's skip buttons, Plus press and Movie audio row
}
InputhostInstance *nxglue_port_inputhost(void) { return g_ih; }

// ---- the in-game menu: the library lists' pages (gfx-host's [video] ..., sys-host's [audio] / [system], input-host's [input], the setup's rows,
// the Mods page)
static void menu_init(struct GfxhostInstance *inst) {
    const SetdescList *lib[4];
    uint32_t n = 0;
    if (gfxhost_settings_lists(inst, lib, 4, &n) == 0)
        for (uint32_t i = 0; i < n && i < 4; i++)
            if (!cfg_bind_library(lib[i])) LOG("[config] library list %s/%s not aggregated\n", lib[i]->owner, lib[i]->section);
    struct SyshostInstance *sh = nxglue_port_hos();   // (the bridge started before the window: the rows bind to its values)
    for (int s = 0; sh && s < SYSHOST_MENU_SECTIONS; s++) {
        const SetdescList *l = syshost_setdesc_list(sh, s);
        if (l && !cfg_bind_library(l)) LOG("[config] sys-host list %s not aggregated\n", l->section);
    }
    GfxhostMenuPageSpec ps[sizeof k_pages / sizeof k_pages[0]];
    uint32_t np = 0;
    for (; np < sizeof k_pages / sizeof k_pages[0]; np++)
        ps[np] = (GfxhostMenuPageSpec){.size = sizeof ps[0], .max_audience = k_pages[np].max_audience,
                                       .page = k_pages[np].id, .title = k_pages[np].title,
                                       .advanced_audience = SETDESC_AUD_ADVANCED};
    if (gfxhost_menu_set_pages(inst, ps, np)) LOG("[config] menu pages refused\n");
    const NxgluePortWarp *pw = pwarp();   // (the unlock rows' instance list: the same static list, with its callbacks)
    const SetdescList *cheats = pw && pw->unlocks ? syshost_warp_unlock_settings(pw->unlocks, pw->nunlocks) : NULL;
    if (cheats && !cfg_bind_library(cheats)) LOG("[warp] the cheats (unlock) list not aggregated\n");
    const SetdescList *levels = pwarp_levels() ? syshost_warp_level_settings(pwarp_levels()) : NULL;
    if (levels && !cfg_bind_library(levels)) LOG("[warp] the level select list not aggregated\n");
    for (uint32_t i = 0; i < cfg_list_count(); i++) {
        const SetdescList *w = cfg_wrapped(i);
        if (w && gfxhost_menu_add_settings(inst, w)) LOG("[config] menu refused the %s list\n", w->section);
    }
    // the Mods page: the library's mods list (core/rt bridge nxrt_bridge_mods_page; the default settings opted in at
    // init), sys-host's rows: tier, folder, one switch per mod (applies at the next start)
    const struct SetdescList *mods = nxrt_bridge_mods_page();
    if (mods && gfxhost_menu_add_settings(inst, mods)) LOG("[config] menu refused the mods list\n");
    fx_menu(inst);   // the Effects page of the port's post-pass rules (NxgluePort.pass_rules)
    nxglue_menu_set(inst);
    cfg_log_effective(stderr, 0);
}

// ---- the window (default window_init): nxglue's window, the input instance, the menu, gfx-host's device in it.
// Knobs: <P>_WINDOW=WxH, <P>_HIDDEN, scripted runs (NXGLUE_DEBUG_SCRIPT=no_user_input, NXGLUE_DEBUG_SCRIPT=input, NXGLUE_DEBUG_SCRIPT=host_input) do not take the
// focus; fullscreen from the [video] row unless a size or hidden was asked for.
static const char *knob(const char *suffix) { return nxglue_port_env(suffix); }
static void no_overlay(void *cmd, uint32_t w, uint32_t h, int64_t frame) { (void)cmd, (void)w, (void)h, (void)frame; }
void nxglue_port_default_window_init(void) {
    if (nxglue_window()) return;
    d_settings_init(0, NULL);   // (the entry ran it; a port with its own settings and the default window too)
    struct GfxhostInstance *inst = nxglue_port_gfxhost();
    if (!inst) { LOG("FATAL: gfx-host: no instance for the window\n"); exit(1); }
    input_create();
    menu_init(inst);
    NxglueWindowConfig wc = {.size = sizeof wc, .title = nxglue_port__window_title()};
    nxglue_port_default_window_cfg(knob, cfg_int("video.fullscreen", 0) != 0, &wc.flags, &wc.w, &wc.h);
    if (cfg_int("video.fullscreen_mode", 0) == 1) wc.flags |= NXGLUE_WIN_EXCLUSIVE;   // (the fullscreen_mode row: exclusive)
    if (nxglue_window_open(&wc) != NXGLUE_OK) { LOG("FATAL: window: %s\n", nxglue_error()); exit(1); }
    // the library paces the presents at the game's native rate until the port classifies its timing
    GfxhostFrameRate fr = {.size = sizeof fr, .timing_class = GFXHOST_TIMING_UNKNOWN, .flags = GFXHOST_FR_LIBRARY_PACES};
    gfxhost_frame_rate_declare(inst, &fr);
    static GfxhostWindow nw;
    nw = nxglue_gfxhost_window(no_overlay);   // (gfx-host calls overlay every present: never NULL)
    gfxhost_window_open(inst, &nw);
}

// ---- NxgluePort.gfx / .warp at NXRT_BOOT_KERNEL_READY (port.c h_on_boot; CONTRACTS core/port 6.3, 6.4)
static void rows_lever(void *ctx, bool off) {   // (the hook rows' pin: they read gfxhost_game_drs_off themselves)
    (void)ctx;
    LOG("[drs] lever: the game's scale %s (hook rows)\n", off ? "held at full size" : "free");
}
static void gfx_boot(void) {   // (before the port's on_boot; once per process: the lever and the declaration stay)
    static bool done;
    const NxgluePortGfx *g = pgfx();
    if (done || !g) return;
    done = true;
    // a write_while row on `drs_off` is the game's scale pin (the rows read the setting per call): the library's lever
    bool rows = !g->drs_apply && !g->drs_lever_flags && nxglue_port__hooks_drs_lever();
    if (g->drs_lever_flags || g->drs_apply || rows) {
        char name[64];
        GfxhostGameDrsLever lv = {.size = sizeof lv, .flags = g->drs_lever_flags,
                                  .name = nxglue_port_lever_name(dp(), name, sizeof name), .apply = rows ? rows_lever : g->drs_apply,
                                  .ctx = g->drs_ctx};
        uint32_t e = gfxhost_game_drs_lever(&lv);   // (name copied)
        if (e) LOG("[drs] the port's lever %s was not registered (0x%x)\n", name, e);
    }
    if (g->timing_class || g->frame_rate_flags || g->fps_max) {
        GfxhostFrameRate fr = {.size = sizeof fr, .timing_class = g->timing_class, .flags = g->frame_rate_flags,
                               .fps_max = g->fps_max};
        gfxhost_frame_rate_declare(nxglue_port_gfxhost(), &fr);
    }
}
static uint64_t warp_frame(void) { return gfxhost_present_count(); }
// NxgluePort.warp.files: <data root>/.warp-run/romfs, written for this boot only while a warp is armed, removed at every
// boot (a crash leaves nothing a warp-less run reads: it is only a layer while g_wf_on) and at quit
static char g_wf_dir[1100], g_wf_run[1100];   // <root>/.warp-run/romfs, <root>/.warp-run
static atomic_int g_wf_on;
const char *nxglue_port__warp_romfs(void) { return atomic_load(&g_wf_on) ? g_wf_dir : NULL; }
static void wf_remove(void) { if (g_wf_run[0]) (void)syshost_plat_remove_tree(g_wf_run); }
static bool wf_mkdir(const char *d) {
#ifdef _WIN32
    return _mkdir(d) == 0 || errno == EEXIST;
#else
    return mkdir(d, 0755) == 0 || errno == EEXIST;
#endif
}
static bool wf_write(const NxgluePortWarpFile *f) {   // (the parent folders, then the bytes)
    char p[1700];
    if ((size_t)snprintf(p, sizeof p, "%s/%s", g_wf_dir, f->path) >= sizeof p) return false;
    for (char *s = p + strlen(g_wf_dir) + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        bool ok = wf_mkdir(p);
        *s = '/';
        if (!ok) return false;
    }
    FILE *o = fopen(p, "wb");
    bool ok = o && (f->size == 0 || fwrite(f->data, 1, (size_t)f->size, o) == (size_t)f->size);
    if (o && fclose(o) != 0) ok = false;
    return ok;
}
static void warp_files(const NxgluePortWarp *w, const char *data_root) {
    atomic_store(&g_wf_on, 0);
    if (!g_wf_dir[0] && data_root) {
        snprintf(g_wf_run, sizeof g_wf_run, "%s/.warp-run", data_root);
        snprintf(g_wf_dir, sizeof g_wf_dir, "%s/romfs", g_wf_run);
        nxglue_port__quit_cleanup = wf_remove;
    }
    wf_remove();   // (every boot: what a crashed run left)
    if (!g_wf_dir[0] || !syshost_warp_active()) return;
    const SyshostWarpPoint *pt = syshost_warp_due();
    if (!pt) return;
    NxgluePortWarpFile out[NXGLUE_PORT_WARP_FILES_MAX];
    memset(out, 0, sizeof out);
    uint32_t n = w->files(pt, out, NXGLUE_PORT_WARP_FILES_MAX);
    if (n > NXGLUE_PORT_WARP_FILES_MAX) n = NXGLUE_PORT_WARP_FILES_MAX;
    if (!n) return;
    if (!wf_mkdir(g_wf_run) || !wf_mkdir(g_wf_dir)) { LOG("[warp] files: cannot make %s: none served\n", g_wf_dir); return; }
    uint32_t ok = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!nxglue_port_warp_path_ok(out[i].path) || (out[i].size && !out[i].data)) {
            LOG("[warp] files: %s refused (a relative RomFS path, no . / .. parts; data with size)\n", out[i].path ? out[i].path : "(null)");
            continue;
        }
        if (!wf_write(&out[i])) { LOG("[warp] files: %s not written\n", out[i].path); continue; }
        LOG("[warp] files: %s (%llu bytes) served over the mods for %s, this run only\n", out[i].path,
            (unsigned long long)out[i].size, pt->id);
        ok++;
    }
    if (ok) atomic_store(&g_wf_on, 1);
}
static void warp_boot(const char *data_root) {   // (after the port's on_boot; every boot: syshost_warp_init resets)
    const NxgluePortWarp *w = pwarp();
    if (!w) return;
    atomic_store(&g_wf_on, 0);
    if (!nxrt_build()) { LOG("[warp] the loaded main is not one of the port's builds: warps off\n"); return; }
    const NxgluePort *p = dp();
    SyshostWarpPort sp = {.size = sizeof sp, .version = NXGLUE_ABI, .prefix = p->names.env_prefix,
                          .data_root = data_root, .frame = warp_frame, .log = NULL /* stderr: the port log */,
                          .unlocks = w->unlocks, .nunlocks = w->nunlocks, .arrive_hold = w->arrive_hold,
                          .arrive_timeout = w->arrive_timeout, .levels = pwarp_levels()};
    const NxrtModule *m = nxrt_module("main");
    if (m) memcpy(sp.main_build, m->build_id, 8), sp.has_main_build = 1;
    syshost_warp_init(&sp, w->backend);
    if (w->files) warp_files(w, data_root);
}
void nxglue_port__table_boot(int stage, bool after_port, const char *data_root) {
    if (stage != NXRT_BOOT_KERNEL_READY) return;
    if (!after_port) {
        gfx_boot();
        // NxgluePort.values: the main is loaded: its build ID opens (or keeps shut) the address rows' gate, before the
        // port's on_boot and hooks read a row
        const NxrtModule *m = nxrt_module("main");
        if (nxglue_port__values_on()) nxglue_port__values_boot(m ? m->build_id : NULL, m ? 8u : 0u, m ? m->base : 0);
    } else warp_boot(data_root);
}

// ---- NxgluePort.on_game_tick (CONTRACTS core/port 6.5): at most once per presented frame, never before the first
// present; any polling guest thread (the compare-exchange lets one through per frame). NxgluePort.values (6.6): the
// table's write rows run on the same tick, before the port's, and so does the hook rows' live game size (6.9; core/rt
// CONTRACTS 16.1: a field_writer row with `live` re-writes the game's size fields after a pick change).
static _Atomic uint64_t g_tick_last;
void nxglue_port__game_tick(void *cpu) {
    const NxgluePort *p = dp();
    const bool port_tick = p && NXGLUE_PORT_HAS(p, on_game_tick) && p->on_game_tick;
    const bool size_live = nxglue_port__hooks_on() && nxrt_game_size_live();
    if (!port_tick && !nxglue_port__values_on() && !size_live) return;
    uint64_t f = gfxhost_present_count(), last = atomic_load_explicit(&g_tick_last, memory_order_relaxed);
    if (!nxglue_port_tick_due(f, last) || !atomic_compare_exchange_strong(&g_tick_last, &last, f)) return;
    nxglue_port__values_tick();
    if (size_live) nxrt_game_size_tick(f);
    if (port_tick) p->on_game_tick(cpu, f);
}

// ---- the window loop (default run): returns the reboot kind requested
int nxglue_port_default_run(void) {
    nxglue_port_default_window_init();
    gfxhost_window_ready(nxglue_port_gfxhost());
    return nxglue_run();
}
