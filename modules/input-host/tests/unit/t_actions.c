// tests/unit/t_actions.c: port actions (CONTRACTS 1.8, INPUTHOST_ABI 2) on the fake back end and the virtual clock.
// SPDX-License-Identifier: MIT
#pragma GCC diagnostic ignored "-Wunused-function"   // (tu.h fixture helpers this file does not use)
#include "tu.h"

#define G 3                       // the test's action group
static const InputhostActionDesc ACTS[] = {
    {sizeof(InputhostActionDesc), "pick_up", "Pick up", INPUTHOST_PADH_DPAD_UP, 82, INPUTHOST_ACT_WITHHOLD, G},
    {sizeof(InputhostActionDesc), "pick_north", "Pick north", INPUTHOST_PADH_NORTH, 15, INPUTHOST_ACT_WITHHOLD, G},
    {sizeof(InputhostActionDesc), "step", "Step", INPUTHOST_PADH_EAST, 0, INPUTHOST_ACT_REPEAT, G},
    {sizeof(InputhostActionDesc), "other", "Other group", INPUTHOST_PADH_WEST, 0, 0, 7},
};
static void declare(void) { CHECK_EQ(inputhost_actions_declare(tu.ih, ACTS, 4), INPUTHOST_OK); }
static uint32_t pressed(uint32_t *held) {
    uint32_t p = 0;
    CHECK_EQ(inputhost_action_poll(tu.ih, 0, &p, held), INPUTHOST_OK);
    return p;
}
static void btn(int code, int down) { CHECK(inputhost_fake_button(tu.fk, 1, code, down) == 0); tu_frame(1); }

static void t_actions_group_withhold(void) {
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_GENERIC, "s1");
    declare();
    btn(INPUTHOST_PADH_DPAD_UP, 1);                            // group off: the game's d-pad, no action
    CHECK(tu_st().buttons & INPUTHOST_BTN_DPAD_UP);
    CHECK_EQ(pressed(NULL), 0);
    btn(INPUTHOST_PADH_DPAD_UP, 0);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 1), INPUTHOST_OK);
    btn(INPUTHOST_PADH_DPAD_UP, 1);                            // group on: the action, withheld from the game
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_DPAD_UP));
    uint32_t held = 0;
    CHECK_EQ(pressed(&held), 1u << 0);
    CHECK_EQ(held, 1u << 0);
    CHECK_EQ(pressed(&held), 0);                               // the press is reported once
    CHECK_EQ(held, 1u << 0);
    btn(INPUTHOST_PADH_DPAD_UP, 0);
    inputhost_fake_key(tu.fk, 15, 1), tu_frame(1);             // the key binding: withheld too
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_NORTH));
    CHECK_EQ(pressed(NULL), 1u << 1);
    inputhost_fake_key(tu.fk, 15, 0), tu_frame(1);
    btn(INPUTHOST_PADH_WEST, 1);                               // an action of a group that is off: the game's button
    CHECK(tu_st().buttons & INPUTHOST_BTN_WEST);
    CHECK_EQ(pressed(NULL), 0);
    btn(INPUTHOST_PADH_WEST, 0);
    btn(INPUTHOST_PADH_EAST, 1);                               // not WITHHOLD: both the game and the action see it
    CHECK(tu_st().buttons & INPUTHOST_BTN_EAST);
    CHECK_EQ(pressed(NULL), 1u << 2);
    btn(INPUTHOST_PADH_EAST, 0);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 0), INPUTHOST_OK);
    btn(INPUTHOST_PADH_DPAD_UP, 1);                            // off again: the game's d-pad at once
    CHECK(tu_st().buttons & INPUTHOST_BTN_DPAD_UP);
    CHECK_EQ(pressed(NULL), 0);
    tu_close();
}

static void t_actions_latch_and_repeat(void) {
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_GENERIC, "s1");
    declare();
    btn(INPUTHOST_PADH_DPAD_UP, 1);                            // held before the group comes on
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 1), INPUTHOST_OK);
    tu_frame(2);
    CHECK_EQ(pressed(NULL), 0);                                // latched: no press until released
    btn(INPUTHOST_PADH_DPAD_UP, 0);
    btn(INPUTHOST_PADH_DPAD_UP, 1);
    CHECK_EQ(pressed(NULL), 1u << 0);
    btn(INPUTHOST_PADH_DPAD_UP, 0);
    btn(INPUTHOST_PADH_EAST, 1);                               // REPEAT: a press, then one per 250 ms while held
    CHECK_EQ(pressed(NULL), 1u << 2);
    tu_frame(12);                                              // 200 ms
    CHECK_EQ(pressed(NULL), 0);
    tu_frame(6);                                               // 300 ms
    CHECK_EQ(pressed(NULL), 1u << 2);
    tu_frame(15);                                              // 550 ms
    CHECK_EQ(pressed(NULL), 1u << 2);
    btn(INPUTHOST_PADH_EAST, 0);
    tu_frame(30);
    CHECK_EQ(pressed(NULL), 0);
    btn(INPUTHOST_PADH_DPAD_UP, 1);                            // no repeat without the flag
    tu_frame(40);
    CHECK_EQ(pressed(NULL), 1u << 0);
    tu_close();
}

typedef struct Kv { char k[16][40], v[16][64]; int n; } Kv;
static void kv_emit(void *u, const char *k, const char *v) {
    Kv *s = (Kv *)u;
    if (strncmp(k, "bind_", 5) || s->n >= 16) return;
    snprintf(s->k[s->n], 40, "%s", k), snprintf(s->v[s->n], 64, "%s", v), s->n++;
}

static void t_actions_rebind_ini_capture(void) {
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_GENERIC, "s1");
    declare();
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 1), INPUTHOST_OK);
    int h = 0;
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(0), &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_DPAD_UP);
    // rebind to the pad's north: it swaps with the action of the same group that had it
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(0), INPUTHOST_PADH_NORTH), INPUTHOST_OK);
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(1), &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_DPAD_UP);
    CHECK(tu_logged("bind pad Pick up -> north (swapped with Pick north)"));
    int sh = -1;                                               // the layout's own controls are not touched
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, inputhost_control_from_name(tu.ih, "north"), &sh), INPUTHOST_OK);
    CHECK_EQ(sh, INPUTHOST_PADH_NORTH);
    btn(INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(pressed(NULL), 1u << 0);
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_NORTH));           // withheld with its new control
    btn(INPUTHOST_PADH_NORTH, 0);
    CHECK_EQ(strcmp(inputhost_label(tu.ih, 0, INPUTHOST_ACTION(0)), "(none)") != 0, 1);
    // capture: the next pad press binds the action
    CHECK_EQ(inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(2), 2000), INPUTHOST_OK);
    btn(INPUTHOST_PADH_LSHOULDER, 1);
    btn(INPUTHOST_PADH_LSHOULDER, 0);
    InputhostCapture c = {sizeof c};
    CHECK_EQ(inputhost_capture_status(tu.ih, &c), INPUTHOST_OK);
    CHECK_EQ(c.state, INPUTHOST_CAPTURE_SET);
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(2), &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_LSHOULDER);
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, INPUTHOST_ACTION(2), 30), INPUTHOST_OK);
    InputhostActionInfo ai = {sizeof ai};
    CHECK_EQ(inputhost_action_info(tu.ih, 0, 2, &ai), INPUTHOST_OK);
    CHECK_EQ(strcmp(ai.id, "step"), 0);
    CHECK_EQ(ai.pad, INPUTHOST_PADH_LSHOULDER);
    CHECK_EQ(ai.key, 30);
    CHECK_EQ(ai.enabled, 1);
    CHECK_EQ(ai.control, INPUTHOST_ACTION(2));
    CHECK_EQ(inputhost_action_info(tu.ih, 0, 4, &ai), INPUTHOST_E_LIMIT);
    // ini: only the non-default bindings are written, and they read back
    Kv kv = {0};
    inputhost_config_save(tu.ih, kv_emit, &kv);
    int found = 0;
    for (int i = 0; i < kv.n; i++) {
        if (!strcmp(kv.k[i], "bind_pad_act_pick_up")) { found |= 1; CHECK_EQ(strcmp(kv.v[i], "north"), 0); }
        if (!strcmp(kv.k[i], "bind_pad_act_pick_north")) { found |= 2; CHECK_EQ(strcmp(kv.v[i], "dpad_up"), 0); }
        if (!strcmp(kv.k[i], "bind_pad_act_step")) found |= 4;
        if (!strcmp(kv.k[i], "bind_key_act_step")) found |= 8;
        CHECK(strcmp(kv.k[i], "bind_pad_act_other"));          // (default: not written)
    }
    CHECK_EQ(found, 15);
    tu_close();
    tu_open(0);
    declare();
    for (int i = 0; i < kv.n; i++) CHECK_EQ(inputhost_config_kv(tu.ih, kv.k[i], kv.v[i]), 1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "bind_pad_act_nosuch", "south"), 1);   // (ours, ignored)
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(0), &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_NORTH);
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, INPUTHOST_ACTION(2), &h), INPUTHOST_OK);
    CHECK_EQ(h, 30);
    CHECK_EQ(inputhost_bind_reset(tu.ih, 0, INPUTHOST_DEV_PAD), INPUTHOST_OK);   // reset: actions too
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(0), &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_DPAD_UP);
    tu_close();
}

static void t_actions_bad_args(void) {
    tu_open(0);
    InputhostActionDesc d = ACTS[0];
    d.id = "Bad-Id";
    CHECK_EQ(inputhost_actions_declare(tu.ih, &d, 1), INPUTHOST_E_INVALID);
    d = ACTS[0], d.group = 32;
    CHECK_EQ(inputhost_actions_declare(tu.ih, &d, 1), INPUTHOST_E_INVALID);
    d = ACTS[0], d.flags = 1u << 7;
    CHECK_EQ(inputhost_actions_declare(tu.ih, &d, 1), INPUTHOST_E_INVALID);
    d = ACTS[0], d.def_pad = INPUTHOST_PADH_COUNT;
    CHECK_EQ(inputhost_actions_declare(tu.ih, &d, 1), INPUTHOST_E_INVALID);
    d = ACTS[0], d.label = "a label that is far too long for a row";
    CHECK_EQ(inputhost_actions_declare(tu.ih, &d, 1), INPUTHOST_E_INVALID);
    d = ACTS[0], d.size = 4;
    CHECK_EQ(inputhost_actions_declare(tu.ih, &d, 1), INPUTHOST_E_INVALID);
    InputhostActionDesc two[2] = {ACTS[0], ACTS[0]};
    CHECK_EQ(inputhost_actions_declare(tu.ih, two, 2), INPUTHOST_E_INVALID);   // duplicate id
    CHECK_EQ(inputhost_actions_declare(tu.ih, ACTS, INPUTHOST_MAX_ACTIONS + 1), INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, 32, 1), INPUTHOST_E_INVALID);
    uint32_t p = 9, h = 9;
    CHECK_EQ(inputhost_action_poll(tu.ih, 8, &p, &h), INPUTHOST_E_NO_PLAYER);
    CHECK_EQ(p, 0);
    CHECK_EQ(h, 0);
    CHECK_EQ(inputhost_action_poll(NULL, 0, &p, &h), INPUTHOST_E_INVALID);
    int b = 0;                                                 // no action declared: an action control is unknown
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(0), &b), INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_actions_declare(tu.ih, NULL, 0), INPUTHOST_OK);   // (empty table)
    tu_close();
}

static void t_actions_none_change_nothing(void) {   // a port that declares no action: the game sees every control
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_GENERIC, "s1");
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 1), INPUTHOST_OK);   // (a group with no action)
    btn(INPUTHOST_PADH_DPAD_UP, 1);
    inputhost_fake_key(tu.fk, 15, 1), tu_frame(1);
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.buttons, INPUTHOST_BTN_DPAD_UP | INPUTHOST_BTN_NORTH);
    CHECK_EQ(pressed(NULL), 0);
    tu_close();
}

static void t_actions_screen_rows(void) {   // INPUTHOST_SCREEN_ACTIONS after a port's own rows: unbound, bindable, bits in order
    static const InputhostActionDesc T[] = {
        {sizeof(InputhostActionDesc), "warp", "Warp", INPUTHOST_PADH_WEST, 0, 0, G},
        INPUTHOST_SCREEN_ACTIONS(G),
    };
    const int k = 1;
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_GENERIC, "s1");
    CHECK_EQ(inputhost_actions_declare(tu.ih, T, 1 + INPUTHOST_SCREEN_ACTIONS_N), INPUTHOST_OK);
    CHECK_EQ(inputhost_action_group_enable(tu.ih, G, 1), INPUTHOST_OK);
    static const char *const ids[] = {"screen_toggle", "screen_cycle", "screen_peek"};
    for (int i = 0; i < INPUTHOST_SCREEN_ACTIONS_N; i++) {
        InputhostActionInfo in = {.size = sizeof in};
        CHECK_EQ(inputhost_action_info(tu.ih, 0, k + i, &in), INPUTHOST_OK);
        CHECK(!strcmp(in.id, ids[i]));
        CHECK_EQ(in.pad, -1);                                   // (unbound: the R3 / L3 hotkeys stay the default)
        CHECK_EQ(in.key, 0);
        CHECK(in.flags & INPUTHOST_ACT_WITHHOLD);
    }
    btn(INPUTHOST_PADH_RSTICK, 1), btn(INPUTHOST_PADH_RSTICK, 0);   // (nothing bound: R3 reaches the game, no action)
    CHECK_EQ(pressed(NULL), 0);
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(k + 0), INPUTHOST_PADH_BACK), INPUTHOST_OK);
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(k + 2), INPUTHOST_PADH_DPAD_DOWN), INPUTHOST_OK);
    btn(INPUTHOST_PADH_BACK, 1);
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_BACK));            // (withheld from the game)
    uint32_t held = 0, p = pressed(&held);
    CHECK_EQ(p >> k & 7u, 1u);                                  // GFXHOST_SCREEN_ACT_TOGGLE
    btn(INPUTHOST_PADH_BACK, 0);
    btn(INPUTHOST_PADH_DPAD_DOWN, 1);
    p = pressed(&held);
    CHECK_EQ(held >> k & 7u, 4u);                               // GFXHOST_SCREEN_ACT_PEEK, held
    btn(INPUTHOST_PADH_DPAD_DOWN, 0);
    (void)pressed(&held);
    CHECK_EQ(held >> k & 7u, 0u);
    tu_close();
}

static const th_case cases[] = {
    TH_CASE(t_actions_screen_rows, "CONTRACTS 1.8"),
    TH_CASE(t_actions_group_withhold, "CONTRACTS 1.8"),
    TH_CASE(t_actions_latch_and_repeat, "CONTRACTS 1.8"),
    TH_CASE(t_actions_rebind_ini_capture, "CONTRACTS 1.8"),
    TH_CASE(t_actions_bad_args, "CONTRACTS 1.8"),
    TH_CASE(t_actions_none_change_nothing, "CONTRACTS 1.8"),
};
TH_MAIN(cases)
