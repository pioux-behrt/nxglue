// src/core/settings.c: the settings table (src/settings/settings.tsv lists the same rows; make settings-check),
// values with their origin (CONTRACTS 1.6), the environment, ini keys (inputhost_config_kv / _save) and bindings.
// The v0.2.1 ini keys keep their names, bounds and parsing (design 6; pinned by the c03/c04 goldens).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "nxglue_debug.h"
#define NXGLUE_PROFILE_IMPL
#include "nxglue_profile.h"   // the port profile, nxglue.profile section [input] (framework CONTRACTS 3.1)

static const char *const k_bool[] = {"0", "1"};
static const char *const k_curve[] = {"linear", "boost", "strong", "custom"};
static const char *const k_psrc[] = {"auto", "gyro", "stick", "off", "touchpad", "gyro_stick"};   // (new values last: the old indices stay)
static const char *const k_ptpad[] = {"right", "left"};
static const char *const k_pstick[] = {"right", "left", "none"};
static const char *const k_players[] = {"single", "auto", "fixed", "multi"};
static const char *const k_reclaim[] = {"if_idle", "always", "never"};
static const char *const k_prows[] = {"auto", "on", "off"};
static const char *const k_adpad[] = {"auto", "on", "off"};
static const char *const k_mtilt[] = {"none", "left", "right"};
static const char *const k_stylus[] = {"off", "right_stick", "left_stick", "gyro", "touchpad"};
// none, then the host pad controls in INPUTHOST_PADH_ order (inputhost_pad_name's words)
static const char *const k_stbtn[] = {
    "none", "south", "east", "west", "north", "back", "guide", "start", "lstick", "rstick", "lshoulder", "rshoulder",
    "dpad_up", "dpad_down", "dpad_left", "dpad_right", "misc1", "rpaddle1", "lpaddle1", "rpaddle2", "lpaddle2",
    "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6", "ltrigger", "rtrigger",
};

#define R(n, al, ty, aud, live, envo, mn, mx, def, ch, nch, d) \
    {sizeof(InputhostSettingInfo), n, al, ty, aud, live, envo, mn, mx, def, ch, nch, d}
#define P INPUTHOST_AUD_PLAYER
#define A INPUTHOST_AUD_ADVANCED
#define G INPUTHOST_AUD_DEBUG
static const InputhostSettingInfo k_rows[S_COUNT] = {
    R("vibration", NULL, INPUTHOST_SET_BOOL, P, 1, 0, 0, 1, "1", k_bool, 2, "Controller vibration on / off"),
    R("vibration_strength", NULL, INPUTHOST_SET_INT, P, 1, 0, 0, 200, "100", NULL, 0, "Vibration gain, percent (step 10)"),
    R("vibration_curve", NULL, INPUTHOST_SET_CHOICE, P, 1, 0, 0, 0, "boost", k_curve, 4,
      "linear (w 0), boost (w 0.5 p 0.4), strong (w 1 p 0.4), custom (vibration_curve_exp, vibration_curve_mix)"),
    R("vibration_curve_exp", NULL, INPUTHOST_SET_FLOAT, A, 1, 0, 0.2, 1.0, "0.4", NULL, 0, "Custom curve exponent p"),
    R("vibration_curve_mix", NULL, INPUTHOST_SET_INT, A, 1, 0, 0, 100, "50", NULL, 0, "Custom curve mix w, percent"),
    R("vibration_floor", NULL, INPUTHOST_SET_FLOAT, A, 1, 0, 0, 0.5, "0.015", NULL, 0, "Amplitudes below this are 0"),
    R("stick_deadzone", NULL, INPUTHOST_SET_INT, P, 1, 0, 0, 40, "10", NULL, 0,
      "Percent of a stick's travel that counts as rest (radial, the rest rescaled)"),
    R("trigger_threshold", NULL, INPUTHOST_SET_INT, A, 1, 0, 0, 32766, "16000", NULL, 0,
      "An analog trigger above this counts as pressed"),
    R("axis_dpad", NULL, INPUTHOST_SET_CHOICE, A, 1, 0, 0, 0, "auto", k_adpad, 3,
      "Pads whose D-pad is the left stick axes: auto (the back end says so, or the axes only ever sit at rest or at the end), on, off"),
    R("pointer_source", NULL, INPUTHOST_SET_CHOICE, P, 1, 0, 0, 0, "auto", k_psrc, 6,
      "What turns the controller for a gyro pointer: auto (the pad's touchpad if it has one, else its gyro, else a stick), "
      "gyro, stick, off, touchpad, gyro_stick (the pad's gyro and pointer_stick together, for aiming)"),
    R("pointer_stick", NULL, INPUTHOST_SET_CHOICE, P, 1, 0, 0, 0, "none", k_pstick, 3, "The stick that moves the pointer"),
    R("pointer_modifier", NULL, INPUTHOST_SET_CONTROL, P, 1, 0, 0, 0, "zl", NULL, 0,
      "A control (layout ini name, none): while held the right stick moves the pointer, the game does not see it"),
    R("pointer_recenter", NULL, INPUTHOST_SET_CONTROL, P, 1, 0, 0, 0, "none", NULL, 0,
      "A control that becomes the right stick press (the game's own recentre)"),
    R("pointer_speed", NULL, INPUTHOST_SET_FLOAT, P, 1, 0, 0.05, 5, "1", NULL, 0,
      "Pointer speed: stick 1 = 0.30 turns/s at full tilt, touchpad 1 = 0.15 turns per pad width"),
    R("pointer_accel", NULL, INPUTHOST_SET_FLOAT, P, 1, 0, 0, 4, "1", NULL, 0, "Pointer roll-on ramp, 0 none"),
    R("pointer_hide", NULL, INPUTHOST_SET_FLOAT, A, 1, 0, 0, 60, "0", NULL, 0, "Seconds without pointer input before it hides"),
    R("pointer_touchpad", NULL, INPUTHOST_SET_CHOICE, A, 1, 0, 0, 0, "right", k_ptpad, 2,
      "The touchpad that moves the pointer on a pad with two (Steam Deck); a pad with one uses it"),
    R("pointer_touchpad_click", NULL, INPUTHOST_SET_CONTROL, A, 1, 0, 0, 0, "none", NULL, 0,
      "A control (layout ini name, none) the touchpad click presses while the touchpad is the pointer"),
    R("players", NULL, INPUTHOST_SET_CHOICE, P, 0, 0, 0, 0, "single", k_players, 4,
      "single: every pad drives player 1, the last used owns output; multi: one pad per player, player 1 follows the controller in use; auto, fixed: M3"),
    R("assign_reclaim", NULL, INPUTHOST_SET_CHOICE, A, 1, 0, 0, 0, "if_idle", k_reclaim, 3, "A returning pad reclaims its slot (M3)"),
    R("reclaim_idle_s", NULL, INPUTHOST_SET_INT, A, 1, 0, 0, 600, "5", NULL, 0, "Idle seconds before a slot can be reclaimed (M3)"),
    R("player_leds", NULL, INPUTHOST_SET_BOOL, P, 1, 0, 0, 1, "1", k_bool, 2, "Pad player indicators follow the slot"),
    R("keyboard_player", NULL, INPUTHOST_SET_INT, A, 1, 0, 1, 8, "1", NULL, 0, "The player the keyboard drives (M3)"),
    R("pointer_rows", NULL, INPUTHOST_SET_CHOICE, A, 0, 0, 0, 0, "auto", k_prows, 3,
      "Menu pointer rows: auto (shown when the game uses motion or touch), on, off; a port profile may set it"),
    R("script", "NXGLUE_DEBUG_SCRIPT:input", INPUTHOST_SET_STRING, G, 0, 1, 0, 0, "", NULL, 0,
      "Logical script: frame:NAME:frames,... (layout script names, STICK_UP.., RSTICK_.., STICK_<degrees>)"),
    R("host_script", "NXGLUE_DEBUG_SCRIPT:host_input", INPUTHOST_SET_STRING, G, 0, 1, 0, 0, "", NULL, 0,
      "Host script through bindings and menus: frame:key|pad|lstick|sdlkey|sdlpad|type:<arg>:frames"),
    R("bind_test", "NXGLUE_DEBUG_SCRIPT:bind_test", INPUTHOST_SET_STRING, G, 0, 1, 0, 0, "", NULL, 0,
      "Capture test: frame:pad|key:<control>:<host|esc|wait>, frame:reset:pad|key"),
    R("no_user_input", "NXGLUE_DEBUG_SCRIPT:no_user_input", INPUTHOST_SET_INT, G, 0, 1, -1, 1, "-1", NULL, 0,
      "1: the user's keyboard, mouse and pads drive nothing; -1: on whenever a script is set"),
    R("log_rumble", "NXGLUE_DEBUG_LOG:log_rumble", INPUTHOST_SET_BOOL, G, 1, 1, 0, 1, "0", k_bool, 2, "Log each motor command"),
    R("log_assign", "NXGLUE_DEBUG_LOG:log_assign", INPUTHOST_SET_BOOL, G, 1, 1, 0, 1, "0", k_bool, 2, "Log the candidates of each assignment"),
    R("pad_type", "NXGLUE_DEBUG_FACT:pad_type", INPUTHOST_SET_STRING, G, 1, 1, 0, 0, "", NULL, 0,
      "Pretend family for prompts: xbox, playstation (ps), nintendo"),
    R("record", "NXGLUE_DEBUG_SCRIPT:record", INPUTHOST_SET_STRING, G, 0, 1, 0, 0, "", NULL, 0, "Write a trace of every back-end event to this file"),
    R("gyro_test", "NXGLUE_DEBUG_TEST:gyro_test", INPUTHOST_SET_STRING, G, 1, 1, 0, 0, "", NULL, 0,
      "Motion test: frame:x/y/z:frames,... adds a constant angular velocity (turns/s) for those frames"),
    R("script_log", "NXGLUE_DEBUG_LOG:script_log", INPUTHOST_SET_STRING, G, 0, 1, 0, 0, "", NULL, 0,
      "The log file that W:<timeout>:log:<regex> script waits read (empty: stderr when it is a regular file)"),
    R("motion_buttons", NULL, INPUTHOST_SET_BOOL, P, 1, 0, 0, 1, "0", k_bool, 2,
      "Motion gestures on buttons: the motion_* controls make the shakes, flicks and tilts the game reads from a gyro; "
      "0 (default): they do nothing"),
    R("motion_shake", NULL, INPUTHOST_SET_CONTROL, P, 1, 0, 0, 0, "none", NULL, 0,
      "A control (layout ini name, none) that shakes the controller while held (with motion_buttons)"),
    R("motion_flick_up", NULL, INPUTHOST_SET_CONTROL, P, 1, 0, 0, 0, "none", NULL, 0,
      "A control that flicks the controller up, once per press (with motion_buttons)"),
    R("motion_flick_down", NULL, INPUTHOST_SET_CONTROL, P, 1, 0, 0, 0, "none", NULL, 0,
      "A control that flicks the controller down, once per press (with motion_buttons)"),
    R("motion_flick_forward", NULL, INPUTHOST_SET_CONTROL, P, 1, 0, 0, 0, "none", NULL, 0,
      "A control that flicks the controller forward (a throw), once per press (with motion_buttons)"),
    R("motion_tilt", NULL, INPUTHOST_SET_CHOICE, P, 1, 0, 0, 0, "none", k_mtilt, 3,
      "A stick that tilts the controller (up to 30 degrees pitch and roll at full deflection, level on release; with motion_buttons)"),
    R("motion_strength", NULL, INPUTHOST_SET_FLOAT, A, 1, 0, 0.25, 4, "1", NULL, 0,
      "Gesture strength: 1 = shake 2.5 G at 8 Hz, flick 3 turns/s and 3 G for 0.1 s"),
    R("motion_gestures", NULL, INPUTHOST_SET_STRING, A, 0, 0, 0, 0, "", NULL, 0,
      "The gestures this game reads (a port profile sets it): shake,flick_up,flick_down,flick_forward,tilt; their menu rows are shown, none when empty"),
    R("touch_stylus", NULL, INPUTHOST_SET_CHOICE, P, 1, 0, 0, 0, "off", k_stylus, 5,
      "A virtual stylus on the game's touch screen: off, right_stick or left_stick (moves a cursor, touch_stylus_button "
      "presses; the stick is the stylus's), gyro (the pad's gyro moves the cursor), touchpad (the pad's touchpad is the touch screen)"),
    R("touch_stylus_speed", NULL, INPUTHOST_SET_FLOAT, P, 1, 0, 0.1, 5, "1", NULL, 0,
      "Stylus speed: 1 = a stick at full tilt crosses the screen's width in 1 s; the gyro: a quarter turn crosses it"),
    R("touch_stylus_button", NULL, INPUTHOST_SET_CHOICE, P, 1, 0, 0, 0, "rstick", k_stbtn, 1 + INPUTHOST_PADH_COUNT,
      "The pad control (host position name, none) that presses the stylus while it is a stick or the gyro; the game does not see it"),
};
_Static_assert(sizeof k_stbtn / sizeof k_stbtn[0] == 1 + INPUTHOST_PADH_COUNT, "k_stbtn: none + every host pad control");

const InputhostSettingInfo *ih__setting_row(int idx) { return idx >= 0 && idx < S_COUNT ? &k_rows[idx] : NULL; }
int ih__setting_index(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < S_COUNT; i++) if (!strcmp(name, k_rows[i].name)) return i;
    return -1;
}

static int rank(uint32_t origin) { return origin == INPUTHOST_ORIGIN_MENU ? INPUTHOST_ORIGIN_INI : (int)origin; }

// Parse `value` for row idx into v (the previous value stays where the legacy parser kept it). 0 ok, -1 refused.
static int parse(InputhostInstance *ih, int idx, const char *value, SetVal *v) {
    const InputhostSettingInfo *r = &k_rows[idx];
    switch (r->type) {
    case INPUTHOST_SET_BOOL:
        v->i = !strcmp(value, "on") || !strcmp(value, "true") || !strcmp(value, "yes") ? 1 : atoi(value) != 0;
        snprintf(v->text, sizeof v->text, "%d", v->i);
        break;
    case INPUTHOST_SET_INT: {
        int n = atoi(value);
        v->i = n < r->min ? (int)r->min : n > r->max ? (int)r->max : n;
        v->f = v->i;
        snprintf(v->text, sizeof v->text, "%d", v->i);
        break;
    }
    case INPUTHOST_SET_FLOAT: {
        float f = (float)atof(value), mn = (float)r->min, mx = (float)r->max;
        f = !(f > mn) ? mn : f > mx ? mx : f;   // (as v0.2.1: !(v > min) ? min, so NaN and junk give the minimum)
        v->f = f;
        snprintf(v->text, sizeof v->text, "%g", f);
        break;
    }
    case INPUTHOST_SET_CHOICE:
        for (uint32_t k = 0; k < r->choice_count; k++)
            if (!strcmp(value, r->choices[k])) { v->i = (int32_t)k; snprintf(v->text, sizeof v->text, "%s", value); return 0; }
        return -1;   // (unknown: unchanged, as v0.2.1)
    case INPUTHOST_SET_CONTROL: {
        int c = ih ? inputhost_control_from_name(ih, value) : -1;
        const InputhostControl *ctl = ih ? ih__ctl(ih, c) : NULL;
        v->i = ctl && ctl->kind == INPUTHOST_CTL_BUTTON ? c : -1;   // (a stick direction or unknown: none)
        snprintf(v->text, sizeof v->text, "%s", v->i >= 0 ? ctl->ini : "none");
        break;
    }
    default:
        snprintf(v->text, sizeof v->text, "%s", value);
        v->big = strdup(value);
        break;
    }
    return 0;
}

InputhostErr ih__setting_set_locked(InputhostInstance *ih, int idx, const char *value, int origin) {
    if (idx < 0 || idx >= S_COUNT || !value || origin < 0 || origin > INPUTHOST_ORIGIN_ENV) return INPUTHOST_E_INVALID;
    if (k_rows[idx].env_only && origin != INPUTHOST_ORIGIN_ENV && origin != INPUTHOST_ORIGIN_PORT &&
        origin != INPUTHOST_ORIGIN_DEFAULT) return INPUTHOST_E_DENIED;
    SetVal *v = &ih->set[idx];
    if (rank((uint32_t)origin) < rank(v->origin)) return INPUTHOST_E_DENIED;   // (the environment locks a value)
    SetVal nv = *v;
    nv.big = NULL;
    if (parse(ih, idx, value, &nv)) return INPUTHOST_E_INVALID;
    nv.origin = (uint32_t)origin;
    if (nv.big || k_rows[idx].type == INPUTHOST_SET_STRING) free(v->big);
    else nv.big = v->big;
    *v = nv;
    return INPUTHOST_OK;
}

void ih__settings_defaults(InputhostInstance *ih) {
    for (int i = 0; i < S_COUNT; i++) {
        memset(&ih->set[i], 0, sizeof ih->set[i]);
        if (parse(ih, i, k_rows[i].def, &ih->set[i])) ih->set[i].i = 0;
        ih->set[i].origin = INPUTHOST_ORIGIN_DEFAULT;
    }
}

// The port prefix overlay: the profile's [port] prefix ("P", written "P_" here) when the port gave none.
const char *ih__profile_prefix(void) { nxglue_profile_set_tag("[inputhost]"); return nxglue_profile_prefix(); }

InputhostErr inputhost_profile_use(const char *path) {
    nxglue_profile_set_tag("[inputhost]");
    int rc = nxglue_profile_use(path);
    return rc == 0 ? INPUTHOST_OK : rc == -1 ? INPUTHOST_E_DENIED : INPUTHOST_E_INVALID;
}

// The port profile's [input] values (key = the setting's name, any case): port defaults (ORIGIN_PORT), so the ini, the
// menu and the environment win. Before ih__settings_env.
void ih__settings_profile(InputhostInstance *ih) {
    nxglue_profile_set_tag("[inputhost]");
    unsigned n;
    const NxglueProfileEntry *e = nxglue_profile_entries(&n);
    for (unsigned k = 0; k < n; k++) {
        if (strcmp(e[k].section, "input") != 0) continue;
        int i = 0;
        while (i < S_COUNT && nxp__casecmp(k_rows[i].name, e[k].key) != 0) i++;
        if (i == S_COUNT) { ih__log(ih, 1, "[inputhost] profile %s:%u: [input] %s is not an input-host setting: skipped\n", nxglue_profile_path(), e[k].line, e[k].key); continue; }
        if (ih__setting_set_locked(ih, i, e[k].value, INPUTHOST_ORIGIN_PORT) == INPUTHOST_OK)
            ih__log(ih, 2, "[inputhost] setting %s = %s (profile)\n", k_rows[i].name, ih->set[i].text);
        else
            ih__log(ih, 1, "[inputhost] profile %s:%u: %s = %s refused\n", nxglue_profile_path(), e[k].line, e[k].key, e[k].value);
    }
}

// A player row's environment name is NXGLUE_<NAME> alone (one env prefix, S2L F1); a test control (env_only) is the
// developer list entry its alias names (NXGLUE_DEBUG_<FAMILY>:<id>, S2L F1b), never a module or port spelling.
void ih__settings_env(InputhostInstance *ih) {
    for (int i = 0; i < S_COUNT; i++) {
        char up[64], name[96];
        snprintf(up, sizeof up, "%s", k_rows[i].name);
        for (char *p = up; *p; p++) *p = (char)toupper((unsigned char)*p);
        const char *v = NULL;
        if (!k_rows[i].env_only) {
            snprintf(name, sizeof name, "NXGLUE_%s", up);
            v = getenv(name);
        } else if (k_rows[i].alias && nxglue_debug_is_key(k_rows[i].alias)) {
            snprintf(name, sizeof name, "%s", k_rows[i].alias);
            v = nxglue_debug_key(name);
        }
        if (v && ih__setting_set_locked(ih, i, v, INPUTHOST_ORIGIN_ENV) == INPUTHOST_OK)
            ih__log(ih, 2, "[inputhost] setting %s = %s (environment %s)\n", k_rows[i].name, ih->set[i].text, name);
    }
}

float ih__rumble_curve(const InputhostInstance *ih, float a) {
    float w = 0.5f, p = 0.4f, floor = (float)ih->set[S_VIBRATION_FLOOR].f, gain = ih->set[S_VIBRATION_STRENGTH].i / 100.0f;
    switch (ih->set[S_VIBRATION_CURVE].i) {
    case CURVE_LINEAR: w = 0; break;
    case CURVE_STRONG: w = 1; break;
    case CURVE_CUSTOM: w = ih->set[S_VIBRATION_CURVE_MIX].i / 100.0f; p = (float)ih->set[S_VIBRATION_CURVE_EXP].f; break;
    default: break;
    }
    if (!isfinite(a) || a < floor) return 0;
    a = fminf(a, 1);
    // (boost: 0.5 a + 0.5 a^0.4 is bit-identical to the v0.2.1 (a + a^0.4) * 0.5: halving is exact)
    float out = gain * ((1 - w) * a + w * powf(a, p));
    return out < 0 ? 0 : out > 1 ? 1 : out;
}

// ---- public
API int inputhost_setting_count(void) { return S_COUNT; }
API InputhostErr inputhost_setting_info(int index, InputhostSettingInfo *out) {
    if (!out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    if (index < 0 || index >= S_COUNT) return INPUTHOST_E_LIMIT;
    *out = k_rows[index];
    return INPUTHOST_OK;
}
API InputhostErr inputhost_setting_get(InputhostInstance *ih, const char *name, InputhostSetting *out) {
    if (!ih || !out || out->size < sizeof *out) return INPUTHOST_E_INVALID;
    int i = ih__setting_index(name);
    if (i < 0) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    out->origin = ih->set[i].origin, out->i = ih->set[i].i, out->f = ih->set[i].f;
    snprintf(out->text, sizeof out->text, "%s", ih->set[i].text);
    ih__unlock(&ih->st_mu);
    return INPUTHOST_OK;
}
API InputhostErr inputhost_setting_set(InputhostInstance *ih, const char *name, const char *value, int origin) {
    if (!ih) return INPUTHOST_E_INVALID;
    int i = ih__setting_index(name);
    if (i < 0) return INPUTHOST_E_INVALID;
    ih__lock(&ih->st_mu);
    InputhostErr r = ih__setting_set_locked(ih, i, value, origin);
    if (r == INPUTHOST_OK && i == S_NO_USER_INPUT) ih__user_block(ih);   // (a later port value: the devices follow)
    if (r == INPUTHOST_OK) ih__recompute(ih);
    int due = ih->leds_due;
    ih__unlock(&ih->st_mu);
    ih__slots_follow(ih, due);
    if (r == INPUTHOST_OK && origin == INPUTHOST_ORIGIN_MENU && ih->host.settings_dirty) ih->host.settings_dirty(ih->host.ctx);
    ih__flush(ih);
    return r;
}

// bind_pad_<ini> = <pad name | none>, bind_key_<ini> = <key name | none>; "p<N>." prefix: player N (1-based)
static int bind_kv(InputhostInstance *ih, const char *key, const char *val) {
    int player = 0;
    if (key[0] == 'p' && key[1] >= '1' && key[1] <= '8' && key[2] == '.') player = key[1] - '1', key += 3;
    int pad = !strncmp(key, "bind_pad_", 9), kb = !strncmp(key, "bind_key_", 9);
    if (!pad && !kb) return 0;
    if (player >= (int)ih->max_players) return 1;
    if (!strncmp(key + 9, "act_", 4)) {   // a port action (declared before the ini is read)
        int a = ih__action_from_id(ih, key + 13);
        if (a < 0) return 1;
        if (pad) {
            int h = strcmp(val, "none") ? inputhost_pad_from_name(val) : -1;
            if (h >= 0 || !strcmp(val, "none")) ih->act_pad[player][a] = (int16_t)h;
        } else {
            int u = strcmp(val, "none") ? inputhost_key_from_name(val) : 0;
            if (u || !strcmp(val, "none")) ih->act_key[player][a] = (int16_t)u;
        }
        return 1;
    }
    int c = inputhost_control_from_name(ih, key + 9);
    const InputhostControl *ctl = ih__ctl(ih, c);
    if (!ctl) return 1;
    if (pad) {
        int h = strcmp(val, "none") ? inputhost_pad_from_name(val) : -1;   // ("none": a cleared control, review F7)
        if ((h >= 0 || !strcmp(val, "none")) && ctl->kind == INPUTHOST_CTL_BUTTON) ih->bind_pad[player][c] = (int16_t)h;
    } else {
        int u = strcmp(val, "none") ? inputhost_key_from_name(val) : 0;
        if (u || !strcmp(val, "none")) ih->bind_key[player][c] = (int16_t)u;
    }
    return 1;
}

API int inputhost_config_kv(InputhostInstance *ih, const char *key, const char *value) {
    if (!ih || !key || !value) return 0;
    ih__lock(&ih->st_mu);
    int ours = bind_kv(ih, key, value);
    if (!ours) {
        int i = ih__setting_index(key);
        if (i >= 0 && !k_rows[i].env_only) {
            ours = 1;
            if (ih__setting_set_locked(ih, i, value, INPUTHOST_ORIGIN_INI) == INPUTHOST_E_DENIED)
                ih__log(ih, 2, "[inputhost] ini %s = %s ignored: set by the environment\n", key, value);
        }
    }
    if (ours) ih__recompute(ih);
    int due = ih->leds_due;
    ih__unlock(&ih->st_mu);
    ih__slots_follow(ih, due);
    ih__flush(ih);
    return ours;
}

API void inputhost_config_save(InputhostInstance *ih, void (*emit)(void *u, const char *key, const char *value), void *u) {
    if (!ih || !emit) return;
    enum { NKV = S_COUNT + 2 * INPUTHOST_MAX_PLAYERS * (IH_NCTL + INPUTHOST_MAX_ACTIONS) };
    char (*keys)[40] = malloc(sizeof(char[NKV][40])), (*vals)[64] = malloc(sizeof(char[NKV][64]));
    if (!keys || !vals) { free(keys); free(vals); return; }
    int n = 0;
    ih__lock(&ih->st_mu);
    for (int i = 0; i < S_COUNT; i++) {
        if (k_rows[i].env_only) continue;
        snprintf(keys[n], sizeof keys[n], "%s", k_rows[i].name);
        snprintf(vals[n], sizeof vals[n], "%s", ih->set[i].origin == INPUTHOST_ORIGIN_ENV ? k_rows[i].def : ih->set[i].text);
        n++;
    }
    const InputhostLayout *L = ih->layout;
    for (uint32_t p = 0; p < ih->max_players; p++) {
        char pre[16] = "";
        if (p) snprintf(pre, sizeof pre, "p%u.", p + 1);
        for (uint32_t c = 0; c < L->count; c++) {
            int h = ih->bind_pad[p][c];
            if (h != L->controls[c].def_pad && h < INPUTHOST_PADH_COUNT &&   // (-1: a cleared button, saved as none)
                (h >= 0 || (h == -1 && L->controls[c].kind == INPUTHOST_CTL_BUTTON))) {
                snprintf(keys[n], sizeof keys[n], "%sbind_pad_%s", pre, L->controls[c].ini);
                snprintf(vals[n], sizeof vals[n], "%s", h >= 0 ? inputhost_pad_name(h) : "none");
                n++;
            }
        }
        for (uint32_t c = 0; c < L->count; c++) {
            int k = ih->bind_key[p][c];
            if (k != L->controls[c].def_key) {
                const char *nm = k ? inputhost_key_name(k) : "none";
                snprintf(keys[n], sizeof keys[n], "%sbind_key_%s", pre, L->controls[c].ini);
                snprintf(vals[n], sizeof vals[n], "%s", nm ? nm : "none");
                n++;
            }
        }
    }
    for (uint32_t p = 0; p < ih->max_players; p++) {   // port actions: the non-default bindings
        char pre[16] = "";
        if (p) snprintf(pre, sizeof pre, "p%u.", p + 1);
        for (int a = 0; a < ih->nact; a++) {
            if (ih->act_pad[p][a] != ih->act[a].def_pad) {
                const char *nm = ih->act_pad[p][a] >= 0 ? inputhost_pad_name(ih->act_pad[p][a]) : "none";
                snprintf(keys[n], sizeof keys[n], "%sbind_pad_act_%s", pre, ih->act[a].id);
                snprintf(vals[n], sizeof vals[n], "%s", nm ? nm : "none");
                n++;
            }
            if (ih->act_key[p][a] != ih->act[a].def_key) {
                const char *nm = ih->act_key[p][a] ? inputhost_key_name(ih->act_key[p][a]) : "none";
                snprintf(keys[n], sizeof keys[n], "%sbind_key_act_%s", pre, ih->act[a].id);
                snprintf(vals[n], sizeof vals[n], "%s", nm ? nm : "none");
                n++;
            }
        }
    }
    ih__unlock(&ih->st_mu);
    for (int i = 0; i < n; i++) emit(u, keys[i], vals[i]);   // (outside the lock: the port writes its file)
    free(keys), free(vals);
}
