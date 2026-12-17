// G0: what the default entry hands core/rt (src/defaults_rt.c, shape entry-defaults d + e), against core/rt's real
// mods list (bridge/mods.c) and movie input (bridge/movie_input.c) over fakes of sys-host's scan, nxmod, gfx-host's
// toast / HUD and input-host:
//  - mods: no Mods page until the default settings opt in; then the page, with the port's prefix, the folder
//    <data root>/mods and mods-state.ini beside the settings ini; nxmod_init once at the first frame_end call (toasts to
//    gfx-host, HUD lines on layer 7, the bridge's list), nxmod_frame at every call; a failed init runs no frames
//  - movie input: player 1's buttons in guest HID bit order (A bit 0, B 1, Plus 10; stick directions never), Plus
//    pressed through input-host inject for 10 frames, the Movie audio row from sys-host (on without an instance)
// SPDX-License-Identifier: MIT
#include "tp.h"
#include "gfxhost_hud.h"
#include "gfxhost_toast.h"
#include "inputhost.h"
#include "syshost.h"
#include "syshost_mods.h"
#include "syshost_paths.h"
#include "nxglue_rt_bridge.h"
#include "nxmod.h"

// ---- fakes: sys-host (paths, mods scan, Mods page, menu value), the hos bridge's prefix
static int f_scans, f_list_obj, f_page_obj;
static char f_dir[1100], f_state[1100], f_prefix[64];
const char *syshost_paths_data_root(void) { return "/data/root"; }
const char *nxrt_bridge__settings_prefix(void) { return "BRIDGE"; }
SyshostMods *syshost_mods_scan(const SyshostModsScan *s, char *why, size_t why_size) {
    (void)why, (void)why_size;
    f_scans++;
    snprintf(f_dir, sizeof f_dir, "%s", s->dir ? s->dir : "");
    snprintf(f_state, sizeof f_state, "%s", s->state_file ? s->state_file : "");
    snprintf(f_prefix, sizeof f_prefix, "%s", s->prefix ? s->prefix : "(null)");
    return (SyshostMods *)&f_list_obj;
}
void syshost_mods_describe(const SyshostMods *m, char *buf, size_t n) { (void)m; snprintf(buf, n, "0 mods"); }
uint32_t syshost_mods_count(const SyshostMods *m) { (void)m; return 0; }
int syshost_mods_get(const SyshostMods *m, uint32_t i, SyshostMod *out) { (void)m, (void)i, (void)out; return -1; }
const char *syshost_mods_status_name(uint32_t status) { (void)status; return "?"; }
int syshost_mods_layers(const SyshostMods *m, const SyshostRomfsLayer **layers, uint32_t *n) {
    (void)m;
    *layers = NULL, *n = 0;
    return 0;
}
const struct SetdescList *syshost_mods_settings(SyshostMods *m, const char *folder) {
    (void)m, (void)folder;
    return (const struct SetdescList *)&f_page_obj;
}
static int f_hos_obj, f_movie_audio = 1, f_menu_gets;
static struct SyshostInstance *f_hos;
struct SyshostInstance *nxglue_port_hos(void) { return f_hos; }
int syshost_menu_get(SyshostInstance *inst, const char *name, int32_t *v, char *text, uint32_t n, uint32_t *origin) {
    (void)text, (void)n, (void)origin;
    f_menu_gets++;
    if (inst != (SyshostInstance *)&f_hos_obj || strcmp(name, "movie_audio")) return SYSHOST_E_NOT_FOUND;
    *v = f_movie_audio;
    return SYSHOST_OK;
}
// ---- nxmod and gfx-host
static int f_mod_inits, f_mod_frames, f_mod_init_rc;
static NxmodConfig f_mod_cfg;
static NxmodHost f_mod_host;
int nxmod_init(const NxmodConfig *cfg) {
    f_mod_inits++;
    f_mod_cfg = *cfg;
    if (cfg->host) f_mod_host = *cfg->host;
    return f_mod_init_rc;
}
void nxmod_frame(void) { f_mod_frames++; }
static int f_gfx_obj, f_toasts, f_hud_layer = -1;
static char f_toast_key[64];
struct GfxhostInstance *nxglue_port_gfxhost(void) { return (struct GfxhostInstance *)&f_gfx_obj; }
uint32_t gfxhost_toast_post(struct GfxhostInstance *inst, const HostNotice *n) {
    f_toasts++;
    CHECK(inst == (struct GfxhostInstance *)&f_gfx_obj);
    snprintf(f_toast_key, sizeof f_toast_key, "%s", n->key ? n->key : "");
    return HOSTNOTICE_OK;
}
uint32_t gfxhost_hud_text(struct GfxhostInstance *inst, uint32_t layer, uint32_t line, const char *text, uint32_t anchor) {
    (void)inst, (void)line, (void)text, (void)anchor;
    f_hud_layer = (int)layer;
    return 0;
}
// ---- input-host
static int f_ih_obj, f_injects, f_inject_player = -1, f_inject_frames;
static uint32_t f_ih_buttons, f_inject_buttons;
InputhostErr inputhost_player_state(InputhostInstance *ih, int player, InputhostPlayerState *out) {
    if (ih != (InputhostInstance *)&f_ih_obj || player != 0) return INPUTHOST_E_INVALID;
    memset(out, 0, sizeof *out);
    out->size = sizeof *out, out->connected = 1, out->buttons = f_ih_buttons;
    return INPUTHOST_OK;
}
InputhostErr inputhost_inject(InputhostInstance *ih, int player, uint32_t buttons, int frames) {
    CHECK(ih == (InputhostInstance *)&f_ih_obj);
    f_injects++, f_inject_player = player, f_inject_buttons = buttons, f_inject_frames = frames;
    return INPUTHOST_OK;
}

static void t_mods_page_after_optin(void) {
    NxgluePort p = tp_port();
    CHECK(nxrt_bridge_mods_page() == NULL);   // (not opted in: no scan, no page)
    CHECK(f_scans == 0);
    nxglue_port__mods_optin(&p, "/cfg/dir/tport.ini");
    CHECK(nxrt_bridge_mods_page() == (const struct SetdescList *)&f_page_obj);
    CHECK(f_scans == 1);
    CHECK_STR(f_prefix, "TPORT");
    CHECK_STR(f_dir, "/data/root/mods");
    CHECK_STR(f_state, "/cfg/dir/mods-state.ini");
}
static void t_nxmod_at_frame_end(void) {
    NxgluePort p = tp_port();
    nxglue_port__mods_optin(&p, "/cfg/dir/tport.ini");   // (each case runs in its own process)
    nxglue_port__mods_reset_for_tests();
    f_mod_inits = f_mod_frames = 0, f_mod_init_rc = NXMOD_OK;
    for (int i = 0; i < 3; i++) nxglue_port_mods_frame();
    CHECK(f_mod_inits == 1);
    CHECK(f_mod_frames == 3);
    CHECK(f_mod_cfg.abi == NXMOD_API && f_mod_cfg.mods == nxrt_bridge_mods() && f_mod_cfg.mods != NULL);
    CHECK(f_mod_host.toast && f_mod_host.hud_text && f_mod_host.log);
    CHECK(f_mod_host.toast(f_mod_host.ctx, "mod.x", "hello", 0) == 0);
    CHECK(f_toasts == 1);
    CHECK_STR(f_toast_key, "mod.x");
    CHECK(f_mod_host.hud_text(f_mod_host.ctx, 0, "line", 0) == 0);
    CHECK(f_hud_layer == 7);
}
static void t_nxmod_init_fails(void) {
    nxglue_port__mods_reset_for_tests();
    f_mod_inits = f_mod_frames = 0, f_mod_init_rc = NXMOD_E_STATE;
    for (int i = 0; i < 3; i++) nxglue_port_mods_frame();
    CHECK(f_mod_inits == 1);   // (tried once)
    CHECK(f_mod_frames == 0);
}
static void t_movie_input(void) {
    CHECK(nxrt_bridge_movie_input() == NULL);
    nxglue_port__movie_input_register((InputhostInstance *)&f_ih_obj);
    const NxrtMovieInput *in = nxrt_bridge_movie_input();
    CHECK(in && in->buttons && in->press_plus && in->movie_audio);
    if (!in) return;
    f_ih_buttons = INPUTHOST_BTN_EAST | INPUTHOST_BTN_START;   // A + Plus
    CHECK(in->buttons(in->ctx) == ((1ull << 0) | (1ull << 10)));
    f_ih_buttons = INPUTHOST_BTN_SOUTH | INPUTHOST_BTN_DPAD_DOWN;   // B + Down (bit 15)
    CHECK(in->buttons(in->ctx) == ((1ull << 1) | (1ull << 15)));
    f_ih_buttons = 0;
    CHECK(in->buttons(in->ctx) == 0);
    in->press_plus(in->ctx);
    CHECK(f_injects == 1 && f_inject_player == 0 && f_inject_buttons == INPUTHOST_BTN_START && f_inject_frames == 10);
    f_hos = NULL;
    CHECK(in->movie_audio(in->ctx) == 1);   // (no sys-host instance: on)
    f_hos = (struct SyshostInstance *)&f_hos_obj;
    f_movie_audio = 0;
    CHECK(in->movie_audio(in->ctx) == 0);
    f_movie_audio = 1;
    CHECK(in->movie_audio(in->ctx) == 1);
    CHECK(f_menu_gets == 2);
}
static void t_movie_input_no_instance(void) {
    nxglue_port__movie_input_register(NULL);
    const NxrtMovieInput *in = nxrt_bridge_movie_input();
    CHECK(in != NULL);
    if (!in) return;
    int before = f_injects;
    CHECK(in->buttons(in->ctx) == 0);
    in->press_plus(in->ctx);
    CHECK(f_injects == before);
}

static const th_case cases[] = {
    TH_CASE(t_mods_page_after_optin, "shape entry-defaults d (Mods page)"),
    TH_CASE(t_nxmod_at_frame_end, "shape entry-defaults d (mod runtime)"),
    TH_CASE(t_nxmod_init_fails, "shape entry-defaults d (mod runtime)"),
    TH_CASE(t_movie_input, "shape entry-defaults e"),
    TH_CASE(t_movie_input_no_instance, "shape entry-defaults e"),
};
TH_MAIN(cases)
