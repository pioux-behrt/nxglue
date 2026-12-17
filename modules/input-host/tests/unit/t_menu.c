// tests/unit/t_menu.c: the standard menu rows (CONTRACTS 1.7, r3): the row list per gating case (motion, touch,
// neither), the pointer_rows override, the settings staying valid while hidden, choices, and the shared settings list
// (include/inputhost_setdesc.h).
// SPDX-License-Identifier: MIT
#pragma GCC diagnostic ignored "-Wunused-function"   // (tu.h fixture helpers this file does not use)
#include "tu.h"
#include "inputhost_setdesc.h"
#include <stdlib.h>

enum { N_ALL = 18, N_POINTER = 9, N_GESTURE = 7, N_STYLUS = 3, N_STATIC = 28 };   // (the gesture rows: per motion_gestures; the stylus rows: touch games)

static int rows_of(InputhostInstance *ih, int section, InputhostMenuRow *r, int cap) {
    for (int i = 0; i < cap; i++) r[i].size = sizeof r[i];
    int n = -1;
    CHECK_EQ(inputhost_menu_rows(ih, section, r, cap, &n), INPUTHOST_OK);
    return n;
}
static int has_row(InputhostInstance *ih, const char *name) {
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    int n = rows_of(ih, INPUTHOST_MENU_ALL, r, INPUTHOST_MENU_MAX_ROWS);
    for (int i = 0; i < n; i++) if (!strcmp(r[i].name, name)) return 1;
    return 0;
}
static void check_order(const InputhostMenuRow *r, int n) {
    for (int i = 1; i < n; i++) CHECKF(r[i].order > r[i - 1].order, "row %d (%s) out of order", i, r[i].name);
}

static void t_menu_rows_motion_game_shows_pointer(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    int n = rows_of(tu.ih, INPUTHOST_MENU_ALL, r, INPUTHOST_MENU_MAX_ROWS);
    CHECK_EQ(n, N_ALL);
    check_order(r, n);
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_POINTER, r, INPUTHOST_MENU_MAX_ROWS), N_POINTER);
    CHECK_STR(r[0].name, "pointer_source");
    CHECK_STR(r[0].label, "Pointer source");
    CHECK_EQ(r[0].order, 201);
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_PAD, r, INPUTHOST_MENU_MAX_ROWS), 2);
    CHECK_STR(r[0].name, "stick_deadzone");
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_VIBRATION, r, INPUTHOST_MENU_MAX_ROWS), 3);
    CHECK_STR(r[1].label, "Vibration strength");
    CHECK_EQ(r[1].step, 10);
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_ADVANCED, r, INPUTHOST_MENU_MAX_ROWS), 4);
    CHECK(strstr(tu.log, "menu rows: pointer rows shown (game uses motion, pointer_rows auto)"));
    tu_close();
}
// the gesture rows: none unless the game's motion_gestures lists one; then motion_buttons, its rows and the strength
static void t_menu_rows_gestures_follow_profile(void) {
    tu_open_cfg(1, 0, 1, "P_");
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    CHECK(!has_row(tu.ih, "motion_buttons"));
    CHECK_EQ(inputhost_setting_set(tu.ih, "motion_gestures", "flick_forward,tilt", INPUTHOST_ORIGIN_PORT), INPUTHOST_OK);
    int n = rows_of(tu.ih, INPUTHOST_MENU_ALL, r, INPUTHOST_MENU_MAX_ROWS);
    CHECK_EQ(n, N_ALL - N_POINTER + 4);
    check_order(r, n);
    CHECK(has_row(tu.ih, "motion_buttons") && has_row(tu.ih, "motion_flick_forward") && has_row(tu.ih, "motion_tilt"));
    CHECK(has_row(tu.ih, "motion_strength") && !has_row(tu.ih, "motion_shake") && !has_row(tu.ih, "motion_flick_up"));
    CHECK(!has_row(tu.ih, "pointer_source"));   // (the pointer rows keep their own gate)
    inputhost_setting_set(tu.ih, "motion_gestures", "shake,flick_up,flick_down,flick_forward,tilt",
                          INPUTHOST_ORIGIN_PORT);
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_POINTER, r, INPUTHOST_MENU_MAX_ROWS), N_GESTURE);
    CHECK_STR(r[0].name, "motion_buttons");
    tu_close();
}
static void t_menu_rows_touch_game_shows_pointer(void) {
    tu_open_cfg(1, INPUTHOST_CFG_TOUCH, 1, "P_");
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_ALL, r, INPUTHOST_MENU_MAX_ROWS), N_ALL + N_STYLUS);   // (proposal 20261214-screen-touch)
    CHECK(strstr(tu.log, "pointer rows shown (game uses touch, pointer_rows auto)"));
    tu_close();
}
static void t_menu_rows_no_pointer_game_hides_pointer(void) {
    tu_open_cfg(1, 0, 1, "P_");
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    int n = rows_of(tu.ih, INPUTHOST_MENU_ALL, r, INPUTHOST_MENU_MAX_ROWS);
    CHECK_EQ(n, N_ALL - N_POINTER);
    for (int i = 0; i < n; i++) CHECK(r[i].section != INPUTHOST_MENU_POINTER);
    CHECK_EQ(rows_of(tu.ih, INPUTHOST_MENU_POINTER, r, INPUTHOST_MENU_MAX_ROWS), 0);
    CHECK(strstr(tu.log, "pointer rows hidden (game uses neither motion nor touch, pointer_rows auto)"));
    const char *a = strstr(tu.log, "menu rows:");
    CHECK(a && !strstr(a + 1, "menu rows:"));   // (one line per instance)
    tu_close();
}
// the port learns the game's inputs only after the loader (the instance and the menu come first): the late call
// re-gates, the shared list's state follows without a rebuild, and bad bits are refused
static void t_menu_rows_game_uses_after_load(void) {
    tu_open_cfg(1, 0, 1, "P_");
    const SetdescList *l = inputhost_setdesc_list(tu.ih, &inputhost_switch_layout);
    CHECK(l != NULL);
    uint32_t id = 0;
    for (uint32_t i = 0; l && i < l->count; i++)
        if (!strcmp(SETDESC_ITEM_AT(l, i)->key, "pointer_source")) id = SETDESC_ITEM_AT(l, i)->id;
    SetdescState s = {sizeof s};
    CHECK_EQ(l->state(l->ctx, id, &s), SETDESC_OK);
    CHECK_EQ(s.available, 0);
    CHECK(!has_row(tu.ih, "pointer_speed"));
    CHECK_EQ(inputhost_menu_game_uses(tu.ih, INPUTHOST_CFG_POINTER), INPUTHOST_OK);
    CHECK(strstr(tu.log, "menu rows: the game uses motion (port, after load)"));
    CHECK(has_row(tu.ih, "pointer_speed"));
    CHECK(strstr(tu.log, "pointer rows shown (game uses motion, pointer_rows auto)"));
    s = (SetdescState){sizeof s};
    CHECK_EQ(l->state(l->ctx, id, &s), SETDESC_OK);
    CHECK_EQ(s.available, 1);
    CHECK_EQ(inputhost_menu_game_uses(tu.ih, INPUTHOST_CFG_UI_GATE), INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_menu_game_uses(NULL, 0), INPUTHOST_E_INVALID);
    tu_close();
    // the evidence wins over the config flags: a port that passes CFG_POINTER for a game without motion or touch
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    CHECK(has_row(tu.ih, "pointer_speed"));
    CHECK_EQ(inputhost_menu_game_uses(tu.ih, 0), INPUTHOST_OK);
    CHECK(!has_row(tu.ih, "pointer_speed"));
    CHECK(strstr(tu.log, "pointer rows hidden (game uses neither motion nor touch, pointer_rows auto)"));
    tu_close();
}

static int saw_speed;
static void emit(void *u, const char *k, const char *v) { (void)u; if (!strcmp(k, "pointer_speed") && !strcmp(v, "2.5")) saw_speed = 1; }
static void t_menu_rows_hidden_settings_stay_valid(void) {
    tu_open_cfg(1, 0, 1, "P_");
    CHECK(!has_row(tu.ih, "pointer_speed"));
    CHECK_EQ(inputhost_config_kv(tu.ih, "pointer_speed", "2.5"), 1);
    InputhostSetting s = {sizeof s};
    CHECK_EQ(inputhost_setting_get(tu.ih, "pointer_speed", &s), INPUTHOST_OK);
    CHECK(s.f > 2.49 && s.f < 2.51);
    saw_speed = 0;
    inputhost_config_save(tu.ih, emit, NULL);
    CHECK(saw_speed);
    tu_close();
}
static void t_menu_rows_override(void) {
    // on: a game with neither still lists them (a profile that knows better)
    tu_open_cfg(1, 0, 1, "P_");
    CHECK_EQ(inputhost_setting_set(tu.ih, "pointer_rows", "on", INPUTHOST_ORIGIN_PORT), INPUTHOST_OK);
    CHECK(has_row(tu.ih, "pointer_source"));
    CHECK(strstr(tu.log, "pointer rows shown (game uses neither motion nor touch, pointer_rows on)"));
    tu_close();
    // off: a game that imports motion but never uses it
    tu_open_cfg(1, INPUTHOST_CFG_POINTER | INPUTHOST_CFG_TOUCH, 1, "P_");
    CHECK_EQ(inputhost_setting_set(tu.ih, "pointer_rows", "off", INPUTHOST_ORIGIN_PORT), INPUTHOST_OK);
    CHECK(!has_row(tu.ih, "pointer_source"));
    CHECK(has_row(tu.ih, "vibration"));
    tu_close();
    // the ini wins over the port's value; the environment over both
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    inputhost_setting_set(tu.ih, "pointer_rows", "off", INPUTHOST_ORIGIN_PORT);
    CHECK_EQ(inputhost_config_kv(tu.ih, "pointer_rows", "auto"), 1);
    CHECK(has_row(tu.ih, "pointer_source"));
    tu_close();
    setenv("NXGLUE_POINTER_ROWS", "off", 1);
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    inputhost_config_kv(tu.ih, "pointer_rows", "on");
    CHECK(!has_row(tu.ih, "pointer_source"));
    tu_close();
    unsetenv("NXGLUE_POINTER_ROWS");
}
static void t_menu_rows_limits_and_bad_args(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    InputhostMenuRow r[4];
    for (int i = 0; i < 4; i++) r[i].size = sizeof r[i];
    int n = -1;
    CHECK_EQ(inputhost_menu_rows(tu.ih, INPUTHOST_MENU_ALL, r, 4, &n), (uint64_t)(int64_t)INPUTHOST_E_LIMIT);
    CHECK_EQ(n, N_ALL);
    CHECK_EQ(inputhost_menu_rows(tu.ih, INPUTHOST_MENU_ALL, NULL, 0, &n), (uint64_t)(int64_t)INPUTHOST_E_LIMIT);
    CHECK_EQ(n, N_ALL);
    CHECK_EQ(inputhost_menu_rows(tu.ih, 7, r, 4, &n), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_menu_rows(NULL, INPUTHOST_MENU_ALL, r, 4, &n), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    r[0].size = 4;
    CHECK_EQ(inputhost_menu_rows(tu.ih, INPUTHOST_MENU_ALL, r, 4, &n), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    tu_close();
}
static void t_menu_rows_same_for_every_port(void) {
    InputhostMenuRow a[INPUTHOST_MENU_MAX_ROWS], b[INPUTHOST_MENU_MAX_ROWS];
    for (int i = 0; i < INPUTHOST_MENU_MAX_ROWS; i++) a[i].size = b[i].size = sizeof a[i];
    int na = 0, nb = 0;
    CHECK_EQ(inputhost_menu_rows_all(NULL, INPUTHOST_MENU_ALL, a, INPUTHOST_MENU_MAX_ROWS, &na), INPUTHOST_OK);
    CHECK_EQ(inputhost_menu_rows_all(&inputhost_switch_layout, INPUTHOST_MENU_ALL, b, INPUTHOST_MENU_MAX_ROWS, &nb), INPUTHOST_OK);
    CHECK_EQ(na, N_STATIC);
    CHECK_EQ(nb, N_STATIC);
    for (int i = 0; i < na; i++) {
        CHECK_STR(a[i].name, b[i].name);
        CHECK_STR(a[i].label, b[i].label);
        CHECK_EQ(a[i].order, b[i].order);
        CHECKF(strlen(a[i].label) <= 26, "%s: label too long", a[i].name);
        InputhostSettingInfo s = {sizeof s};
        CHECK_EQ(inputhost_setting_info(a[i].setting, &s), INPUTHOST_OK);
        CHECK_STR(s.name, a[i].name);
        CHECK(a[i].def >= a[i].min && a[i].def <= a[i].max);
    }
    check_order(a, na);
    // the FLOAT rows' integer form: pointer_speed 0.05..5 at scale 100 = 5..500, default 100
    for (int i = 0; i < na; i++)
        if (!strcmp(a[i].name, "pointer_speed")) { CHECK_EQ(a[i].min, 5); CHECK_EQ(a[i].max, 500); CHECK_EQ(a[i].def, 100); }
        else if (!strcmp(a[i].name, "pointer_hide")) { CHECK_EQ(a[i].scale, 10); CHECK_EQ(a[i].max, 600); }
}
static void t_menu_choices(void) {
    InputhostMenuRow r[INPUTHOST_MENU_MAX_ROWS];
    for (int i = 0; i < INPUTHOST_MENU_MAX_ROWS; i++) r[i].size = sizeof r[i];
    int n = 0;
    CHECK_EQ(inputhost_menu_rows_all(&inputhost_switch_layout, INPUTHOST_MENU_POINTER, r, INPUTHOST_MENU_MAX_ROWS, &n), INPUTHOST_OK);
    const InputhostMenuRow *src = &r[0], *mod = &r[2];
    CHECK_STR(mod->name, "pointer_modifier");
    CHECK_EQ(src->choice_count, 6);   // (gyro_stick: proposal flyboy/20261204-aim-layer)
    int32_t v = -9;
    const char *lab = NULL, *txt = NULL;
    CHECK_EQ(inputhost_menu_choice(&inputhost_switch_layout, src, 4, &v, &lab, &txt), INPUTHOST_OK);
    CHECK_EQ(v, 4);
    CHECK_STR(lab, "Touchpad");
    CHECK_STR(txt, "touchpad");
    CHECK_EQ(inputhost_menu_choice(&inputhost_switch_layout, src, 5, &v, &lab, &txt), INPUTHOST_OK);
    CHECK(v == 5 && !strcmp(lab, "Gyro + stick") && !strcmp(txt, "gyro_stick"));
    CHECK_EQ(mod->choice_count, 17);   // (None + the 16 buttons; the stick directions are not choices)
    CHECK_EQ(mod->def, 8);             // (zl)
    CHECK_EQ(inputhost_menu_choice(&inputhost_switch_layout, mod, 0, &v, &lab, &txt), INPUTHOST_OK);
    CHECK_EQ(v, (uint64_t)(int64_t)-1);
    CHECK_STR(txt, "none");
    CHECK_EQ(inputhost_menu_choice(&inputhost_switch_layout, mod, 9, &v, &lab, &txt), INPUTHOST_OK);
    CHECK_EQ(v, 8);
    CHECK_STR(txt, "zl");
    CHECK_EQ(inputhost_menu_choice(&inputhost_switch_layout, mod, 17, &v, &lab, &txt), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_menu_choice(&inputhost_switch_layout, &r[4], 0, &v, &lab, &txt), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
}
static const SetdescItem *item(const SetdescList *l, const char *key) {
    for (uint32_t i = 0; i < l->count; i++) if (!strcmp(SETDESC_ITEM_AT(l, i)->key, key)) return SETDESC_ITEM_AT(l, i);
    return NULL;
}
static void t_setdesc_list(void) {
    const SetdescList *st = inputhost_setdesc_static(&inputhost_switch_layout);
    CHECK(st && st->count == N_STATIC && !st->ctx && !st->get);
    CHECK_STR(st->owner, "inputhost");
    CHECK_STR(st->section, "input");
    const SetdescItem *sp = item(st, "pointer_speed"), *mod = item(st, "pointer_modifier"), *rec = item(st, "pointer_recenter");
    CHECK(sp && mod && rec);
    CHECK_EQ(sp->type, SETDESC_INT);
    CHECK_EQ(sp->scale, 100);
    CHECK_STR(sp->env, "POINTER_SPEED");
    CHECK_STR(sp->page, "controls");
    CHECK_EQ(mod->type, SETDESC_ENUM);
    CHECK_EQ(mod->choice_count, 17);
    for (uint32_t c = 0; c < mod->choice_count; c++) CHECK(strlen(mod->choices[c].label) <= SETDESC_CHOICE_LABEL_MAX);
    CHECK_STR(mod->choices[6].label, "Right stick");   // ("Right stick press" over 16 characters)
    CHECK(inputhost_setdesc_static(NULL) == NULL);     // (one layout per process)

    tu_open_cfg(1, 0, 1, "P_");   // a game with no pointer
    const SetdescList *l = inputhost_setdesc_list(tu.ih, &inputhost_switch_layout);
    CHECK(l && l->ctx == tu.ih && l->get && l->set && l->get_text && l->set_text && l->state);
    SetdescState s = {sizeof s};
    CHECK_EQ(l->state(l->ctx, sp->id, &s), SETDESC_OK);
    CHECK_EQ(s.available, 0);
    CHECK_EQ(l->state(l->ctx, item(st, "vibration")->id, &s), SETDESC_OK);
    CHECK_EQ(s.available, 1);
    // hidden but valid: set and read back through the list
    CHECK_EQ(l->set(l->ctx, sp->id, 150, SETDESC_ORIGIN_MENU), SETDESC_OK);
    InputhostSetting v = {sizeof v};
    inputhost_setting_get(tu.ih, "pointer_speed", &v);
    CHECK(v.f > 1.49 && v.f < 1.51);
    CHECK_EQ(v.origin, INPUTHOST_ORIGIN_MENU);
    char t[32];
    CHECK_EQ(l->get_text(l->ctx, sp->id, t, sizeof t), 4);
    CHECK_STR(t, "1.50");
    CHECK_EQ(l->set_text(l->ctx, mod->id, "zr", SETDESC_ORIGIN_INI), SETDESC_OK);
    int32_t iv = 0;
    CHECK_EQ(l->get(l->ctx, mod->id, &iv), SETDESC_OK);
    CHECK_EQ(iv, 9);
    CHECK_EQ(l->set(l->ctx, rec->id, -1, SETDESC_ORIGIN_MENU), SETDESC_OK);
    CHECK_EQ(l->set(l->ctx, sp->id, 9999, SETDESC_ORIGIN_MENU), (uint64_t)(int64_t)SETDESC_E_RANGE);
    // the environment locks: a menu change is refused and the row says so
    CHECK_EQ(inputhost_setting_set(tu.ih, "stick_deadzone", "20", INPUTHOST_ORIGIN_ENV), INPUTHOST_OK);
    const SetdescItem *dz = item(st, "stick_deadzone");
    CHECK_EQ(l->set(l->ctx, dz->id, 5, SETDESC_ORIGIN_MENU), (uint64_t)(int64_t)SETDESC_E_LOCKED);
    CHECK_EQ(l->state(l->ctx, dz->id, &s), SETDESC_OK);
    CHECK_EQ(s.locked, 1);
    tu_close();

    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");   // a game with a motion pointer: the same row is available
    l = inputhost_setdesc_list(tu.ih, &inputhost_switch_layout);
    CHECK_EQ(l->state(l->ctx, sp->id, &s), SETDESC_OK);
    CHECK_EQ(s.available, 1);
    tu_close();
}

static const th_case cases[] = {
    TH_CASE(t_menu_rows_motion_game_shows_pointer, "CONTRACTS 1.7 r3"),
    TH_CASE(t_menu_rows_touch_game_shows_pointer, "CONTRACTS 1.7 r3"),
    TH_CASE(t_menu_rows_gestures_follow_profile, "proposal 20261202-virtual-motion"),
    TH_CASE(t_menu_rows_no_pointer_game_hides_pointer, "CONTRACTS 1.7 r3"),
    TH_CASE(t_menu_rows_game_uses_after_load, "CONTRACTS 1.7 r3 (inputhost_menu_game_uses)"),
    TH_CASE(t_menu_rows_hidden_settings_stay_valid, "CONTRACTS 1.7 r3"),
    TH_CASE(t_menu_rows_override, "CONTRACTS 1.7 r3 pointer_rows"),
    TH_CASE(t_menu_rows_limits_and_bad_args, "CONTRACTS 1.2, 1.7"),
    TH_CASE(t_menu_rows_same_for_every_port, "CONTRACTS 1.7 r3"),
    TH_CASE(t_menu_choices, "CONTRACTS 1.7 r3"),
    TH_CASE(t_setdesc_list, "CONTRACTS 1.7 r3 (inputhost_setdesc.h)"),
};
TH_MAIN(cases)
