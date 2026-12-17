// The library's [video] settings list (include/gfxhost_settings.h, CONTRACTS §1.20, r36): the items are generated from
// src/settings/settings.tsv (settings_items.inc, `make settings`), the callbacks are here. One set of values per
// process, like the menu and the HUD.
//
// What each item does in the library (VERIFIED by reading the core, 2026-11-13):
//   resolution, upscaler, antialias  the core reads them each frame through gfxhost__option(GFXHOST_OPT_RES_MODE /
//                                    _UPSCALER / _ANTIALIAS) (output_scale.c, exec.c, hud.c). Until a port fetches the
//                                    instance lists they come from the port (GfxhostHost.option, v0.2.1); after it,
//                                    or when GFXHOST_<X> is set, from the value stored here (host.h gfxhost__option).
//                                    Live: the next frame uses them.
//   present_mode                     the existing present atomic gfxhost__present_want (menu.h): device.c makes a new
//                                    swapchain at the next frame. NXGLUE_PRESENT set: locked (it wins in device.c).
//   gpu                              saved by name. Before the device is made the stored name is the choice the
//                                    device pick uses (in place of gfxhost_menu_gpu_saved's); after it, a different
//                                    stored name is pending until the next start. Hidden with fewer than two devices.
//   render_skip                      new: off / safe / fast, read by the frame skip at each present
//                                    (vulkan/frameskip_exec.h): one tick in floor(60 / the fixed rate) drawn. Live.
//   fps_target                       new (§1.22): fps_target.c paces the game's presents by it, on the game thread
//                                    before the port's frame_end; shown only for a port that declared the library paces
//                                    (gfxhost_frame_rate_declare) with a class that may leave native (time / mixed).
//                                    Elsewhere (the port paces itself, or its class is native only) its fixed rates (30 .. 120)
//                                    cap the presents: gfxhost__fps_cap_wait sleeps so that presents are at least 1/n s
//                                    apart, and the render-skip ratio follows; auto / native / unlocked: no cap. (S2L F1c:
//                                    the Frame rate cap row merged into this one; a saved fps_cap is read through
//                                    core/port/config's migration row.)
//   hud, hud_size, hud_corner        the HUD's level, text size and corner (hud_text.c globals, as the menu's Debug rows): live.
//   menu_size                        the in-game menu's Text size (menu.c gfxhost__menu_size, menu v2; the row was Menu
//                                    size until stage 1, the key and its values stay): live.
//   menu_theme                       the in-game menu's theme, Pixel or AAA (menu.c gfxhost__menu_theme, owner 11-28): live.
//   screen_layout, screen_swap,      an outside renderer's screens (CONTRACTS §1.40 Screens, ext_screens.c): read by
//   screen_rotate                    the present once a frame (gfxhost__sv_screens): live. Shown only once the port
//                                    offered screens (gfxhost__sv_screens_offer); the hotkeys store screen_layout.
//   screen_hud_scale,                (HOST_ABI 51) the HUD widgets' size and whether a widget set may show both
//   screen_hud_expand                screens (gfxhost__sv_screens_hud): live, shown with the Screens rows.
//   sense_aid                        the sense aid level (sense.c gfxhost__sense_level, gfxhost_sense.h): live.
//   quality_preset                   (stage 1) sets its members (src/settings/presets.tsv: resolution, aniso, lod_bias,
//                                    shadow_scale, ambient_occlusion) through sv_store, as the menu would one by one; its
//                                    value is read back from them (-1 = Custom: a member differs from every preset; when
//                                    two presets match, the one picked last, so Ultra stays Ultra where it equals High);
//                                    never stored. ultra (owner 12-01) = high + ambient_occlusion native.
//   ambient_occlusion                (owner 12-01, research/generic-ao-20261201.md) the pass-rule rows with an ao rule
//                                    (pass_rules.c binds them with gfxhost__sv_ao_bind when it reads the rules): the
//                                    same switch, live; shown only once a port's ao rule exists. As a preset member it is
//                                    left out where no ao rule exists and on Mali / Adreno (gfxhost__sv_ao_device: the
//                                    AO costs up to 3.5 ms a frame there, over the 1.5 ms rule), so Ultra = High there.
//   stereo, stereo_separation,       (VR V1 S1, research/vr-v1-plan-20261202.md) 3D display output: read by the present
//   stereo_convergence, stereo_swap  once a frame (gfxhost__sv_stereo; vulkan/exec_present.c): live. stereo_format: restart,
//                                    read once at window open (stereo_out.c: the size request, S3).
//   language                         the menu's language (UI i18n M1 step 7, i18n.c gfxhost__i18n_apply): auto follows the
//                                    OS locale. Applied at the first list use (env or default) and at every store: live.
//   restart items (bc_decode, fullscreen, ...)   stored only: the port's ini holds them, the next start hands them in as
//                                    GFXHOST_ settings; pending while the stored value differs from the one read at
//                                    start.
// Not in the list, because the library does not hold the behaviour: deband and frame interpolation (absent
// from gfx-host; the LAS Recomp plugin layer went in v0.3.0), aspect. fullscreen (r40) is in the list as a stored restart item: the library keeps the value and the
// menu row, the port reads it before it opens its window (the window stays the port's).
//
// Threads (§1.20): get / get_text / state / choices / generation from any thread; set / set_text serialised by the
// caller per list. Values are atomics; texts and the device list sit under sv_mu, held only for copies. No callback
// calls the host table: the environment is read once, at the first gfxhost_settings_lists / menu use / option read.
// SPDX-License-Identifier: MIT
#include "rt.h"
#include "sense.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "host.h"
#include "hud_text.h"
#include "bench_unlock.h"
#include "temporal.h"
#include "menu.h"
#include "gfxhost.h"
#include "gfxhost_menu.h"
#include "gfxhost_settings.h"
#include "fps_target.h"
#include "game_size.h"
#include "gfxhost_toast.h"
#include "res_model.h"
#include "i18n.h"
#include "stereo_pack.h"   // (GFXHOST_STEREO_BUILD: 3D output on x86 builds only)

extern int gfxhost__hud_mode, gfxhost__hud_size, gfxhost__hud_corner;   // (hud_text.c: the HUD's level and size, -1 until read)

typedef struct { int32_t value; const char *text; } SvAlias;
typedef struct {
    const char *name;           // the env name (GFXHOST_<X> / NXGLUE_<X>; a state item: its ini key, no env)
    uint32_t live;              // 1: applied at the next present; 0: restart
    const SvAlias *alias;       // other texts set_text accepts (v0.2.1 forms)
    uint32_t nalias;
} SvExtra;
#include "settings_items.inc"

// The live items' handlers (make settings-check compares this list with the tsv's live rows)
// live-keys-begin
static const char *const sv_live_keys[] = {"adaptive", "ambient_occlusion", "antialias", "aspect", "aspect_zoom", "dither", "fps_target", "game_detail", "hdr", "hdr_black_mnits", "hdr_paper_white", "hdr_peak_nits", "hud", "hud_corner", "hud_size", "menu_language", "menu_size", "menu_theme", "present_mode", "quality_preset", "render_skip", "resolution", "scale_filter", "scene_drop", "screen_hud_expand", "screen_hud_scale", "screen_layout","screen_rotate", "screen_swap", "sense_aid", "sharpness", "stereo", "stereo_convergence", "stereo_separation", "stereo_swap", "ui_sharpness", "upscaler", "widescreen"};
// live-keys-end

#define SV_TEXT 160                                 // a stored name or string (SETDESC_DYN_TEXT_SIZE)
#define SV_GPU_MAX 8

static pthread_once_t sv_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t sv_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int32_t sv_val[SV_N_ITEMS + 1];      // stored values (BOOL, ENUM)
static int32_t sv_eff[SV_N_ITEMS + 1];              // the values in effect since start (restart items)
static _Atomic int sv_started;                     // the device was chosen (gfxhost__sv_device_facts): start values fixed
static char sv_txt[SV_N_ITEMS + 1][SV_TEXT];        // stored texts (STRING, DYNENUM; sv_mu)
static char sv_txt_eff[SV_N_ITEMS + 1][SV_TEXT];    // ... in effect since start
static bool sv_env[SV_N_ITEMS + 1];                 // GFXHOST_<X> set: the environment wins (locked)
static _Atomic int sv_owned;                        // the instance lists were fetched: res / upscaler / AA are ours
static _Atomic int sv_gpu_set;                      // the gpu item was set (its name is the device pick's choice)
static _Atomic uint32_t sv_gen = 1;
static _Atomic uint32_t sv_hdr_gen = 1;            // bumped by a store of an HDR row (device.c reads it once a frame)
static _Atomic int sv_hdr_offered;                 // the window surface lists HDR (device.c): the HDR rows show
static _Atomic int sv_screens_offered;             // an outside renderer offered screens (ext_screens.c): the Screens rows show
static _Atomic int sv_scr_stored;                  // screen_layout set by the ini, the menu or the environment (the port's default yields)
static _Atomic int sv_wide_offered;                // a 3DS renderer offered widescreen (gfxhost_pica_setup): the Widescreen row shows
static _Atomic int sv_wide_stored;                 // widescreen set by the ini, the menu or the environment (the port's default yields)
// ambient occlusion (generic-ao): the pass-rule rows with an ao rule, bound by pass_rules.c (NULL: the port has none)
static void (*_Atomic sv_ao_set_fn)(int on);
static int (*_Atomic sv_ao_get_fn)(void);
static _Atomic int sv_ao_mobile = -1;              // Mali / Adreno (gfxhost__sv_ao_device): no AO as a preset member; -1 not known
static _Atomic int sv_ao_by_preset;                // the stored native came from a preset (undone on a Mali / Adreno device)
static _Atomic int32_t sv_preset_pick = -1;        // the preset picked last (sv_preset_now's choice between equal presets)
// the devices (gfxhost__sv_gpu_devices, from the device pick; sv_mu)
static int sv_gpu_n = -1;                           // -1: no device made yet
static char sv_gpu_full[SV_GPU_MAX][256], sv_gpu_short[SV_GPU_MAX][64];
static int sv_gpu_picked;                           // the device in use: k (1-based), 0 when Auto chose
static char sv_gpu_sel_eff[SV_TEXT];                // the choice the pick used ("" Auto)
static char sv_gpu_sel_copy[SV_TEXT];               // gfxhost__sv_gpu_sel's answer

static const SetdescItem *sv_item(uint32_t id) { return id >= 1 && id <= SV_N_ITEMS ? &sv_items[id - 1] : NULL; }
static bool sv_is_live(uint32_t id) { return id >= 1 && id <= SV_N_ITEMS && sv_extra[id - 1].live; }
// restart items whose value the library itself reads at the start (the device choice): until then an ini line or a
// port default is also the value in effect for this start (asr-ini-apply: an ini upscaler_temporal was never in effect,
// only the environment's). A menu change waits for the restart at any time (setdesc restart rule). Other restart items
// are read by their own consumers.
static uint32_t sv_tu_origin;   // where upscaler_temporal's start value came from (an ini / port store before the start; 0: none)
static uint32_t sv_tr_origin;   // the same for upscaler_temporal_ratio (the one-time migration below)
static int sv_ui_tall;   // (exec_present.c: the window image is 1440 lines or taller; shows the ui_sharpness row, owner 12-01)
static bool sv_start_read(uint32_t id) { return id == SV_ID_UPSCALER_TEMPORAL || id == SV_ID_UPSCALER_TEMPORAL_RATIO; }

// the environment, by literal name (make settings-check finds the reads)
static const char *sv_getenv(uint32_t id) {
    switch (id) {
    case SV_ID_RESOLUTION: return gfxhost__getenv("NXGLUE_RESOLUTION");
    case SV_ID_ADAPTIVE: return gfxhost__getenv("NXGLUE_ADAPTIVE");
    case SV_ID_UPSCALER: return gfxhost__getenv("NXGLUE_UPSCALER");
    case SV_ID_UPSCALER_TEMPORAL: return gfxhost__getenv("NXGLUE_UPSCALER_TEMPORAL");
    case SV_ID_UPSCALER_TEMPORAL_RATIO: return gfxhost__getenv("NXGLUE_UPSCALER_TEMPORAL_RATIO");
    case SV_ID_ANTIALIAS: return gfxhost__getenv("NXGLUE_ANTIALIAS");
    case SV_ID_RAY_TRACING: return gfxhost__getenv("NXGLUE_RT");
    case SV_ID_DITHER: return gfxhost__getenv("NXGLUE_DITHER");
    case SV_ID_FPS_TARGET: return gfxhost__getenv("NXGLUE_FPS_TARGET");
    case SV_ID_PRESENT_MODE: return gfxhost__getenv("NXGLUE_PRESENT");
    case SV_ID_RENDER_SKIP: return gfxhost__getenv("NXGLUE_RENDER_SKIP");
    case SV_ID_GPU: return gfxhost__getenv("NXGLUE_GPU");
    case SV_ID_HUD: return gfxhost__getenv("NXGLUE_HUD");
    case SV_ID_HUD_SIZE: return gfxhost__getenv("NXGLUE_HUD_SIZE");
    case SV_ID_HUD_CORNER: return gfxhost__getenv("NXGLUE_HUD_CORNER");
    case SV_ID_MENU_SIZE: return gfxhost__getenv("NXGLUE_MENU_SIZE");
    case SV_ID_MENU_THEME: return gfxhost__getenv("NXGLUE_MENU_THEME");
    case SV_ID_SENSE_AID: return gfxhost__getenv("NXGLUE_SENSE");
    case SV_ID_QUALITY_PRESET: return gfxhost__getenv("NXGLUE_QUALITY_PRESET");
    case SV_ID_MENU_LANGUAGE: return gfxhost__getenv("NXGLUE_MENU_LANGUAGE");
    case SV_ID_BC_DECODE: return gfxhost__getenv("NXGLUE_BC_DECODE");
    case SV_ID_HUD_GAME_THREAD: return gfxhost__getenv("NXGLUE_HUD_GAME_THREAD");
    case SV_ID_FULLSCREEN: return gfxhost__getenv("NXGLUE_FULLSCREEN");
    case SV_ID_FULLSCREEN_MODE: return gfxhost__getenv("NXGLUE_FULLSCREEN_MODE");
    case SV_ID_ANISO: return gfxhost__getenv("NXGLUE_ANISO");
    case SV_ID_LOD_BIAS: return gfxhost__getenv("NXGLUE_LOD_BIAS");
    case SV_ID_SHADOW_SCALE: return gfxhost__getenv("NXGLUE_SHADOW_SCALE");
    case SV_ID_SCALE_FILTER: return gfxhost__getenv("NXGLUE_SCALE_FILTER");
    case SV_ID_SCENE_DROP: return gfxhost__getenv("NXGLUE_SCENE_DROP");
    case SV_ID_GAME_DETAIL: return gfxhost__getenv("NXGLUE_GAME_DETAIL");
    case SV_ID_SHARPNESS: return gfxhost__getenv("NXGLUE_SHARPNESS");
    case SV_ID_UI_SHARPNESS: return gfxhost__getenv("NXGLUE_UI_SHARPNESS");
    case SV_ID_HDR: return gfxhost__getenv("NXGLUE_HDR");
    case SV_ID_HDR_PEAK_NITS: return gfxhost__getenv("NXGLUE_HDR_PEAK_NITS");
    case SV_ID_HDR_BLACK_MNITS: return gfxhost__getenv("NXGLUE_HDR_BLACK_MNITS");
    case SV_ID_HDR_PAPER_WHITE: return gfxhost__getenv("NXGLUE_HDR_PAPER_WHITE");
    case SV_ID_AMBIENT_OCCLUSION: return gfxhost__getenv("NXGLUE_AMBIENT_OCCLUSION");
    case SV_ID_ASPECT: return gfxhost__getenv("NXGLUE_ASPECT");
    case SV_ID_ASPECT_ZOOM: return gfxhost__getenv("NXGLUE_ASPECT_ZOOM");
    case SV_ID_STEREO: return gfxhost__getenv("NXGLUE_STEREO");
    case SV_ID_STEREO_FORMAT: return gfxhost__getenv("NXGLUE_STEREO_FORMAT");
    case SV_ID_STEREO_SEPARATION: return gfxhost__getenv("NXGLUE_STEREO_SEPARATION");
    case SV_ID_STEREO_CONVERGENCE: return gfxhost__getenv("NXGLUE_STEREO_CONVERGENCE");
    case SV_ID_STEREO_SWAP: return gfxhost__getenv("NXGLUE_STEREO_SWAP");
    case SV_ID_SCREEN_LAYOUT: return gfxhost__getenv("NXGLUE_SCREEN_LAYOUT");
    case SV_ID_SCREEN_SWAP: return gfxhost__getenv("NXGLUE_SCREEN_SWAP");
    case SV_ID_SCREEN_ROTATE: return gfxhost__getenv("NXGLUE_SCREEN_ROTATE");
    case SV_ID_SCREEN_HUD_SCALE: return gfxhost__getenv("NXGLUE_SCREEN_HUD_SCALE");
    case SV_ID_SCREEN_HUD_EXPAND: return gfxhost__getenv("NXGLUE_SCREEN_HUD_EXPAND");
    case SV_ID_WIDESCREEN: return gfxhost__getenv("NXGLUE_WIDESCREEN");
    default: return NULL;
    }
}

// ENUM / BOOL text -> value (the choice texts, then the aliases); -1 not known (*ok false)
static bool sv_parse(const SetdescItem *it, const char *s, int32_t *v) {
    if (!s) return false;
    if (it->type == SETDESC_BOOL) {
        if (!strcmp(s, "1") || !strcmp(s, "true") || !strcmp(s, "on")) return *v = 1, true;
        if (!strcmp(s, "0") || !strcmp(s, "false") || !strcmp(s, "off")) return *v = 0, true;
        return false;
    }
    for (uint32_t k = 0; k < it->choice_count; k++) if (!strcmp(s, it->choices[k].text)) return *v = it->choices[k].value, true;
    const SvExtra *x = &sv_extra[it->id - 1];
    for (uint32_t k = 0; k < x->nalias; k++) if (!strcmp(s, x->alias[k].text)) return *v = x->alias[k].value, true;
    return false;
}
static bool sv_in_range(const SetdescItem *it, int32_t v) {
    if (it->type == SETDESC_BOOL) return v == 0 || v == 1;
    for (uint32_t k = 0; k < it->choice_count; k++) if (it->choices[k].value == v) return true;
    return false;
}


// Resolution (CONTRACTS §1.29): the stored value is the player's intent, never rewritten by a clamp. The default is
// Auto (stored and written as `auto`), which the core reads resolved to the device default: Console, and Match display
// once a discrete GPU is made (gfxhost__sv_option). A v0.2.x form read from the ini or a port default (match, 1x..8x)
// is migrated once here (a plain match: auto); from the env or the menu `match` is Match display.
static int sv_res_stored;          // the value came from a store, not the default
// The v0.2.x Dynamic choice is gone from the row (CONTRACTS §1.33): a stored `dynamic` is Auto with Adaptive
// performance's render scale lever on (adaptive.c adds the lever; the Adaptive row's own value decides the mode)
static _Atomic int sv_res_dynamic;
static void sv_res_note_dynamic(const char *text, const char *from) {
    int d = text && !strcmp(text, "dynamic");
    if (d && !sv_res_dynamic)
        LOG("[settings] resolution=dynamic (%s) is Auto + Adaptive performance with the render scale lever (the Dynamic choice is folded into the adaptive row)\n", from);
    sv_res_dynamic = d;
}
int gfxhost__sv_res_was_dynamic(void) { return sv_res_dynamic; }
static int sv_res_1x_pending;      // a v0.2.x 1x migrated before the device was known (integrated: 720p, below)
static int sv_res_discrete = -1;   // the device facts (gfxhost__sv_device_facts), -1 none yet
static void sv_res_default(void) {
    if (!sv_res_stored) sv_val[SV_ID_RESOLUTION] = sv_eff[SV_ID_RESOLUTION] = RES_AUTO;
}
static int sv_legacy_res(const char *t) {   // a v0.2.x form: 0 match, 1..8 Nx; -1 not one
    if (!strcmp(t, "match")) return 0;
    if (t[0] >= '1' && t[0] <= '8' && (!t[1] || (t[1] == 'x' && !t[2]))) return t[0] - '0';
    return -1;
}
static double sv_legacy_game_lines(void) {   // GFXHOST_LEGACY_GAME_SIZE: lines or WxH (its height); 0 none
    const char *g = gfxhost__getenv("GFXHOST_LEGACY_GAME_SIZE");
    if (!g || !*g) return 0;
    const char *x = strchr(g, 'x');
    return atof(x ? x + 1 : g);
}
static void sv_res_text(int32_t v, char *out, size_t n) {
    const SetdescItem *it = sv_item(SV_ID_RESOLUTION);
    snprintf(out, n, "%d", (int)v);
    for (uint32_t k = 0; k < it->choice_count; k++) if (it->choices[k].value == v) snprintf(out, n, "%s", it->choices[k].text);
}
// returns SETDESC_PENDING when it handled the text, 0 when it is not a v0.2.x form
static int32_t sv_res_migrate(const char *text, uint32_t origin) {
    int old = sv_legacy_res(text);
    if (old < 0) return 0;
    double g_old = sv_legacy_game_lines();
    bool merged = false;
    int32_t nv = res_migrate(old, g_old, gfxhost__gs_console_lines(), sv_res_discrete == 0, &merged);
    char nt[32];
    sv_res_text(nv, nt, sizeof nt);
    LOG("[settings] resolution: v0.2.x value %s%s -> %s (%s; the ini takes the new form at its next save)\n", text,
        g_old > 0 ? " with the port's old game size" : "", nt, origin == SETDESC_ORIGIN_PORT ? "port default" : "ini");
    if (g_old > 0) LOG("[settings] resolution: merged the port's old game size %.0f lines\n", g_old);
    if (sv_env[SV_ID_RESOLUTION]) return SETDESC_E_LOCKED;
    sv_val[SV_ID_RESOLUTION] = nv;
    sv_res_stored = 1;
    sv_res_1x_pending = old == 1 && sv_res_discrete < 0 && g_old <= 0;
    if (merged) {
        char msg[64];
        snprintf(msg, sizeof msg, "Resolution settings merged: %s", nt);
        gfxhost_toast_post(NULL, &(HostNotice){.size = sizeof(HostNotice), .severity = HOSTNOTICE_INFO, .flags = HOSTNOTICE_ONCE,
                                               .key = "video.resolution_merged", .text = msg});
    }
    return SETDESC_PENDING;
}

static void sv_language(int32_t v);
static int32_t sv_preset_set(int32_t v, uint32_t origin);
static void sv_init(void) {
    for (uint32_t id = 1; id <= SV_N_ITEMS; id++) {
        const SetdescItem *it = sv_item(id);
        const char *e = sv_getenv(id);
        bool set = e && *e;
        if (it->type == SETDESC_ENUM || it->type == SETDESC_BOOL) {
            int32_t v = it->def;
            if (set && !sv_parse(it, e, &v)) {
                LOG("[settings] %s=%s is not one of its values: the default\n", sv_extra[id - 1].name, e);
                set = false, v = it->def;
            }
            sv_val[id] = v;
            sv_eff[id] = v;
        } else {
            snprintf(sv_txt[id], SV_TEXT, "%s", set ? e : it->def_text ? it->def_text : "");
            if (id == SV_ID_GPU && (!strcmp(sv_txt[id], "auto") || !strcmp(sv_txt[id], "Auto"))) sv_txt[id][0] = 0;
            memcpy(sv_txt_eff[id], sv_txt[id], SV_TEXT);
        }
        sv_env[id] = set;
        bool handled = false;   // (a live item without a handler: make settings-check catches it at build time)
        for (size_t k = 0; k < sizeof sv_live_keys / sizeof sv_live_keys[0]; k++) handled |= !strcmp(sv_live_keys[k], it->key);
        if (sv_extra[id - 1].live && !handled) LOG("[settings] %s: live, but no handler\n", it->key);
    }
    sv_res_stored = sv_env[SV_ID_RESOLUTION];
    sv_res_dynamic = 0;
    if (sv_res_stored) sv_res_note_dynamic(sv_getenv(SV_ID_RESOLUTION), "env");
    if (!sv_res_stored) sv_res_default();
    gfxhost__i18n_set_os_locale(gfxhost__getenv("NXGLUE_DEBUG_FACT:os_locale"));   // (util/settings.c hands the OS locale in)
    sv_language(sv_val[SV_ID_MENU_LANGUAGE]);   // (env or auto: the OS locale, before the first menu, toast or HUD text)
    if (sv_env[SV_ID_QUALITY_PRESET]) sv_preset_set(sv_val[SV_ID_QUALITY_PRESET], SETDESC_ORIGIN_ENV);   // (NXGLUE_QUALITY_PRESET: its members)
}
static void sv_ready(void) { pthread_once(&sv_once, sv_init); }

// ---- the Quality preset row (menu redesign stage 1, design 3.1)
#include "presets.inc"
static uint32_t sv_id_of(const char *key) {   // a [video] item's id by key, 0 none
    for (uint32_t id = 1; id <= SV_N_ITEMS; id++) if (!strcmp(sv_items[id - 1].key, key)) return id;
    return 0;
}
static const char *sv_choice_text(const SetdescItem *it, int32_t v) {
    for (uint32_t k = 0; it && k < it->choice_count; k++) if (it->choices[k].value == v) return it->choices[k].text;
    return NULL;
}
static int32_t sv_cur(uint32_t id) {   // a member's value now (ambient_occlusion: its pass-rule rows once bound)
    int (*get)(void) = sv_ao_get_fn;
    if (id == SV_ID_AMBIENT_OCCLUSION && get) return get() ? 1 : 0;
    return sv_val[id];
}
static bool sv_member_out(uint32_t id) {   // a member the presets leave alone here (ambient_occlusion: no ao rule, Mali / Adreno)
    return id == SV_ID_AMBIENT_OCCLUSION && (!sv_ao_set_fn || sv_ao_mobile == 1);
}
static int32_t sv_preset_now(void) {   // the preset every member matches; -1 none (Custom); of equal ones the last picked
    const SetdescItem *qp = sv_item(SV_ID_QUALITY_PRESET);
    int32_t first = -1;
    for (uint32_t c = 0; c < qp->choice_count; c++) {
        bool all = true, any = false;
        for (size_t r = 0; all && r < sizeof sv_presets / sizeof sv_presets[0]; r++) {
            if (strcmp(sv_presets[r].preset, qp->choices[c].text)) continue;
            uint32_t id = sv_id_of(sv_presets[r].key);
            int32_t want;
            any = true;
            if (id && sv_member_out(id)) continue;
            all = id && sv_parse(sv_item(id), sv_presets[r].text, &want) && sv_cur(id) == want;
        }
        if (!any || !all) continue;
        if (qp->choices[c].value == sv_preset_pick) return sv_preset_pick;
        if (first < 0) first = qp->choices[c].value;
    }
    return first;
}
static int32_t sv_store(uint32_t id, int32_t v, uint32_t origin);
static int32_t sv_preset_set(int32_t v, uint32_t origin) {   // the members, one by one (a locked one stays: logged)
    const char *name = sv_choice_text(sv_item(SV_ID_QUALITY_PRESET), v);
    if (!name) return SETDESC_E_RANGE;
    sv_preset_pick = v;
    for (size_t r = 0; r < sizeof sv_presets / sizeof sv_presets[0]; r++) {
        if (strcmp(sv_presets[r].preset, name)) continue;
        uint32_t id = sv_id_of(sv_presets[r].key);
        int32_t x;
        if (!id || !sv_parse(sv_item(id), sv_presets[r].text, &x)) continue;
        if (id == SV_ID_AMBIENT_OCCLUSION && sv_ao_mobile == 1) {   // (owner 12-01: no AO in a preset on Mali / Adreno)
            if (x) LOG("[settings] quality preset %s: ambient occlusion left out (Mali / Adreno GPU)\n", name);
            continue;
        }
        if (sv_cur(id) == x) continue;
        if (sv_store(id, x, origin) < 0) LOG("[settings] quality preset %s: %s stays (locked)\n", name, sv_presets[r].key);
        else if (id == SV_ID_AMBIENT_OCCLUSION) sv_ao_by_preset = x != 0;   // (undone on a Mali / Adreno device)
    }
    sv_gen++;
    return SETDESC_PENDING;
}

// ---- the list's callbacks (ctx unused: one set per process)
static int32_t cb_get(void *ctx, uint32_t id, int32_t *v) {
    (void)ctx;
    const SetdescItem *it = sv_item(id);
    if (!it || !v || it->type == SETDESC_STRING) return SETDESC_E_INVALID;
    sv_ready();
    if (id == SV_ID_QUALITY_PRESET) return *v = sv_preset_now(), SETDESC_OK;
    if (id == SV_ID_AMBIENT_OCCLUSION) return *v = sv_cur(id), SETDESC_OK;
    if (it->type == SETDESC_ACTION) return *v = 0, SETDESC_OK;
    if (it->type == SETDESC_DYNENUM) {   // (the gpu: the device whose full name is stored; "" Auto; -1 none)
        int32_t r = -1;
        pthread_mutex_lock(&sv_mu);
        if (!sv_txt[id][0]) r = 0;
        for (int k = 0; r < 0 && k < sv_gpu_n; k++) if (!strcmp(sv_txt[id], sv_gpu_full[k])) r = k + 1;
        pthread_mutex_unlock(&sv_mu);
        return *v = r, SETDESC_OK;
    }
    *v = sv_val[id];
    return SETDESC_OK;
}

static void sv_language(int32_t v) {   // (the row's choice text: auto or a language code)
    const SetdescItem *it = sv_item(SV_ID_MENU_LANGUAGE);
    const char *t = "auto";
    for (uint32_t k = 0; it && k < it->choice_count; k++) if (it->choices[k].value == v) t = it->choices[k].text;
    gfxhost__i18n_apply(t);
}
static void sv_apply_live(uint32_t id, int32_t v) {   // a stored value the present path reads (no device work here)
    switch (id) {
    case SV_ID_PRESENT_MODE: gfxhost__present_want = v; break;
    case SV_ID_HUD: gfxhost__hud_mode = v; break;
    case SV_ID_HUD_SIZE: gfxhost__hud_size = v; break;
    case SV_ID_HUD_CORNER: gfxhost__hud_corner = v; break;
    case SV_ID_MENU_SIZE: gfxhost__menu_size = v; break;   // (menu v2: the next menu build and draw)
    case SV_ID_MENU_THEME: gfxhost__menu_theme = v; break; // (the next menu draw)
    case SV_ID_SENSE_AID: gfxhost__sense_level = v; break;  // (the next gfxhost_sense_frame and present)
    case SV_ID_QUALITY_PRESET: break;                       // (cb_set sets the members; nothing reads its own value)
    case SV_ID_AMBIENT_OCCLUSION: {                         // (the pass-rule ao rows, when bound; else kept for the bind)
        void (*set)(int) = sv_ao_set_fn;
        if (set) set(v != 0);
        break;
    }
    case SV_ID_MENU_LANGUAGE: sv_language(v); break;            // (the next frame's texts)
    case SV_ID_HDR: case SV_ID_HDR_PEAK_NITS: case SV_ID_HDR_BLACK_MNITS: case SV_ID_HDR_PAPER_WHITE:
        sv_hdr_gen++; break;                               // (device.c: a new swapchain or new values at the next frame)
    default: break;   // adaptive, resolution, upscaler, antialias, render_skip, scale_filter: read from sv_val by the present path
    }
}

static int32_t sv_store(uint32_t id, int32_t v, uint32_t origin) {
    const SetdescItem *it = sv_item(id);
    if (sv_env[id] && origin < SETDESC_ORIGIN_ENV) return SETDESC_E_LOCKED;  // (the environment wins; ENV / CLI: the aggregator's own)
    if (!sv_in_range(it, v)) return SETDESC_E_RANGE;
    sv_val[id] = v;
    if (!sv_started && sv_start_read(id) && (origin == SETDESC_ORIGIN_INI || origin == SETDESC_ORIGIN_PORT)) {
        sv_eff[id] = v;
        if (id == SV_ID_UPSCALER_TEMPORAL) sv_tu_origin = origin;
        if (id == SV_ID_UPSCALER_TEMPORAL_RATIO) sv_tr_origin = origin;
    }
    if (id == SV_ID_RESOLUTION && origin >= SETDESC_ORIGIN_PORT) sv_res_stored = 1, sv_res_1x_pending = 0, sv_res_dynamic = 0;
    if (id == SV_ID_SCREEN_LAYOUT && origin >= SETDESC_ORIGIN_INI) sv_scr_stored = 1;
    if (id == SV_ID_WIDESCREEN && origin >= SETDESC_ORIGIN_INI) sv_wide_stored = 1;
    if (sv_is_live(id)) sv_apply_live(id, v);
    return SETDESC_PENDING;
}

static int32_t sv_store_gpu(const char *name, uint32_t origin) {
    if (sv_env[SV_ID_GPU] && origin < SETDESC_ORIGIN_ENV) return SETDESC_E_LOCKED;
    if (strlen(name) >= SV_TEXT) return SETDESC_E_RANGE;
    pthread_mutex_lock(&sv_mu);
    snprintf(sv_txt[SV_ID_GPU], SV_TEXT, "%s", !strcmp(name, "auto") || !strcmp(name, "Auto") ? "" : name);
    pthread_mutex_unlock(&sv_mu);
    sv_gpu_set = 1;
    return SETDESC_PENDING;
}

static int32_t cb_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    (void)ctx;
    const SetdescItem *it = sv_item(id);
    if (!it || it->type == SETDESC_STRING) return SETDESC_E_INVALID;
    sv_ready();
    if (it->type == SETDESC_DYNENUM) {
        char name[256];
        bool found = false;
        pthread_mutex_lock(&sv_mu);
        if (v == 0) name[0] = 0, found = true;
        else if (v >= 1 && v <= sv_gpu_n) snprintf(name, sizeof name, "%s", sv_gpu_full[v - 1]), found = true;
        pthread_mutex_unlock(&sv_mu);
        return found ? sv_store_gpu(name, origin) : SETDESC_E_RANGE;
    }
    // (the menu, an ini line, the environment or the command line set the members; a port default does nothing. The
    // row is NO_PERSIST: no ini holds it unless written by hand, and then it is what the player asked for)
    if (id == SV_ID_QUALITY_PRESET) return origin < SETDESC_ORIGIN_INI ? SETDESC_PENDING : sv_preset_set(v, origin);
    if (id == SV_ID_AMBIENT_OCCLUSION) sv_ao_by_preset = 0;   // (a hand / ini value: kept on every device)
    return sv_store(id, v, origin);
}

static int32_t sv_put(char *buf, uint32_t n, const char *s) {  // snprintf-like: the length needed
    size_t l = strlen(s);
    if (buf && n) {
        size_t c = l < n - 1 ? l : n - 1;
        memcpy(buf, s, c);
        buf[c] = 0;
    }
    return (int32_t)l;
}

static int32_t cb_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    (void)ctx;
    const SetdescItem *it = sv_item(id);
    if (!it || (!buf && n)) return SETDESC_E_INVALID;
    sv_ready();
    if (it->type == SETDESC_STRING || it->type == SETDESC_DYNENUM) {
        char t[SV_TEXT];
        pthread_mutex_lock(&sv_mu);
        memcpy(t, sv_txt[id], SV_TEXT);
        pthread_mutex_unlock(&sv_mu);
        return sv_put(buf, n, t);
    }
    int32_t v = id == SV_ID_QUALITY_PRESET ? sv_preset_now() : sv_cur(id);   // (the preset the members match; Custom "")
    if (it->type == SETDESC_BOOL) return sv_put(buf, n, v ? "1" : "0");
    for (uint32_t k = 0; k < it->choice_count; k++) if (it->choices[k].value == v) return sv_put(buf, n, it->choices[k].text);
    return sv_put(buf, n, "");
}

static int32_t cb_set_text(void *ctx, uint32_t id, const char *text, uint32_t origin) {
    (void)ctx;
    const SetdescItem *it = sv_item(id);
    if (!it || !text) return SETDESC_E_INVALID;
    sv_ready();
    if (it->type == SETDESC_DYNENUM) return sv_store_gpu(text, origin);
    if (it->type == SETDESC_STRING) {
        if (sv_env[id] && origin < SETDESC_ORIGIN_ENV) return SETDESC_E_LOCKED;
        if (strlen(text) >= SV_TEXT) return SETDESC_E_RANGE;
        pthread_mutex_lock(&sv_mu);
        snprintf(sv_txt[id], SV_TEXT, "%s", text);
        pthread_mutex_unlock(&sv_mu);
        return SETDESC_PENDING;
    }
    int32_t v;
    if (id == SV_ID_RESOLUTION && (origin == SETDESC_ORIGIN_INI || origin == SETDESC_ORIGIN_PORT)) {
        int32_t r = sv_res_migrate(text, origin);
        if (r) return r;
    }
    if (!sv_parse(it, text, &v)) return SETDESC_E_RANGE;
    if (id == SV_ID_QUALITY_PRESET) return origin < SETDESC_ORIGIN_INI ? SETDESC_PENDING : sv_preset_set(v, origin);   // (as cb_set: the members)
    if (id == SV_ID_AMBIENT_OCCLUSION) sv_ao_by_preset = 0;   // (a hand / ini value: kept on every device)
    int32_t r = sv_store(id, v, origin);
    if (id == SV_ID_RESOLUTION && r == SETDESC_PENDING) sv_res_note_dynamic(text, origin == SETDESC_ORIGIN_PORT ? "port default" : "stored");
    return r;
}

static int32_t cb_state(void *ctx, uint32_t id, SetdescState *out) {
    (void)ctx;
    const SetdescItem *it = sv_item(id);
    if (!it || !out || out->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    sv_ready();
    // (origin: the aggregator fills it; the library reports ENV for its own GFXHOST_<X>, which the aggregator overwrites)
    SetdescState s = {.size = out->size, .origin = sv_env[id] ? SETDESC_ORIGIN_ENV : SETDESC_ORIGIN_DEFAULT, .locked = sv_env[id],
                      .available = 1};
    if (id == SV_ID_RENDER_SKIP) s.available = !gfxhost__fr_merged();   // (the merged frame-rate row paces time-based ports: no skip row)
    if (id == SV_ID_HDR || id == SV_ID_HDR_PEAK_NITS || id == SV_ID_HDR_BLACK_MNITS || id == SV_ID_HDR_PAPER_WHITE)
        s.available = sv_hdr_offered;   // (HDR stage 1: shown only where the window surface lists HDR10 or scRGB)
    if (id == SV_ID_UPSCALER_TEMPORAL || id == SV_ID_UPSCALER_TEMPORAL_RATIO)
        s.available = gfxhost__temporal_offered();   // (CONTRACTS §1.38: the port opted in, the device can)
    if (id == SV_ID_RAY_TRACING) s.available = gfxhost__rt_offered();   // (rt.c: the device has ray queries and is not too slow)
    if (id == SV_ID_GAME_DETAIL) s.available = gfxhost__gs_split() && gfxhost__gs_ladder() > 0;   // (NF3: the ladder as a detail lever, split ports only)
    if (id == SV_ID_UPSCALER_TEMPORAL_MIGRATED) s.available = 0;   // (the migration marker, a state row: never in the menu, the ini keeps it)
    if (id == SV_ID_AMBIENT_OCCLUSION) s.available = sv_ao_set_fn != NULL;   // (generic-ao: only where the port has an ao rule)
    if (!GFXHOST_STEREO_BUILD && (id == SV_ID_STEREO || id == SV_ID_STEREO_FORMAT || id == SV_ID_STEREO_SEPARATION ||
                                  id == SV_ID_STEREO_CONVERGENCE || id == SV_ID_STEREO_SWAP))
        s.available = 0;   // (the 3D section: x86 builds only, stereo_pack.h GFXHOST_STEREO_BUILD)
    if (id == SV_ID_ASPECT_ZOOM) {   // (the Aspect row's zoom: only where the port offers crop, GFXHOST_ASPECT_CROP=1)
        const char *c = gfxhost__getenv("GFXHOST_ASPECT_CROP");
        s.available = c && atoi(c) > 0;
    }
    if (id == SV_ID_SCREEN_LAYOUT || id == SV_ID_SCREEN_SWAP || id == SV_ID_SCREEN_ROTATE || id == SV_ID_SCREEN_HUD_SCALE ||
        id == SV_ID_SCREEN_HUD_EXPAND)
        s.available = sv_screens_offered;   // (CONTRACTS §1.40 Screens: only for a port that offered screens)
    if (id == SV_ID_WIDESCREEN) s.available = sv_wide_offered;   // (CONTRACTS §1.48 Widescreen: a 3DS port only)
    if (id == SV_ID_UI_SHARPNESS) s.available = sv_ui_tall;   // (shown on 1440p / 1600p / 2160p windows and up, hidden below)
    if (it->flags & SETDESC_F_RESTART) {
        if (it->type == SETDESC_ENUM || it->type == SETDESC_BOOL) s.pending = sv_val[id] != sv_eff[id];
        else if (id == SV_ID_GPU) {
            pthread_mutex_lock(&sv_mu);
            const char *t = sv_txt[id];
            // (before any device: nothing in effect, the stored name is what the pick will use)
            s.pending = sv_gpu_n >= 0 && strcmp(t, sv_gpu_sel_eff) != 0 &&
                        !(sv_gpu_picked >= 1 && !strcmp(t, sv_gpu_full[sv_gpu_picked - 1]));
            s.available = sv_gpu_n >= 2;
            pthread_mutex_unlock(&sv_mu);
        } else {
            pthread_mutex_lock(&sv_mu);
            s.pending = strcmp(sv_txt[id], sv_txt_eff[id]) != 0;
            pthread_mutex_unlock(&sv_mu);
        }
    }
    uint32_t n = out->size < sizeof s ? out->size : (uint32_t)sizeof s;
    memcpy(out, &s, n);
    return SETDESC_OK;
}

static int32_t cb_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)ctx;
    const SetdescItem *it = sv_item(id);
    if (!it || it->type != SETDESC_DYNENUM || !n || (!out && cap)) return SETDESC_E_INVALID;
    sv_ready();
    pthread_mutex_lock(&sv_mu);
    uint32_t count = 1u + (uint32_t)(sv_gpu_n > 0 ? sv_gpu_n : 0);
    for (uint32_t k = 0; k < count && k < cap; k++) {
        memset(&out[k], 0, sizeof out[k]);
        out[k].value = (int32_t)k;
        snprintf(out[k].label, sizeof out[k].label, "%s", k ? sv_gpu_short[k - 1] : "Auto");
        snprintf(out[k].text, sizeof out[k].text, "%s", k ? sv_gpu_full[k - 1] : "");
    }
    pthread_mutex_unlock(&sv_mu);
    *n = count;
    return SETDESC_OK;
}

static uint32_t cb_generation(void *ctx) { (void)ctx; return sv_gen; }

static const SetdescList sv_static = {
    .size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "gfxhost", .section = "video",
    .items = sv_items, .count = SV_N_ITEMS, .item_stride = sizeof(SetdescItem)};
static const SetdescList sv_inst = {
    .size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "gfxhost", .section = "video",
    .items = sv_items, .count = SV_N_ITEMS, .item_stride = sizeof(SetdescItem), .ctx = NULL,
    .get = cb_get, .set = cb_set, .get_text = cb_get_text, .set_text = cb_set_text, .state = cb_state,
    .choices = cb_choices, .generation = cb_generation};

const SetdescList *gfxhost_settings_static(uint32_t *list_count) {
    if (list_count) *list_count = 1;
    return &sv_static;
}

uint32_t gfxhost_settings_lists(struct GfxhostInstance *inst, const SetdescList **out, uint32_t cap, uint32_t *n) {
    (void)inst;
    if (!n || (!out && cap)) return 0x100u;  // GFXHOST_E_INVALID
    sv_ready();
    if (cap) out[0] = &sv_inst;
    *n = 1;
    if (!sv_owned) {
        sv_owned = 1;
        LOG("[settings] the port uses the settings lists: render scale, upscaler and anti-aliasing are the library's\n");
    }
    return 0;
}

// ---- the core's side
// gfxhost__option (host.h): the stored value for res / upscaler / AA once the port fetched the lists or GFXHOST_<X> is
// set; 0: ask the port
int gfxhost__sv_option(uint32_t opt, int32_t *v) {
    uint32_t id = opt == GFXHOST_OPT_RES_MODE ? SV_ID_RESOLUTION : opt == GFXHOST_OPT_UPSCALER ? SV_ID_UPSCALER :
                  opt == GFXHOST_OPT_ANTIALIAS ? SV_ID_ANTIALIAS : 0;
    if (!id) return 0;
    sv_ready();
    if (!sv_owned && !sv_env[id]) return 0;
    *v = id == SV_ID_RESOLUTION ? res_resolve(sv_val[id], sv_res_discrete != 1) : sv_val[id];   // (Auto: the device default)
    return 1;
}

// The device pick's list (menu.c gfxhost__menu_gpu_devices forwards it): names, the picked device (k, 0 Auto)
int gfxhost__sv_owned(void) { return sv_owned; }

void gfxhost__sv_gpu_devices(int n, const char *const *names, int32_t picked) {
    sv_ready();
    if (n > SV_GPU_MAX) n = SV_GPU_MAX;
    pthread_mutex_lock(&sv_mu);
    sv_gpu_n = n < 0 ? 0 : n;
    for (int k = 0; k < sv_gpu_n; k++) {
        snprintf(sv_gpu_full[k], sizeof sv_gpu_full[k], "%s", names[k] ? names[k] : "?");
        gfxhost__gpu_short_name(sv_gpu_full[k], sv_gpu_short[k], sizeof sv_gpu_short[k]);
    }
    sv_gpu_picked = picked >= 1 && picked <= sv_gpu_n ? picked : 0;
    snprintf(sv_gpu_sel_eff, sizeof sv_gpu_sel_eff, "%s", sv_txt[SV_ID_GPU]);
    pthread_mutex_unlock(&sv_mu);
    sv_gen++;
}

// The gpu item's stored name for the device pick, when the port set it through the list ("" Auto); NULL: not set
const char *gfxhost__sv_gpu_sel(void) {
    if (!sv_gpu_set) return NULL;
    pthread_mutex_lock(&sv_mu);
    memcpy(sv_gpu_sel_copy, sv_txt[SV_ID_GPU], SV_TEXT);
    pthread_mutex_unlock(&sv_mu);
    return sv_gpu_sel_copy;
}

// Adaptive performance (adaptive.c): the stored value, read at each decision (not cached: the setup screen and the
// menu change it live)
int32_t gfxhost__sv_adaptive(void) {
    sv_ready();
    return atomic_load_explicit(&sv_val[SV_ID_ADAPTIVE], memory_order_relaxed);
}

// fps_target (fps_target.c): the stored value, read by the present's pacer each frame
int32_t gfxhost__sv_fps_target(void) {
    sv_ready();
    return sv_val[SV_ID_FPS_TARGET];
}

// the fixed-rate cap: fps_target's 30 .. 120 where the library does not pace (not merged: the port paces itself, or
// its class is native only); 0 = no cap
static int32_t sv_cap(void) {
    int32_t t = sv_val[SV_ID_FPS_TARGET];
    return gfxhost__fr_merged() || t < 3 ? 0 : t;
}

// The frame-rate cap: called by the present (one thread) before the window image is acquired
void gfxhost__fps_cap_wait(void) {
    static uint64_t next;
    static int32_t last = -1;
    sv_ready();
    int32_t cap = sv_cap();
    if (cap != last) {
        if (cap > 0) LOG("[vk] frame rate cap: %d fps\n", (int)cap);
        else if (last > 0) LOG("[vk] frame rate cap: off\n");
        last = cap, next = 0;
    }
    if (cap <= 0 || __builtin_expect(gfxhost__bench_unlock(), 0)) return;   // (NXGLUE_BENCH=uncap: no cap wait)
    uint64_t per = 1000000000ull / (uint64_t)cap, now = gfxhost__now_ns();
    if (next > now && next - now <= per) {
        uint64_t d = next - now;
        struct timespec ts = {(time_t)(d / 1000000000ull), (long)(d % 1000000000ull)};
        while (nanosleep(&ts, &ts) != 0) {}
        now = next;
    }
    next = next && now >= next && now - next < per ? next + per : now + per;   // (late by a whole period: start over)
}

int gfxhost__sv_fps_cap(void) { sv_ready(); return sv_cap(); }
int gfxhost__sv_render_skip(void) { sv_ready(); return sv_val[SV_ID_RENDER_SKIP]; }
// 3D display output (VR V1 S1, stereo_pack.h): mode, format, separation, convergence, swap, as the present reads them
void gfxhost__sv_stereo(int32_t v[5]) {
    sv_ready();
    // (a build without 3D output, stereo_pack.h GFXHOST_STEREO_BUILD 0: off whatever is stored; the stored value round-trips
    // as the settings contract wants, so an ini shared with an x86 box keeps its 3D rows)
    v[0] = stereo_build_mode(sv_val[SV_ID_STEREO]), v[1] = sv_val[SV_ID_STEREO_FORMAT], v[2] = sv_val[SV_ID_STEREO_SEPARATION];
    v[3] = sv_val[SV_ID_STEREO_CONVERGENCE], v[4] = sv_val[SV_ID_STEREO_SWAP];
}
// An outside renderer's screens (CONTRACTS §1.40 Screens, ext_screens.c): the layout (GFXHOST_SCREEN_LAYOUT_*), swap,
// quarter turns clockwise, as the present reads them
void gfxhost__sv_screens(int32_t v[3]) {
    sv_ready();
    v[0] = sv_val[SV_ID_SCREEN_LAYOUT], v[1] = sv_val[SV_ID_SCREEN_SWAP], v[2] = sv_val[SV_ID_SCREEN_ROTATE];
}
// (HOST_ABI 51) the HUD widgets' rows: Inset size (percent) and Both screens when needed (0 / 1)
void gfxhost__sv_screens_hud(int32_t v[2]) {
    sv_ready();
    v[0] = sv_val[SV_ID_SCREEN_HUD_SCALE], v[1] = sv_val[SV_ID_SCREEN_HUD_EXPAND];
}
// (ext_screens.c: gfxhost_vk_external_layouts, or the first gfxhost_vk_external_present_screens) the Screens rows show;
// dflt >= 0: the port's default layout, the row's value until the ini, the menu or the environment set it
void gfxhost__sv_screens_offer(int32_t dflt) {
    sv_ready();
    if (dflt >= 0 && !sv_env[SV_ID_SCREEN_LAYOUT] && !sv_scr_stored) sv_store(SV_ID_SCREEN_LAYOUT, dflt, SETDESC_ORIGIN_PORT);
    if (!sv_screens_offered) sv_screens_offered = 1, sv_gen++;
}
// (pica_lib.c: gfxhost_pica_setup) the Widescreen row shows; dflt: the port's default (0 / 1), the row's value until the
// ini, the menu or the environment set it
void gfxhost__sv_widescreen_offer(int32_t dflt) {
    sv_ready();
    if (!sv_env[SV_ID_WIDESCREEN] && !sv_wide_stored) sv_store(SV_ID_WIDESCREEN, dflt ? 1 : 0, SETDESC_ORIGIN_PORT);
    if (!sv_wide_offered) sv_wide_offered = 1, sv_gen++;
}
// (pica_lib.c: each frame) the Widescreen row: 1 on
int gfxhost__sv_widescreen(void) { sv_ready(); return sv_val[SV_ID_WIDESCREEN] != 0; }
// (ext_screens.c: the hotkeys) the layout the player switched to, stored as a menu change (the ini takes it at its next
// save: menu close, quit). SETDESC_PENDING, or SETDESC_E_LOCKED (NXGLUE_SCREEN_LAYOUT set) / _E_RANGE.
int32_t gfxhost__sv_screens_set(int32_t layout) {
    sv_ready();
    return sv_store(SV_ID_SCREEN_LAYOUT, layout, SETDESC_ORIGIN_MENU);
}
// (ext_screens.c: the swap action) flip the screen_swap row as a menu change; *now = the new value. As _set: PENDING, or negative when locked (NXGLUE_SCREEN_SWAP set)
int32_t gfxhost__sv_screens_swap_flip(int32_t *now) {
    sv_ready();
    int32_t nv = sv_val[SV_ID_SCREEN_SWAP] ? 0 : 1;
    int32_t r = sv_store(SV_ID_SCREEN_SWAP, nv, SETDESC_ORIGIN_MENU);
    if (r >= 0) *now = nv;
    return r;
}
// The Aspect row (device.c, aspect_layout.h): the mode (ASPECT_*, 5 auto), the zoom in %, and 1 when the player, the
// ini or the environment set the mode (else the port's GFXHOST_WIDE alias picks fill)
void gfxhost__sv_aspect(int32_t v[3]) {
    sv_ready();
    const SetdescItem *it = sv_item(SV_ID_ASPECT);
    v[0] = sv_val[SV_ID_ASPECT], v[1] = sv_val[SV_ID_ASPECT_ZOOM];
    v[2] = sv_env[SV_ID_ASPECT] || sv_val[SV_ID_ASPECT] != it->def;
}
// 3D display output S3 (stereo_out.c, at window open): the 3D mode and the output size row's value in effect (restart: the start's)
void gfxhost__sv_stereo_start(int32_t v[2]) {
    sv_ready();
    v[0] = stereo_build_mode(sv_val[SV_ID_STEREO]), v[1] = sv_eff[SV_ID_STEREO_FORMAT];
    if (!GFXHOST_STEREO_BUILD && sv_val[SV_ID_STEREO])
        LOG("[stereo] 3D mode %d stored: 3D output is built for x86 only; off on this CPU\n", sv_val[SV_ID_STEREO]);
}
// (stereo_out.c, at window open) the 3D rows' values the output offers (bit v; 0: every value) and the display's EDID
// hints (bit v: listed by the display's 3D block); no3d: the EDID was read and has no 3D block (the menu's note)
static _Atomic unsigned sv_st_ok[2], sv_st_hint[2];
static _Atomic int sv_st_no3d;
void gfxhost__sv_stereo_output(unsigned mode_ok, unsigned fmt_ok, unsigned mode_hint, unsigned fmt_hint, bool no3d) {
    sv_st_ok[0] = mode_ok, sv_st_ok[1] = fmt_ok, sv_st_hint[0] = mode_hint, sv_st_hint[1] = fmt_hint, sv_st_no3d = no3d;
    sv_gen++;
}
// (menu.c) a value of the 3D mode row (format false) or the size row (true) the output offers
bool gfxhost__stereo_value_offered(bool format, int32_t v) {
    const unsigned m = sv_st_ok[format];
    return !m || (v >= 0 && v < 32 && (m >> v & 1));
}
// (menu.c) 1: the display's EDID lists it; -1: the display has no 3D block (set its 3D mode by hand); 0: no hint
int gfxhost__stereo_value_hint(bool format, int32_t v) {
    if (v <= 0) return 0;   // (off / auto)
    if (v < 32 && (sv_st_hint[format] >> v & 1)) return 1;
    return sv_st_no3d && !format ? -1 : 0;
}
// (stereo_out.c, at window open) a fixed output mode does not offer the 3D mode / size in effect: the ones it does, for
// this run (the output-mode filter, owner 12-03; the menu then offers only those)
void gfxhost__sv_stereo_fallback(int32_t mode, int32_t format) {
    sv_ready();
    sv_val[SV_ID_STEREO] = sv_eff[SV_ID_STEREO] = mode;
    sv_val[SV_ID_STEREO_FORMAT] = sv_eff[SV_ID_STEREO_FORMAT] = format;
    sv_gen++;
}
int gfxhost__sv_scale_filter(void) { sv_ready(); return sv_val[SV_ID_SCALE_FILTER]; }   // (exec_present.c vk_present_draw: the present filter)
// (temporal.c) the temporal upscaler row's value in effect (restart: the start's)
int gfxhost__sv_upscaler_temporal(void) { sv_ready(); return sv_eff[SV_ID_UPSCALER_TEMPORAL]; }
// (temporal.c) the render-ratio row's value in effect (restart: the start's)
int gfxhost__sv_upscaler_temporal_ratio(void) { sv_ready(); return sv_eff[SV_ID_UPSCALER_TEMPORAL_RATIO]; }
// (temporal.c, the F3 hidden-value line) where the row's start value came from: "the environment" / "the ini" / "the port's default"
const char *gfxhost__sv_upscaler_temporal_from(void) {
    sv_ready();
    return sv_env[SV_ID_UPSCALER_TEMPORAL] ? "the environment" : sv_tu_origin == SETDESC_ORIGIN_PORT ? "the port's default" : "the ini";
}

// The one-time temporal migration (owner 11-30 sgsr2-default-1130-fu1, CONTRACTS §1.38). The ini writer saves every key,
// so an ini saved before the auto default holds upscaler_temporal = off and upscaler_temporal_ratio = resolution, which
// would win over auto for good. On an Arm Mali / Qualcomm Adreno GPU (temporal.c, once the class is known, before the
// device is made) such ini values become auto, once per ini: the marker upscaler_temporal_migrated = 1 (hidden from the
// menu, saved with the ini at its next save) stops it from running again, so an Off the player picks later stays. Only
// ini values move: the environment, a port default and any other ini value win as before. Desktop / other / unknown
// classes do nothing (the marker stays 0 there).
void gfxhost__sv_temporal_migrate(bool mobile, const char *kind) {
    sv_ready();
    if (!mobile || sv_val[SV_ID_UPSCALER_TEMPORAL_MIGRATED]) return;
    bool tu = !sv_env[SV_ID_UPSCALER_TEMPORAL] && sv_tu_origin == SETDESC_ORIGIN_INI &&
              sv_val[SV_ID_UPSCALER_TEMPORAL] == GFXHOST__TEMPORAL_OFF;
    bool tr = !sv_env[SV_ID_UPSCALER_TEMPORAL_RATIO] && sv_tr_origin == SETDESC_ORIGIN_INI &&
              sv_val[SV_ID_UPSCALER_TEMPORAL_RATIO] == GFXHOST__TEMPORAL_RATIO_RESOLUTION;
    if (tu) sv_val[SV_ID_UPSCALER_TEMPORAL] = sv_eff[SV_ID_UPSCALER_TEMPORAL] = GFXHOST__TEMPORAL_AUTO;
    if (tr) sv_val[SV_ID_UPSCALER_TEMPORAL_RATIO] = sv_eff[SV_ID_UPSCALER_TEMPORAL_RATIO] = GFXHOST__TEMPORAL_RATIO_AUTO;
    sv_val[SV_ID_UPSCALER_TEMPORAL_MIGRATED] = sv_eff[SV_ID_UPSCALER_TEMPORAL_MIGRATED] = 1;
    LOG("[settings] upscaler_temporal: one-time migration on %s: %s%s%s (the ini takes it with upscaler_temporal_migrated = 1 at its next save)\n",
        kind ? kind : "a mobile GPU", tu ? "ini off -> auto" : "upscaler_temporal kept", tr ? ", ini ratio resolution -> auto" : "",
        tu || tr ? "" : " (nothing saved before the auto default)");
    sv_gen++;
}

// Device facts (device.c): the resolution default follows the device while nothing stored a value; a v0.2.x 1x read
// before the device was known becomes 720p on an integrated GPU (the v0.2.x picture there)
void gfxhost__sv_device_facts(bool discrete) {
    sv_ready();
    sv_started = 1;   // (the start: from now an ini or port value of a start-read restart item waits for the restart)
    sv_res_discrete = discrete ? 1 : 0;
    if (sv_val[SV_ID_RESOLUTION] == RES_AUTO)
        LOG("[settings] resolution auto: %s (%s GPU)\n", discrete ? "Match display" : "Console", discrete ? "discrete" : "not a discrete");
    if (sv_res_1x_pending && !discrete && sv_val[SV_ID_RESOLUTION] == RES_LINES_BASE + 1080) sv_val[SV_ID_RESOLUTION] = RES_LINES_BASE + 720;
    sv_res_1x_pending = 0;
    sv_gen++;
}
// Ambient occlusion (generic-ao, owner 12-01). pass_rules.c binds its ao rows when it reads a port's rules that have an
// ao rule (set / get the rows; it holds its own lock in them) and takes the value to start them with: the stored value
// when one was stored (ini, menu, preset, environment), else -1 (the rows keep the rule's default, off).
int32_t gfxhost__sv_ao_bind(void (*set)(int on), int (*get)(void)) {
    sv_ready();
    sv_ao_set_fn = set, sv_ao_get_fn = get;
    sv_gen++;
    const SetdescItem *it = sv_item(SV_ID_AMBIENT_OCCLUSION);
    return sv_env[SV_ID_AMBIENT_OCCLUSION] || sv_val[SV_ID_AMBIENT_OCCLUSION] != it->def ? sv_val[SV_ID_AMBIENT_OCCLUSION] : -1;
}
// The device's class for the preset member (device.c, a device fact: Mali or Adreno by vendor / driver id). There a
// preset never turns AO on, and a native a preset stored before the device was known (NXGLUE_QUALITY_PRESET) goes off.
void gfxhost__sv_ao_device(bool mobile) {
    sv_ready();
    sv_ao_mobile = mobile ? 1 : 0;
    if (mobile && sv_ao_by_preset && sv_val[SV_ID_AMBIENT_OCCLUSION]) {
        sv_ao_by_preset = 0;
        sv_store(SV_ID_AMBIENT_OCCLUSION, 0, SETDESC_ORIGIN_ENV);
        LOG("[settings] quality preset: ambient occlusion left out (Mali / Adreno GPU)\n");
    }
    sv_gen++;
}
// HDR output (stage 1, device.c): the four rows' stored values (hdr mode, peak nits, black thousandths, paper white)
// and a generation that changes when one is stored; the surface's offer, which shows the rows
void gfxhost__sv_hdr(int32_t out[4]) {
    sv_ready();
    out[0] = sv_val[SV_ID_HDR], out[1] = sv_val[SV_ID_HDR_PEAK_NITS];
    out[2] = sv_val[SV_ID_HDR_BLACK_MNITS], out[3] = sv_val[SV_ID_HDR_PAPER_WHITE];
}
uint32_t gfxhost__sv_hdr_gen(void) { return atomic_load_explicit(&sv_hdr_gen, memory_order_relaxed); }
void gfxhost__sv_hdr_offered(bool offered) {
    if ((int)offered != sv_hdr_offered) sv_hdr_offered = offered, sv_gen++;
}
// Heavy scene size (scene_drop): follow (0) / off (1, default; the quality presets set it); read by gfxhost_game_size_pick
int gfxhost__sv_scene_drop_off(void) { sv_ready(); return sv_val[SV_ID_SCENE_DROP] == 1; }
// Game detail size (game_detail, NF3): console (0, default) / follow (1); read by game_size.c gs_in on split ports
int gfxhost__sv_game_detail_follow(void) { sv_ready(); return sv_val[SV_ID_GAME_DETAIL] == 1; }
// Sharpness (sharpness; live): auto (0, default) / off (1) / low (2) / medium (3) / high (4); read by the present each frame
int gfxhost__sv_sharpness(void) { sv_ready(); return sv_val[SV_ID_SHARPNESS]; }
// UI sharpness (ui_sharpness; live): the same values, for the upscale of the image holding the UI with the scene / UI split
// on; its row is shown when the window image has 1440 lines or more (exec_present.c post_process calls gfxhost__sv_win_lines)
int gfxhost__sv_ui_sharpness(void) { sv_ready(); return sv_val[SV_ID_UI_SHARPNESS]; }
void gfxhost__sv_win_lines(unsigned lines) { int t = lines >= 1440; if (t != sv_ui_tall) sv_ui_tall = t, sv_gen++; }
// Dithering (dither; live): off (0, default) / on (1) / deband (2) / grain (3); read by the present and the HDR encode each frame
int gfxhost__sv_dither(void) { sv_ready(); return sv_val[SV_ID_DITHER]; }

// Tests: every value back to its start state (the environment is read again)
void gfxhost__sv_test_reset(void) {
    pthread_mutex_lock(&sv_mu);
    sv_gpu_n = -1, sv_gpu_picked = 0, sv_gpu_sel_eff[0] = 0;
    pthread_mutex_unlock(&sv_mu);
    sv_owned = 0;
    sv_gpu_set = 0;
    sv_res_stored = sv_res_1x_pending = 0, sv_res_discrete = -1;
    sv_hdr_offered = 0;
    sv_screens_offered = sv_scr_stored = 0;
    sv_wide_offered = sv_wide_stored = 0;
    sv_ui_tall = 0;
    sv_started = 0;
    sv_ao_set_fn = NULL, sv_ao_get_fn = NULL, sv_ao_mobile = -1, sv_ao_by_preset = 0, sv_preset_pick = -1;
    sv_tu_origin = sv_tr_origin = 0;
    sv_init();
    sv_gen++;
}
