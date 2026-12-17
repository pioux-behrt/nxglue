// core/port: what the default entry hands core/rt for every port (shape entry-defaults d + e), split from defaults.c so
// it is tested without a window (tests/t_port_rt_defaults.c):
//  - mods (d): the library mods list opted in at settings init (nxrt_bridge_mods_init: the port's env_prefix, the
//    state file mods-state.ini beside the player's settings ini), so the default menu shows the Mods page; and the mod
//    runtime (nxmod_init with gfx-host's toasts and HUD layer 7, then nxmod_frame) from the default host table's
//    frame_end (nxglue_port_mods_frame). Was a port's own mods init and mod runtime unit.
//  - movie input (e): the core/rt bridge's NxrtMovieInput, which binders/nxglue_rt_movie.h answers the movie player with
//    when the port defines no NXRT_MOVIE_BUTTONS / _PRESS_PLUS / _AUDIO: player 1's buttons from the entry's input-host
//    instance in guest HID bit order (the Switch layout's control index), a Plus press = input-host inject (10 frames),
//    and sys-host's [audio] movie_audio row. Was each port's movie_lib.c input_buttons_now + nxrt_hid_press_plus.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "gfxhost_hud.h"
#include "gfxhost_toast.h"
#include "inputhost.h"
#include "switch_layout.h"        // the control index = nn::hid's button bit
#include "syshost.h"              // syshost_menu_get ([audio] movie_audio)
#include "nxglue_rt.h"
#include "nxglue_rt_bridge.h"     // nxrt_bridge_mods_init, nxrt_bridge_mods, NxrtMovieInput
#include "nxmod.h"
#include "port_int.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define NXGLUE_PORT_MOD_HUD_LAYER 7u   // the HUD layer reserved for mods (core/rt CONTRACTS 12)

// ---- mods (d)
void nxglue_port__mods_optin(const NxgluePort *p, const char *ini_path) {
    char dir[1100] = "";
    const char *sl = ini_path ? strrchr(ini_path, '/') : NULL;
    if (sl) snprintf(dir, sizeof dir, "%.*s", (int)(sl - ini_path), ini_path);
    NxrtModsConfig mc = {.size = sizeof mc, .settings_prefix = p->names.env_prefix, .state_dir = dir[0] ? dir : NULL};
    if (nxrt_bridge_mods_init(&mc) != NXRT_OK) LOG("[mods] the library mods list refused its values\n");
}

static int mod_toast(void *ctx, const char *key, const char *text, uint32_t ms) {
    (void)ctx;
    HostNotice n = {.size = sizeof n, .severity = HOSTNOTICE_INFO, .duration_ms = ms, .key = key, .text = text};
    return gfxhost_toast_post(nxglue_port_gfxhost(), &n) == HOSTNOTICE_OK ? 0 : 1;   // (inst NULL: the process queue)
}
static int mod_hud_text(void *ctx, uint32_t line, const char *text, uint32_t anchor) {
    (void)ctx;
    struct GfxhostInstance *g = nxglue_port_gfxhost();
    return g && gfxhost_hud_text(g, NXGLUE_PORT_MOD_HUD_LAYER, line, text, anchor) == 0 ? 0 : -1;
}
static void mod_log(void *ctx, const char *line) { (void)ctx; LOG("%s\n", line); }
static int g_mods_state;   // 0 not yet, 1 on, -1 failed (the presenter's thread only)
void nxglue_port_mods_frame(void) {
    if (g_mods_state == 0) {   // the first frame: the modules are loaded (nxrt_load ran before it); later boots keep it
        static const NxmodHost host = {.size = sizeof host, .abi = NXMOD_API, .toast = mod_toast, .hud_text = mod_hud_text,
                                       .log = mod_log};
        NxmodConfig c = {.size = sizeof c, .abi = NXMOD_API, .host = &host, .mods = nxrt_bridge_mods()};
        int r = nxmod_init(&c);
        g_mods_state = r == NXMOD_OK ? 1 : -1;
        if (r != NXMOD_OK) LOG("[mods] nxmod_init failed (%d): mods run without watches\n", r);
    }
    if (g_mods_state == 1) nxmod_frame();
}
void nxglue_port__mods_reset_for_tests(void) { g_mods_state = 0; }

// ---- movie input (e)
static uint64_t mv_buttons(void *ctx) {
    InputhostInstance *ih = ctx;
    InputhostPlayerState st = {.size = sizeof st};
    if (!ih || inputhost_player_state(ih, 0, &st) != INPUTHOST_OK) return 0;
    uint64_t b = 0;
    for (uint32_t i = 0; i < inputhost_switch_layout.count && i < 64; i++)
        if (inputhost_switch_controls[i].kind == INPUTHOST_CTL_BUTTON && (st.buttons & inputhost_switch_controls[i].bit))
            b |= 1ull << i;
    return b;
}
static void mv_plus(void *ctx) {
    InputhostInstance *ih = ctx;
    if (ih) (void)inputhost_inject(ih, 0, INPUTHOST_BTN_START, 10);   // (held ~10 frames: games poll several times a frame)
}
static int mv_audio(void *ctx) {
    (void)ctx;
    struct SyshostInstance *sh = nxglue_port_hos();
    int32_t v = 1;
    return sh && syshost_menu_get(sh, "movie_audio", &v, NULL, 0, NULL) == SYSHOST_OK ? v != 0 : 1;
}
void nxglue_port__movie_input_register(InputhostInstance *ih) {
    NxrtMovieInput in = {.size = sizeof in, .ctx = ih, .buttons = mv_buttons, .press_plus = mv_plus, .movie_audio = mv_audio};
    if (nxrt_bridge_movie_input_set(&in) != NXRT_OK) LOG("[movie] the player input was refused\n");
}
