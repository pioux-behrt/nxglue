// The library's [video] settings list (src/nvn/settings_video.c, include/gfxhost_settings.h, CONTRACTS §1.20 r36)
// against the shared conformance header (shared/settings/setdesc_conformance.h): the table, static versus instance, every
// callback on a fresh instance, the threads case (t_video_threads, also built under TSan by make test-setdesc), and
// what is gfx-host's own: GPU by name, the present atomic, render scale / upscaler / AA taken from the port's option()
// once the lists are fetched, the environment lock and the frame rate cap. (GfxhostSettingInfo: t_core_settinginfo.c)
// No GPU, no port. Run with a case name to run only that case.
// SPDX-License-Identifier: MIT
#define SETDESC_CONF_THREADS 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "fps_target.h"
#include "host.h"
#include "menu.h"
#include "i18n.h"
#include "gfxhost.h"
#include "gfxhost_menu.h"
#include "gfxhost_settings.h"
#include "gfxhost_entry.h"
#include "setdesc_conformance.h"
#include "stereo_pack.h"   // (GFXHOST_STEREO_BUILD; t_core_settings_nostereo builds this file with it 0)

extern int gfxhost__hud_mode, gfxhost__hud_size, gfxhost__hud_corner;   // (hud_text.c)

int gfxhost__sv_res_was_dynamic(void);
int gfxhost__sv_dither(void);   // (settings_video.c)
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- a fake port: its option() values and settings (the environment as the host table hands it)
static int32_t port_opt[8];
static const char *fake_env[8][2];
static int32_t f_option(void *hc, uint32_t id) { (void)hc; return id < 8 ? port_opt[id] : 0; }
static const char *f_setting(void *hc, const char *k) {
    (void)hc;
    for (int i = 0; i < 8 && fake_env[i][0]; i++) if (!strcmp(fake_env[i][0], k)) return fake_env[i][1];
    return NULL;
}
static void host_reset(void) {
    memset(port_opt, 0, sizeof port_opt), memset(fake_env, 0, sizeof fake_env);
    gfxhost__host.option = f_option, gfxhost__host.setting = f_setting;
    gfxhost__sv_test_reset();
}

static const SetdescList *inst_list(void) {
    const SetdescList *out[2] = {0};
    uint32_t n = 0;
    CHECK(gfxhost_settings_lists(NULL, out, 2, &n) == 0 && n == 1 && out[0]);
    return out[0];
}
static const SetdescItem *item_by_key(const SetdescList *l, const char *key) {
    for (uint32_t i = 0; i < l->count; i++) if (!strcmp(SETDESC_ITEM_AT(l, i)->key, key)) return SETDESC_ITEM_AT(l, i);
    return NULL;
}
static int env_known(void *user, const char *suffix) {   // every env suffix is a row of src/settings/settings.tsv
    (void)user;                                          // (GFXHOST_<X>, or NXGLUE_<X> for a player row)
    char name[96], name2[96], line[2048];
    snprintf(name, sizeof name, "GFXHOST_%s\t", suffix);
    snprintf(name2, sizeof name2, "NXGLUE_%s\t", suffix);
    FILE *f = fopen("src/settings/settings.tsv", "r");   // (the tests run from the repo's top folder)
    if (!f) return 0;
    int found = 0;
    while (!found && fgets(line, sizeof line, f))
        found = !strncmp(line, name, strlen(name)) || !strncmp(line, name2, strlen(name2));
    fclose(f);
    return found;
}
static const char *const two_gpus[] = {"AMD Radeon 780M Graphics (RADV PHOENIX)", "NVIDIA GeForce RTX 2060"};

static void t_video_conforms(void) {
    host_reset();
    gfxhost__sv_gpu_devices(2, two_gpus, 0);   // (two devices: the DYNENUM has three choices)
    uint32_t ns = 0;
    const SetdescList *st = gfxhost_settings_static(&ns);
    CHECK(ns == 1 && st && st->ctx == NULL && st->get == NULL && st->set == NULL && st->state == NULL);
    CHECK(!strcmp(st->owner, "gfxhost") && !strcmp(st->section, "video") && st->count >= 8);
    SetdescConfOpts o = {.name = "gfxhost video", .env_known = env_known};
    int f = setdesc_conf_list(st, inst_list(), &o);
    CHECK(f == 0);
    const SetdescList *lists[1] = {inst_list()};
    CHECK(setdesc_conf_lists(lists, 1, &o) == 0);
    uint32_t n = 7;
    CHECK(gfxhost_settings_lists(NULL, NULL, 0, &n) == 0 && n == 1);
    CHECK(gfxhost_settings_lists(NULL, NULL, 1, &n) == 0x100u && gfxhost_settings_lists(NULL, NULL, 0, NULL) == 0x100u);
    // the player items of the design's [video] list, legacy flags on v0.2.1 keys
    static const char *const want[] = {"resolution", "upscaler", "antialias", "present_mode", "gpu", "fps_target", "hud", "hud_size"};
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        const SetdescItem *it = item_by_key(st, want[i]);
        CHECK(it && it->audience == SETDESC_AUD_PLAYER);
        if (it && i < 5) CHECK(it->flags & SETDESC_F_LEGACY_FLAT);
    }
    CHECK(item_by_key(st, "gpu")->type == SETDESC_DYNENUM && (item_by_key(st, "gpu")->flags & SETDESC_F_RESTART));
    CHECK(item_by_key(st, "present_mode")->flags & SETDESC_F_ENV_NXGLUE);   // (NXGLUE_PRESENT: one name, no VK_ alias)
    CHECK(!(item_by_key(st, "present_mode")->flags & SETDESC_F_VK_ALIAS));
}

static void t_video_threads(void) {
    host_reset();
    gfxhost__sv_gpu_devices(2, two_gpus, 0);
    SetdescConfOpts o = {.name = "gfxhost video", .thread_ms = 300};
    CHECK(setdesc_conf_threads(inst_list(), &o) == 0);
}

static void t_gpu_by_name(void) {
    host_reset();
    const SetdescList *l = inst_list();
    uint32_t id = item_by_key(l, "gpu")->id;
    SetdescState s = {.size = sizeof s};
    char t[256];
    // before the device: the stored name is the pick's choice (in place of gfxhost_menu_gpu_saved)
    CHECK(gfxhost__sv_gpu_sel() == NULL);
    CHECK(l->set_text(l->ctx, id, "NVIDIA GeForce RTX 2060", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__sv_gpu_sel() && !strcmp(gfxhost__sv_gpu_sel(), "NVIDIA GeForce RTX 2060"));
    CHECK(!strcmp(gfxhost__menu_gpu_saved_sel(), "NVIDIA GeForce RTX 2060"));
    CHECK(l->state(l->ctx, id, &s) == SETDESC_OK && s.pending == 0 && s.available == 0);   // (no device known yet)
    gfxhost__sv_gpu_devices(2, two_gpus, 2);   // (the pick found it: device 2)
    int32_t v = -5;
    CHECK(l->get(l->ctx, id, &v) == SETDESC_OK && v == 2);
    CHECK(l->state(l->ctx, id, &s) == SETDESC_OK && s.pending == 0 && s.available == 1);
    SetdescDynChoice dc[4];
    uint32_t n = 0;
    CHECK(l->choices(l->ctx, id, dc, 4, &n) == SETDESC_OK && n == 3);
    CHECK(!strcmp(dc[0].label, "Auto") && !strcmp(dc[0].text, "") && dc[1].value == 1 && !strcmp(dc[1].label, "Radeon 780M") &&
          !strcmp(dc[2].label, "RTX 2060") && !strcmp(dc[2].text, two_gpus[1]));
    CHECK(l->set(l->ctx, id, 1, SETDESC_ORIGIN_MENU) == SETDESC_PENDING);   // the other device: at the next start
    CHECK(l->get_text(l->ctx, id, t, sizeof t) == (int32_t)strlen(two_gpus[0]) && !strcmp(t, two_gpus[0]));
    CHECK(l->state(l->ctx, id, &s) == SETDESC_OK && s.pending == 1);
    CHECK(l->set(l->ctx, id, 3, SETDESC_ORIGIN_MENU) == SETDESC_E_RANGE);
    CHECK(l->set_text(l->ctx, id, "auto", SETDESC_ORIGIN_INI) == SETDESC_PENDING);   // (v0.2.1 ini: "auto" = "")
    CHECK(l->get_text(l->ctx, id, t, sizeof t) == 0 && l->get(l->ctx, id, &v) == SETDESC_OK && v == 0);
    CHECK(l->set_text(l->ctx, id, "Some Other GPU", SETDESC_ORIGIN_INI) == SETDESC_PENDING);  // a missing device: -1, name kept
    CHECK(l->get(l->ctx, id, &v) == SETDESC_OK && v == -1 && l->get_text(l->ctx, id, t, sizeof t) > 0 && !strcmp(t, "Some Other GPU"));
    uint32_t g = l->generation(l->ctx);
    static const char *const one[] = {"Mali-G610"};
    gfxhost__sv_gpu_devices(1, one, 0);
    CHECK(l->generation(l->ctx) != g);   // (the device list changed)
    CHECK(l->state(l->ctx, id, &s) == SETDESC_OK && s.available == 0);   // one device: hidden
}

static void t_present_and_hud_live(void) {
    host_reset();
    const SetdescList *l = inst_list();
    uint32_t pm = item_by_key(l, "present_mode")->id, hud = item_by_key(l, "hud")->id, hs = item_by_key(l, "hud_size")->id;
    gfxhost__present_want = -1;
    CHECK(l->set(l->ctx, pm, GFXHOST_VSYNC_FAST, SETDESC_ORIGIN_MENU) == SETDESC_PENDING && gfxhost__present_want == GFXHOST_VSYNC_FAST);
    CHECK(l->set_text(l->ctx, pm, "adaptive", SETDESC_ORIGIN_INI) == SETDESC_PENDING && gfxhost__present_want == GFXHOST_VSYNC_ADAPTIVE);
    char t[64];
    CHECK(l->get_text(l->ctx, pm, t, sizeof t) > 0 && !strcmp(t, "fifo_relaxed"));
    CHECK(l->set_text(l->ctx, hud, "frametime", SETDESC_ORIGIN_INI) == SETDESC_PENDING && gfxhost__hud_mode == 2);
    CHECK(l->set_text(l->ctx, hud, "on", SETDESC_ORIGIN_INI) == SETDESC_PENDING && gfxhost__hud_mode == 3);   // (alias)
    CHECK(l->set(l->ctx, hs, 1, SETDESC_ORIGIN_MENU) == SETDESC_PENDING && gfxhost__hud_size == 1);
    l->set(l->ctx, hud, 0, SETDESC_ORIGIN_MENU), l->set(l->ctx, hs, 0, SETDESC_ORIGIN_MENU);
    gfxhost__present_want = -1;
}

// Quality preset Ultra (owner 12-01, generic-ao): High + ambient_occlusion native. The AO member acts on the pass-rule
// ao rows once pass_rules.c binds them (a fake pair here), is left out on Mali / Adreno and where no ao rule exists, and
// the row reads Ultra (not High) while the two are equal there.
// 3D output is x86-only (owner 12-05): a build without it (GFXHOST_STEREO_BUILD 0: Arm, or t_core_settings_nostereo)
// hides the five 3D rows and reads the mode as off whatever the environment, the ini or the menu stored (the stored
// value still round-trips: setdesc conformance); an x86 build takes it.
static void t_stereo_build(void) {
    host_reset();
    fake_env[0][0] = "NXGLUE_STEREO", fake_env[0][1] = "sbs";
    gfxhost__sv_test_reset();
    const SetdescList *l = inst_list();
    static const char *keys[] = {"stereo", "stereo_format", "stereo_separation", "stereo_convergence", "stereo_swap"};
    SetdescState s = {.size = sizeof s};
    for (int k = 0; k < 5; k++) {
        const SetdescItem *it = item_by_key(l, keys[k]);
        CHECK(it && l->state(l->ctx, it->id, &s) == SETDESC_OK && s.available == GFXHOST_STEREO_BUILD);
    }
    extern void gfxhost__sv_stereo(int32_t v[5]);
    extern void gfxhost__sv_stereo_start(int32_t v[2]);
    int32_t v[5], st[2];
    gfxhost__sv_stereo(v), gfxhost__sv_stereo_start(st);
    CHECK(v[0] == (GFXHOST_STEREO_BUILD ? STEREO_SBS : STEREO_OFF) && st[0] == v[0]);   // (the environment's sbs)
    host_reset();   // (no environment: an ini / menu value)
    l = inst_list();
    uint32_t id = item_by_key(l, "stereo")->id;
    CHECK(l->set_text(l->ctx, id, "tb", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    gfxhost__sv_stereo(v);
    CHECK(v[0] == (GFXHOST_STEREO_BUILD ? STEREO_TB : STEREO_OFF));
    CHECK(l->get(l->ctx, id, &v[1]) == SETDESC_OK && v[1] == STEREO_TB);   // (stored as set, both builds)
    CHECK(stereo_build_mode(STEREO_SEQ) == (GFXHOST_STEREO_BUILD ? STEREO_SEQ : STEREO_OFF));
    CHECK(l->set_text(l->ctx, id, "off", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
}
static int fake_ao_on, fake_ao_sets;
static void f_ao_set(int on) { fake_ao_on = on, fake_ao_sets++; }
static int f_ao_get(void) { return fake_ao_on; }
static void t_quality_ultra(void) {
    char t[64];
    host_reset();
    const SetdescList *l = inst_list();
    uint32_t qp = item_by_key(l, "quality_preset")->id, ao = item_by_key(l, "ambient_occlusion")->id;
    uint32_t as = item_by_key(l, "aniso")->id;
    SetdescState st = {.size = sizeof st};
    CHECK(l->state(l->ctx, ao, &st) == SETDESC_OK && !st.available);   // (no ao rule yet: hidden)
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "game"));   // (defaults unchanged: Game, AO off)
    // a port with an ao rule on a desktop GPU: Ultra turns the rows on, High turns them off again
    fake_ao_on = 0, fake_ao_sets = 0;
    CHECK(gfxhost__sv_ao_bind(f_ao_set, f_ao_get) == -1);   // (nothing stored: the rule's default)
    gfxhost__sv_ao_device(false);
    CHECK(l->state(l->ctx, ao, &st) == SETDESC_OK && st.available);
    CHECK(l->set_text(l->ctx, qp, "ultra", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && fake_ao_on == 1);
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "ultra"));
    CHECK(l->get_text(l->ctx, ao, t, sizeof t) > 0 && !strcmp(t, "native"));
    CHECK(l->get_text(l->ctx, as, t, sizeof t) > 0 && !strcmp(t, "16x"));
    CHECK(l->set_text(l->ctx, qp, "high", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && fake_ao_on == 0);
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "high"));
    fake_ao_on = 1;   // (the port's own Effects row turned on: the item follows, High no longer matches)
    CHECK(l->get_text(l->ctx, ao, t, sizeof t) > 0 && !strcmp(t, "native"));
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "ultra"));
    CHECK(l->set_text(l->ctx, ao, "off", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && fake_ao_on == 0);
    // Mali / Adreno: Ultra leaves AO alone (Ultra = High there) and the row reads what was picked
    host_reset();
    l = inst_list();
    fake_ao_on = 0;
    gfxhost__sv_ao_bind(f_ao_set, f_ao_get);
    gfxhost__sv_ao_device(true);
    CHECK(l->set_text(l->ctx, qp, "ultra", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && fake_ao_on == 0);
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "ultra"));
    CHECK(l->set_text(l->ctx, qp, "high", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && fake_ao_on == 0);
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "high"));
    CHECK(l->set_text(l->ctx, ao, "native", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && fake_ao_on == 1);   // (by hand: allowed)
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "high"));   // (the member is out of the presets there)
    // NXGLUE_QUALITY_PRESET=ultra before the device is known: stored, bound, then undone on a Mali / Adreno device
    host_reset();
    fake_env[0][0] = "NXGLUE_QUALITY_PRESET", fake_env[0][1] = "ultra";
    gfxhost__sv_test_reset();
    l = inst_list();
    fake_ao_on = 0;
    CHECK(gfxhost__sv_ao_bind(f_ao_set, f_ao_get) == 1);
    f_ao_set(1);   // (pass_rules.c starts the rows with the bound value)
    gfxhost__sv_ao_device(true);
    CHECK(fake_ao_on == 0);
    CHECK(l->get_text(l->ctx, ao, t, sizeof t) > 0 && !strcmp(t, "off"));
    // no ao rule (nothing bound): Ultra stores native for a later bind, the row stays hidden, the preset reads Ultra
    host_reset();
    l = inst_list();
    gfxhost__sv_ao_device(false);
    CHECK(l->set_text(l->ctx, qp, "ultra", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(l->get_text(l->ctx, qp, t, sizeof t) > 0 && !strcmp(t, "ultra"));
    CHECK(l->state(l->ctx, ao, &st) == SETDESC_OK && !st.available);
    l->set_text(l->ctx, qp, "game", SETDESC_ORIGIN_MENU);
    host_reset();
}

// UI i18n M1 step 7: the Language row (key language, System page): ini round trip, live apply, auto by default.
// The core tests carry only the English table: a language without one stays English (the shipped tables come at step 9).
static void t_language(void) {
    host_reset();
    const SetdescList *l = inst_list();
    const SetdescItem *it = item_by_key(l, "menu_language");
    CHECK(it && it->type == SETDESC_ENUM && it->def == 0 && it->choice_count == 9);
    if (!it) return;
    char t[32];
    CHECK(l->get_text(l->ctx, it->id, t, sizeof t) > 0 && !strcmp(t, "auto"));
    CHECK(l->set_text(l->ctx, it->id, "de", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(l->get_text(l->ctx, it->id, t, sizeof t) > 0 && !strcmp(t, "de"));
    CHECK(!strcmp(gfxhost__i18n_lang(), "de"));   // (the de table ships since step 9: a set language applies)
    CHECK(l->set_text(l->ctx, it->id, "klingon", SETDESC_ORIGIN_INI) != SETDESC_PENDING);
    CHECK(l->get_text(l->ctx, it->id, t, sizeof t) > 0 && !strcmp(t, "de"));   // (a bad text changes nothing)
    CHECK(l->set(l->ctx, it->id, 1, SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(l->get_text(l->ctx, it->id, t, sizeof t) > 0 && !strcmp(t, "en") && !strcmp(gfxhost__i18n_lang(), "en"));
    CHECK(l->set_text(l->ctx, it->id, "auto", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(!strcmp(gfxhost__i18n_lang(), "en"));
    CHECK(!strcmp(gfxhost__i18n_detect(), "en"));   // (no NXGLUE_DEBUG_FACT=os_locale handed in)
    // Auto follows the OS locale the port side hands in as a setting (the core reads no environment, F5.4)
    host_reset();
    fake_env[0][0] = "NXGLUE_DEBUG_FACT:os_locale", fake_env[0][1] = "pl_PL.UTF-8";
    gfxhost__sv_test_reset();   // (sv_init reads the settings: again, with the locale handed in)
    CHECK(!strcmp(gfxhost__i18n_detect(), "pl"));
    gfxhost__i18n_set_os_locale(NULL);
}

// HUD corner: the library default is top-left; order env > the player's choice (ini, menu) > the port's default
static void t_hud_corner(void) {
    host_reset();
    gfxhost__hud_corner = -1;
    const SetdescList *l = inst_list();
    uint32_t hc = item_by_key(l, "hud_corner")->id;
    int32_t v = -1;
    char t[32];
    SetdescState s = {.size = sizeof s};
    CHECK(l->get(l->ctx, hc, &v) == SETDESC_OK && v == 0 && l->get_text(l->ctx, hc, t, sizeof t) > 0 && !strcmp(t, "top-left"));   // library default
    CHECK(l->set_text(l->ctx, hc, "top-right", SETDESC_ORIGIN_PORT) == SETDESC_PENDING && gfxhost__hud_corner == 1);                // port default
    CHECK(l->state(l->ctx, hc, &s) == SETDESC_OK && s.locked == 0);
    CHECK(l->set_text(l->ctx, hc, "bottom-left", SETDESC_ORIGIN_INI) == SETDESC_PENDING && gfxhost__hud_corner == 2);               // ini over port
    CHECK(l->set(l->ctx, hc, 3, SETDESC_ORIGIN_MENU) == SETDESC_PENDING && gfxhost__hud_corner == 3);                              // menu
    CHECK(l->set_text(l->ctx, hc, "middle", SETDESC_ORIGIN_INI) == SETDESC_E_RANGE && gfxhost__hud_corner == 3);                   // not a value
    CHECK(l->get_text(l->ctx, hc, t, sizeof t) > 0 && !strcmp(t, "bottom-right"));
    // the environment wins over all of them, and locks the item
    host_reset();
    gfxhost__hud_corner = -1;
    fake_env[0][0] = "NXGLUE_HUD_CORNER", fake_env[0][1] = "bottom-left";
    gfxhost__sv_test_reset();
    l = inst_list();
    hc = item_by_key(l, "hud_corner")->id;
    CHECK(l->get(l->ctx, hc, &v) == SETDESC_OK && v == 2);
    CHECK(l->state(l->ctx, hc, &s) == SETDESC_OK && s.locked == 1 && s.origin == SETDESC_ORIGIN_ENV);
    CHECK(l->set_text(l->ctx, hc, "top-right", SETDESC_ORIGIN_PORT) == SETDESC_E_LOCKED);
    CHECK(l->set_text(l->ctx, hc, "top-right", SETDESC_ORIGIN_INI) == SETDESC_E_LOCKED);
    CHECK(l->set(l->ctx, hc, 1, SETDESC_ORIGIN_MENU) == SETDESC_E_LOCKED);
    CHECK(l->get(l->ctx, hc, &v) == SETDESC_OK && v == 2);
    // a value that is not a corner in the environment: the default, not locked
    host_reset();
    fake_env[0][0] = "NXGLUE_HUD_CORNER", fake_env[0][1] = "centre";
    gfxhost__sv_test_reset();
    l = inst_list();
    hc = item_by_key(l, "hud_corner")->id;
    CHECK(l->get(l->ctx, hc, &v) == SETDESC_OK && v == 0 && l->state(l->ctx, hc, &s) == SETDESC_OK && s.locked == 0);
    host_reset();
    gfxhost__hud_corner = -1;
}

static void t_options_owned(void) {
    host_reset();
    port_opt[GFXHOST_OPT_RES_MODE] = 3, port_opt[GFXHOST_OPT_UPSCALER] = 0, port_opt[GFXHOST_OPT_ANTIALIAS] = 1;
    // a v0.2.1 port (no lists): its option() values
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == 3 && gfxhost__option(GFXHOST_OPT_ANTIALIAS) == 1);
    CHECK(gfxhost__option(GFXHOST_OPT_SCREEN_FILTER) == 0);
    const SetdescList *l = inst_list();   // the port fetched the lists: the library's values from now on (defaults)
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_CONSOLE && gfxhost__option(GFXHOST_OPT_UPSCALER) == 2 &&
          gfxhost__option(GFXHOST_OPT_ANTIALIAS) == 0);   // (Auto = Console before any device facts)
    uint32_t rid = item_by_key(l, "resolution")->id;
    char rt[32];
    CHECK(l->get_text(l->ctx, rid, rt, sizeof rt) > 0 && !strcmp(rt, "auto"));      // (the default: the writer stores auto)
    CHECK(l->set_text(l->ctx, rid, "75%", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_Q75);
    // the v0.2.x forms from the ini are migrated once (CONTRACTS §1.29): 6x = 6480 lines -> 4320p
    CHECK(l->set_text(l->ctx, rid, "6x", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_LINES_BASE + 4320);
    // match (the v0.2.x default, written by every save): auto, Console until a discrete GPU is made
    CHECK(l->set_text(l->ctx, rid, "match", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_CONSOLE);
    CHECK(l->get_text(l->ctx, rid, rt, sizeof rt) > 0 && !strcmp(rt, "auto"));      // (what the next save writes)
    gfxhost__sv_device_facts(true);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == 0);   // (Match display on a discrete GPU)
    CHECK(l->get_text(l->ctx, rid, rt, sizeof rt) > 0 && !strcmp(rt, "auto"));      // (still auto: the device decides)
    gfxhost__sv_device_facts(false);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_CONSOLE);
    // a port default match is migrated the same way; auto read back from the ini stays auto
    CHECK(l->set_text(l->ctx, rid, "720p", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(l->set_text(l->ctx, rid, "match", SETDESC_ORIGIN_PORT) == SETDESC_PENDING);
    CHECK(l->get_text(l->ctx, rid, rt, sizeof rt) > 0 && !strcmp(rt, "auto"));
    CHECK(l->set_text(l->ctx, rid, "auto", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_CONSOLE);
    gfxhost__sv_device_facts(true);
    // the new forms are stored as they are and stay through device facts; env match = Match display (bench scripts)
    CHECK(l->set_text(l->ctx, rid, "console", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    gfxhost__sv_device_facts(true);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_CONSOLE);
    CHECK(l->set_text(l->ctx, rid, "1440p", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_LINES_BASE + 1440);
    CHECK(l->set_text(l->ctx, rid, "match", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);   // (not ini: the alias, Match display)
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == 0);
    // 1x read before the device was known: 1080p, 720p once the device is integrated (the v0.2.x picture there)
    gfxhost__sv_test_reset();
    l = inst_list();
    CHECK(l->set_text(l->ctx, rid, "1x", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_LINES_BASE + 1080);
    gfxhost__sv_device_facts(false);
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_LINES_BASE + 720);
    CHECK(l->set_text(l->ctx, item_by_key(l, "upscaler")->id, "metalfx", SETDESC_ORIGIN_INI) == SETDESC_PENDING);  // (another OS's)
    CHECK(gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_FSR1);
    // (gsr1-dither 12-01) GSR 1 as the third Upscaler value; the Dithering row off (default) / on / deband, live
    CHECK(l->set_text(l->ctx, item_by_key(l, "upscaler")->id, "gsr1", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_GSR1);
    CHECK(l->set_text(l->ctx, item_by_key(l, "upscaler")->id, "fsr1", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(gfxhost__sv_dither() == 0);
    CHECK(l->set_text(l->ctx, item_by_key(l, "dither")->id, "deband", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(gfxhost__sv_dither() == 2);
    CHECK(l->set_text(l->ctx, item_by_key(l, "dither")->id, "grain", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);   // (deband-opt 12-04)
    CHECK(gfxhost__sv_dither() == 3);
    CHECK(l->set_text(l->ctx, item_by_key(l, "dither")->id, "on", SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(gfxhost__sv_dither() == 1);
    CHECK(l->set_text(l->ctx, item_by_key(l, "antialias")->id, "smaa", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__option(GFXHOST_OPT_ANTIALIAS) == GFXHOST_AA_SMAA);
    // no lists, but NXGLUE_RESOLUTION set: the environment wins over the port's option(), locked
    host_reset();
    fake_env[0][0] = "NXGLUE_RESOLUTION", fake_env[0][1] = "dynamic";
    gfxhost__sv_test_reset();
    port_opt[GFXHOST_OPT_RES_MODE] = 2;
    // (the v0.2.x Dynamic: Auto - Console before a discrete GPU is known - with Adaptive performance's scale lever)
    CHECK(gfxhost__option(GFXHOST_OPT_RES_MODE) == GFXHOST_RES_CONSOLE && gfxhost__option(GFXHOST_OPT_UPSCALER) == 0);
    CHECK(gfxhost__sv_res_was_dynamic() == 1);
}

static void t_env_lock(void) {
    host_reset();
    fake_env[0][0] = "NXGLUE_PRESENT", fake_env[0][1] = "mailbox";
    gfxhost__sv_test_reset();
    const SetdescList *l = inst_list();
    uint32_t pm = item_by_key(l, "present_mode")->id;
    SetdescState s = {.size = sizeof s};
    int32_t v = -1;
    CHECK(l->get(l->ctx, pm, &v) == SETDESC_OK && v == GFXHOST_VSYNC_FAST);
    CHECK(l->state(l->ctx, pm, &s) == SETDESC_OK && s.locked == 1 && s.origin == SETDESC_ORIGIN_ENV);
    CHECK(l->set(l->ctx, pm, GFXHOST_VSYNC_ON, SETDESC_ORIGIN_MENU) == SETDESC_E_LOCKED);
    CHECK(l->set_text(l->ctx, pm, "fifo", SETDESC_ORIGIN_INI) == SETDESC_E_LOCKED);
    CHECK(l->get(l->ctx, pm, &v) == SETDESC_OK && v == GFXHOST_VSYNC_FAST);
    CHECK(l->set_text(l->ctx, pm, "mailbox", SETDESC_ORIGIN_ENV) == SETDESC_PENDING);   // (the aggregator's own resolution)
    fake_env[0][0] = "NXGLUE_FPS_TARGET", fake_env[0][1] = "bogus";   // (not a value: the default, one log line, not locked)
    gfxhost__sv_test_reset();
    CHECK(l->state(l->ctx, item_by_key(l, "fps_target")->id, &s) == SETDESC_OK && s.locked == 0);
    host_reset();
}

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
// the fixed rates of fps_target cap the presents where the library does not pace (not declared, or a native-only
// class); auto: no cap (S2L F1c: the Frame rate cap row merged into fps_target)
static void t_fps_cap(void) {
    host_reset();
    gfxhost__sv_test_reset();
    const SetdescList *l = inst_list();
    uint32_t id = item_by_key(l, "fps_target")->id;
    uint64_t t0 = mono_ns();
    for (int i = 0; i < 5; i++) gfxhost__fps_cap_wait();   // auto: no wait
    CHECK(mono_ns() - t0 < 5000000ull);
    CHECK(l->set_text(l->ctx, id, "120", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__sv_fps_cap() == 120);
    gfxhost__fps_cap_wait();
    t0 = mono_ns();
    for (int i = 0; i < 6; i++) gfxhost__fps_cap_wait();   // 6 periods of 8.3 ms
    uint64_t d = mono_ns() - t0;
    CHECK(d >= 45000000ull && d < 250000000ull);
    CHECK(l->set(l->ctx, id, 50, SETDESC_ORIGIN_MENU) == SETDESC_E_RANGE);
    l->set(l->ctx, id, GFXHOST_FPS_AUTO, SETDESC_ORIGIN_MENU);
    CHECK(gfxhost__sv_fps_cap() == 0);
}

// one frame-rate row (S2L F1c): fps_target always shows. Where the library paces (a time-based class) its fixed rates
// are the pacer's and the present cap does not wait; not declared or a native-only class: they cap the presents, and
// native / unlocked are not offered (no pacer).
static void t_fps_merge(void) {
    host_reset();
    gfxhost__sv_test_reset();
    const SetdescList *l = inst_list();
    uint32_t ft = item_by_key(l, "fps_target")->id;
    SetdescState s = {.size = sizeof s};
    CHECK(item_by_key(l, "fps_cap") == NULL);
    CHECK(l->state(l->ctx, ft, &s) == SETDESC_OK && s.available == 1);
    CHECK(gfxhost__fr_offered(GFXHOST_FPS_AUTO) && !gfxhost__fr_offered(GFXHOST_FPS_NATIVE) && !gfxhost__fr_offered(GFXHOST_FPS_UNLOCKED));
    CHECK(l->set_text(l->ctx, ft, "45", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__sv_fps_cap() == 45 && gfxhost__sv_fps_target() == 45);
    GfxhostFrameRate d = {sizeof d, GFXHOST_TIMING_TIME, GFXHOST_FR_LIBRARY_PACES, 0};
    gfxhost__fr_declare(&d);
    CHECK(l->state(l->ctx, ft, &s) == SETDESC_OK && s.available == 1);
    CHECK(gfxhost__fr_offered(GFXHOST_FPS_NATIVE) && gfxhost__fr_offered(GFXHOST_FPS_UNLOCKED));
    CHECK(gfxhost__sv_fps_cap() == 0 && gfxhost__sv_fps_target() == 45);   // (the pacer's rate: no present cap)
    uint64_t t0 = mono_ns();
    for (int i = 0; i < 4; i++) gfxhost__fps_cap_wait();
    CHECK(mono_ns() - t0 < 5000000ull);
    d.timing_class = GFXHOST_TIMING_FIXED;   // (native only: the fixed rate caps the presents)
    gfxhost__fr_declare(&d);
    CHECK(gfxhost__sv_fps_cap() == 45);
    gfxhost__fr_reset();
    host_reset();
    gfxhost__sv_test_reset();
}

static void t_render_skip_ratio(void) {   // n = floor(60 / cap), never below the cap; a cap above 30 skips nothing
    static const struct { int cap, n; } t[] = { {0, 0}, {-1, 0}, {15, 4}, {20, 3}, {30, 2}, {40, 0}, {45, 0}, {60, 0}, {120, 0}, {12, 4}, {10, 4}, {31, 0} };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) CHECK(gfxhost__render_skip_ratio(t[i].cap) == t[i].n);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*fn)(void); } cases[] = {
        {"t_video_conforms", t_video_conforms}, {"t_video_threads", t_video_threads}, {"t_gpu_by_name", t_gpu_by_name},
        {"t_present_and_hud_live", t_present_and_hud_live}, {"t_hud_corner", t_hud_corner}, {"t_language", t_language}, {"t_options_owned", t_options_owned}, {"t_env_lock", t_env_lock},
        {"t_fps_cap", t_fps_cap}, {"t_fps_merge", t_fps_merge}, {"t_render_skip_ratio", t_render_skip_ratio}, {"t_quality_ultra", t_quality_ultra},
        {"t_stereo_build", t_stereo_build}};
    int ran = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (argc > 1 && strcmp(argv[1], cases[i].name)) continue;
        int before = fails;
        cases[i].fn();
        printf("%s %s\n", fails == before ? "ok  " : "FAIL", cases[i].name);
        ran++;
    }
    if (!ran) { fprintf(stderr, "t_core_settings: no case %s\n", argc > 1 ? argv[1] : "?"); return 1; }
    if (fails) { fprintf(stderr, "t_core_settings: %d failed\n", fails); return 1; }
    printf("PASS t_core_settings (%d cases, 3D output build %d)\n", ran, GFXHOST_STEREO_BUILD);
    return 0;
}
