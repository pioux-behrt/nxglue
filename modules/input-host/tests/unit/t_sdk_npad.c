// tests/unit/t_sdk_npad.c: the guest Npad layer (CONTRACTS 7 r7, src/guest/npad.c) on a fake instance, through a fake
// env whose guest addresses are host addresses (A64 form) or offsets into a 32-bit guest window (A32 form).
// SPDX-License-Identifier: MIT
#include <string.h>
#include "tu.h"
#include "guest/inputhost_sdk.h"

static void *id_g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx; (void)n; (void)w; return (void *)(uintptr_t)a; }
static uint8_t g_win[0x1000];   // the A32 guest window: guest address = offset (32-bit), host = g_win + offset
static void *win_g2h(void *ctx, uint64_t a, uint64_t n, int w) {
    (void)ctx; (void)w;
    return (a >= 0x100000000ull || a + n > sizeof g_win) ? NULL : g_win + a;
}
static NxSdkEnv env64, env32;
#define A(p) ((uint64_t)(uintptr_t)(p))
typedef void (*FnPP)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*FnPIP)(const NxSdkEnv *, uint64_t, int32_t, uint64_t);
typedef void (*FnI)(const NxSdkEnv *, int32_t);
typedef int32_t (*FnPr)(const NxSdkEnv *, uint64_t);
typedef void (*FnPPI)(const NxSdkEnv *, uint64_t, uint64_t, int32_t);
typedef int32_t (*FnPPr)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*FnV)(const NxSdkEnv *);
typedef int32_t (*FnPIPI)(const NxSdkEnv *, uint64_t, int32_t, uint64_t, int32_t);

#define M_STATE(T) "_ZN2nn3hid12GetNpadStateEPNS0_" T "ERKj"
#define M_STATES(T) "_ZN2nn3hid13GetNpadStatesEPNS0_" T "EiRKj"
#define M_SETSUP "_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"
#define M_GETSTYLE "_ZN2nn3hid15GetNpadStyleSetERKj"
#define M_BIND "_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE"
#define M_SETHOLD "_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE"
#define M_GETHOLD "_ZN2nn3hid18GetNpadJoyHoldTypeEv"
#define M_SHOW "_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"
#define M_SHOW1 "_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE"
#define M_STRAP "_ZN2nn3hid24ShowControllerStrapGuideEv"
#define M_VHANDLES "_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"
#define M_VINFO "_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE"
#define M_VSEND "_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"
#define M_VSENDN "_ZN2nn3hid19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi"
#define TYPES_X(F) F("16NpadFullKeyState"), F("16NpadJoyDualState"), F("16NpadJoyLeftState"), \
                   F("17NpadJoyRightState"), F("17NpadHandheldState")
static const char *const ST[5] = {TYPES_X(M_STATE)};     // FullKey, JoyDual, JoyLeft, JoyRight, Handheld
static const char *const STS[5] = {TYPES_X(M_STATES)};

// the port's hooks, recorded
static struct { int binds, signals[64], last_clear; uint64_t last_event; int on_state; int fail_bind; } hk;
static int sig_slot(uint32_t id) { return id < 8 ? (int)id : id == 0x20 ? 8 : 9; }
static int hk_bind(void *ctx, const NxSdkEnv *e, uint32_t id, uint64_t ev, uint32_t clear) {
    (void)ctx; (void)e; (void)id;
    if (hk.fail_bind) return -1;
    hk.binds++, hk.last_event = ev, hk.last_clear = (int)clear;
    return 0;
}
static void hk_signal(void *ctx, uint32_t id) { (void)ctx; hk.signals[sig_slot(id)]++; }
static void hk_on_state(void *ctx, uint32_t id, uint64_t a) { (void)ctx; (void)id; (void)a; hk.on_state++; }
static void hk_log(void *ctx, const char *line) { (void)ctx; tu_log(NULL, 0, line); }

static void open_npad(void) {
    (void)tu_rumble;   // (tu.h helper not used here)
    tu_open(1);
    memset(&hk, 0, sizeof hk);
    inputhost_guest_npad_reset();
    InputhostGuestHost h = {sizeof h, NULL, tu.ih, hk_bind, hk_signal, hk_on_state, hk_log};
    CHECK_EQ(inputhost_guest_set_host(&h), 0);
    env64 = (NxSdkEnv){sizeof(NxSdkEnv), NULL, id_g2h, NULL, tu.ih};
    env32 = (NxSdkEnv){sizeof(NxSdkEnv), NULL, win_g2h, NULL, NULL};   // (lib NULL: the host's instance)
}
static void close_npad(void) { inputhost_guest_set_host(NULL); inputhost_guest_npad_reset(); tu_close(); }
static NxSdkFn row(const char *m) { NxSdkFn f = inputhost_sdk_row(m); CHECKF(f != NULL, "no row %s", m); return f; }
static uint32_t style_of(uint32_t id) { return (uint32_t)((FnPr)row(M_GETSTYLE))(&env64, A(&id)); }
static void set_mask(uint32_t m) { ((FnI)row(M_SETSUP))(&env64, (int32_t)m); }
static void get_state(const char *type, uint32_t id, uint8_t st[0x30]) {
    memset(st, 0xAB, 0x30);
    ((FnPP)row(type))(&env64, A(st), A(&id));
}
static uint64_t u64at(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static int32_t s32at(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }

// 0x28 bytes, a fresh sampling number per call, buttons / sticks / connected from player 0; another id zero; guard
// bytes untouched; every style type the same state (M2)
static void t_npad_state_layout(void) {
    open_npad();
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);    // A (control 0)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_START, 1);   // Plus (control 10)
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);
    tu_frame(1);
    InputhostPlayerState ps = tu_st();
    uint8_t s[0x30], s2[0x30];
    for (int t = 0; t < 5; t++) {
        get_state(ST[t], 0, s);
        CHECK(u64at(s) >= 1);
        uint64_t b = u64at(s + 8);
        CHECKF((b & 0xFFFF) == 0x401, "type %d buttons %#llx", t, (unsigned long long)b);
        CHECK(b & 1ull << 18);   // left stick right as a button
        CHECK_EQ(s32at(s + 16), ps.lx);
        CHECK_EQ(s32at(s + 20), ps.ly);
        CHECK_EQ(s32at(s + 32), 1);
        CHECK_EQ(s32at(s + 36), 0);
        for (int i = 0x28; i < 0x30; i++) CHECK(s[i] == 0xAB);
        get_state(ST[t], 0, s2);
        CHECK_EQ(u64at(s2), u64at(s) + 1);
    }
    // frozen vector: the ports' current output for "A + Plus held, sticks at rest" (bytes 8..0x28)
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 0);
    tu_frame(1);
    get_state(ST[0], 0, s);
    static const uint8_t frozen[0x20] = {0x01, 0x04, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                         0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    CHECK(memcmp(s + 8, frozen, sizeof frozen) == 0);
    get_state(ST[0], 3, s);   // player 4: not connected (M3), zero but the sampling number
    for (int i = 8; i < 0x28; i++) CHECK(s[i] == 0);
    get_state(ST[4], 0x20, s);   // Handheld id: empty while the answer is Pro
    CHECK_EQ(s32at(s + 32), 0);
    CHECK(hk.on_state > 0);
    ((FnPP)row(ST[0]))(&env64, 0, 0);   // (unmapped: nothing written, no crash)
    close_npad();
}

static void t_npad_states_newest_only(void) {
    open_npad();
    uint8_t s[0x30 * 16];
    uint32_t id = 0;
    FnPIP f = (FnPIP)row(STS[0]);
    memset(s, 0xAB, sizeof s);
    CHECK_EQ(f(&env64, A(s), 0, A(&id)), 0);
    CHECK(s[0] == 0xAB);
    CHECK_EQ(f(&env64, A(s), 1, A(&id)), 1);
    CHECK_EQ(s32at(s + 32), 1);
    memset(s, 0xAB, sizeof s);
    CHECK_EQ(f(&env64, A(s), 16, A(&id)), 1);
    CHECK(s[0x28] == 0xAB);   // only the newest
    for (int t = 1; t < 5; t++) CHECK(inputhost_sdk_row(STS[t]) != NULL);
    close_npad();
}

static void t_style_follows_mask(void) {
    open_npad();
    uint32_t m;
    CHECK_EQ(inputhost_guest_npad_style_mask(&m), 0);
    CHECK_EQ(m, 0x1fu);
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_FULLKEY);   // never set: Pro (as every port answered)
    CHECK_EQ(style_of(1), 0u);                       // player 2: not connected
    set_mask(0x1f);
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_FULLKEY);
    set_mask(0x18);   // JoyLeft | JoyRight (a two-player path seen in the census): never Pro
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_JOYLEFT);
    CHECK(tu_logged("accepts no Pro controller"));
    set_mask(0x10);
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_JOYRIGHT);
    set_mask(0x1a);   // Handheld | JoyLeft | JoyRight, an external pad: a single Joy-Con
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_JOYLEFT);
    CHECK_EQ(style_of(0x20), 0u);
    set_mask(0x5a);
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_JOYLEFT);
    set_mask(0x1b);
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_FULLKEY);
    set_mask(0x1c);
    CHECK_EQ(style_of(0), INPUTHOST_NPAD_JOYDUAL);
    set_mask(0x02);   // Handheld only: answered on id 0x20, No1 empty
    CHECK_EQ(style_of(0), 0u);
    CHECK_EQ(style_of(0x20), INPUTHOST_NPAD_HANDHELD);
    uint8_t s[0x30];
    get_state(ST[4], 0x20, s);
    CHECK_EQ(s32at(s + 32), 1);
    set_mask(0x20);   // a style we do not answer (GameCube)
    CHECK_EQ(style_of(0), 0u);
    set_mask(0);
    CHECK_EQ(style_of(0), 0u);
    CHECK_EQ(inputhost_guest_npad_style_mask(&m), 1);
    CHECK_EQ(m, 0u);
    CHECK_EQ(style_of(0x10), 0u);   // NpadId Other: none
    // the machine's own controls prefer Handheld when Pro is out
    inputhost_guest_npad_reset();
    InputhostFakePad bp = {sizeof bp, INPUTHOST_FAMILY_HANDHELD_BUILTIN, 0, INPUTHOST_DEVF_BUILTIN, 0x1234, 1, "Built-in", "b", NULL};
    CHECK(inputhost_fake_pad_add(tu.fk, 7, &bp));
    inputhost_fake_button(tu.fk, 7, INPUTHOST_PADH_EAST, 1);
    tu_frame(1);
    if (tu_st().builtin) {
        set_mask(0x1a);
        CHECK_EQ(style_of(0x20), INPUTHOST_NPAD_HANDHELD);
        CHECK_EQ(style_of(0), 0u);
        set_mask(0x1b);
        CHECK_EQ(style_of(0), INPUTHOST_NPAD_FULLKEY);
    } else CHECKF(0, "the built-in fake pad did not drive player 1");
    close_npad();
}

static void t_style_event_on_change(void) {
    open_npad();
    uint32_t id = 0;
    uint64_t ev = 0x5000;
    ((FnPPI)row(M_BIND))(&env64, A(&id), ev, 1);
    CHECK_EQ(hk.binds, 1);
    CHECK_EQ(hk.last_event, ev);
    CHECK_EQ(hk.last_clear, 1);
    CHECK_EQ(hk.signals[0], 1);   // once at bind
    set_mask(0x1f);               // (the never-set mask was the same five: still a change, recorded)
    int after_first = hk.signals[0];
    set_mask(0x1f);
    CHECK_EQ(hk.signals[0], after_first);   // the same mask: no signal
    set_mask(0x18);
    CHECK_EQ(hk.signals[0], after_first + 1);   // a new mask: one signal
    CHECK_EQ(hk.signals[1], 0);                 // (an unbound id never)
    style_of(0);
    CHECK_EQ(hk.signals[0], after_first + 1);   // polling an unchanged answer: no signal
    // hotplug on player 2 (bound): connected -> its answer changes -> one signal; the call and a poll agree
    uint32_t id1 = 1;
    ((FnPPI)row(M_BIND))(&env64, A(&id1), ev + 0x100, 0);
    CHECK_EQ(hk.signals[1], 1);
    inputhost_guest_style_changed(tu.ih);
    CHECK_EQ(hk.signals[1], 1);   // nothing changed
    // player 1's answer changes when the game's handheld mask meets the machine's own controls (a pad swap)
    set_mask(0x1a);
    int s0 = hk.signals[0];
    InputhostFakePad bp = {sizeof bp, INPUTHOST_FAMILY_HANDHELD_BUILTIN, 0, INPUTHOST_DEVF_BUILTIN, 0x1234, 1, "Built-in", "b", NULL};
    CHECK(inputhost_fake_pad_add(tu.fk, 7, &bp));
    inputhost_fake_button(tu.fk, 7, INPUTHOST_PADH_EAST, 1);
    tu_frame(1);
    inputhost_guest_style_changed(tu.ih);
    CHECK_EQ(hk.signals[0], s0 + (tu_st().builtin ? 1 : 0));   // JoyLeft -> none on No1 (Handheld moved to 0x20)
    inputhost_guest_style_changed(tu.ih);
    CHECK_EQ(hk.signals[0], s0 + (tu_st().builtin ? 1 : 0));   // once
    // no bind hook: the row binds nothing, no crash
    hk.fail_bind = 1;
    uint32_t id2 = 2;
    ((FnPPI)row(M_BIND))(&env64, A(&id2), ev, 0);
    CHECK_EQ(hk.signals[2], 0);
    // hold type round trip
    ((FnI)row(M_SETHOLD))(&env64, 1);
    CHECK_EQ(((FnV)row(M_GETHOLD))(&env64), 1);
    CHECK_EQ(inputhost_guest_npad_hold(), 1u);
    close_npad();
}

// both overloads, A64 (host addresses) and A32 (32-bit guest window, lib from the host): one player, id No1
static void t_show_controller_support(void) {
    open_npad();
    uint8_t out[16], arg[0x40] = {0};
    memset(out, 0xAB, sizeof out);
    CHECK_EQ(((FnPPr)row(M_SHOW))(&env64, A(out), A(arg)), 0);
    CHECK_EQ(out[0], 1);
    CHECK_EQ(s32at(out + 4), 0);
    CHECK(out[8] == 0xAB);
    memset(g_win, 0xAB, sizeof g_win);
    CHECK_EQ(((FnPPr)row(M_SHOW))(&env32, 0x100, 0x200), 0);
    CHECK_EQ(g_win[0x100], 1);
    CHECK_EQ(((FnPr)row(M_SHOW1))(&env32, 0x200), 0);
    CHECK_EQ(((int32_t (*)(const NxSdkEnv *))row(M_STRAP))(&env64), 0);   // no applet: answered at once
    // A32 state and style through the window
    uint32_t zero = 0;
    memcpy(g_win + 0x300, &zero, 4);
    ((FnPP)row(ST[0]))(&env32, 0x400, 0x300);
    CHECK_EQ(s32at(g_win + 0x400 + 32), 1);
    CHECK_EQ(((FnPr)row(M_GETSTYLE))(&env32, 0x300), (int32_t)INPUTHOST_NPAD_FULLKEY);
    ((FnPP)row(ST[0]))(&env32, 0xFFFFF000ull, 0x300);   // (outside the window: nothing)
    close_npad();
}

// policy multi (r8): the count is the players with a pad, clamped to the arg's min / max; players 2+ answer FullKey
// with their own pad, and a vibration handle of No2 drives player 2's pad
static void t_show_controller_support_multi(void) {
    setenv("NXGLUE_PLAYERS", "multi", 1);
    (void)tu_rumble;
    tu_open_cfg(1, 0, 4, "P_");
    unsetenv("NXGLUE_PLAYERS");
    memset(&hk, 0, sizeof hk);
    inputhost_guest_npad_reset();
    InputhostGuestHost h = {sizeof h, NULL, tu.ih, hk_bind, hk_signal, hk_on_state, hk_log};
    CHECK_EQ(inputhost_guest_set_host(&h), 0);
    env64 = (NxSdkEnv){sizeof(NxSdkEnv), NULL, id_g2h, NULL, tu.ih};
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    uint8_t out[8], arg[0x40] = {0};
    arg[0] = 1, arg[1] = 4;
    CHECK_EQ(((FnPPr)row(M_SHOW))(&env64, A(out), A(arg)), 0);
    CHECK_EQ(out[0], 2);
    arg[0] = 3;
    ((FnPPr)row(M_SHOW))(&env64, A(out), A(arg));
    CHECK_EQ(out[0], 3);
    arg[0] = 1, arg[1] = 1;
    ((FnPPr)row(M_SHOW))(&env64, A(out), A(arg));
    CHECK_EQ(out[0], 1);
    CHECK_EQ(style_of(1), INPUTHOST_NPAD_FULLKEY);   // (player 2 has a pad)
    CHECK_EQ(style_of(2), 0u);                       // (player 3 has none)
    inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_EAST, 1);
    uint8_t st[0x30];
    get_state(ST[0], 1, st);
    CHECK(u64at(st + 8) & 1);                        // (No2: A, from pad 2)
    get_state(ST[0], 0, st);
    CHECK_EQ(u64at(st + 8), 0u);
    float v[4] = {0.5f, 160.0f, 0.5f, 320.0f};
    uint32_t h2 = 0x03000100u;
    ((FnPP)row(M_VSEND))(&env64, A(&h2), A(v));
    CHECK_EQ(tu.last_pad, 2);
    close_npad();
}

static void t_vibration_handles(void) {
    open_npad();
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_frame(1);
    uint32_t h[4] = {0, 0, 0xEE, 0xEE}, id = 0;
    FnPIPI f = (FnPIPI)row(M_VHANDLES);
    CHECK_EQ(f(&env64, A(h), 4, A(&id), 1), 2);   // clamped to 2
    CHECK_EQ(h[0], 0x03000000u);
    CHECK_EQ(h[1], 0x03000001u);
    CHECK_EQ(h[2], 0xEEu);
    id = 2;
    CHECK_EQ(f(&env64, A(h), 1, A(&id), 1), 1);
    CHECK_EQ(h[0], 0x03000200u);
    CHECK_EQ(f(&env64, A(h), -1, A(&id), 1), 0);
    uint32_t info[2], hr = 0x03000001u;
    ((FnPP)row(M_VINFO))(&env64, A(info), A(&hr));
    CHECK_EQ(info[0], 1u);
    CHECK_EQ(info[1], 1u);
    ((FnPP)row("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE"))(&env64, A(&hr), 0);
    float v[4] = {0.5f, 160.0f, 0.5f, 320.0f};
    uint32_t hl = 0x03000000u;
    int r0 = tu.rumbles;
    ((FnPP)row(M_VSEND))(&env64, A(&hl), A(v));
    CHECK(tu.rumbles > r0);
    CHECK(tu.last_lo > 0);
    CHECK(tu_logged("first vibration from the game"));
    tu.now += 300000000ull;
    float vz[8] = {0};
    uint32_t hs[2] = {0x03000000u, 0x03000001u};
    ((FnPPI)row(M_VSENDN))(&env64, A(hs), A(vz), 2);   // (a stop for both actuators)
    // the port's hid service path
    tu.now += 300000000ull;
    int r1 = tu.rumbles;
    inputhost_guest_vibration(NULL, 0x03000000u, 0.8f, 0.0f);
    CHECK(tu.rumbles > r1);
    close_npad();
}

// ---- six-axis rows (proposal 20261202-virtual-motion)
#define SIXH "RKNS0_19SixAxisSensorHandleE"
#define M_SIXHANDLES "_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"
#define M_SIXSTATE "_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateE" SIXH
#define M_SIXSTATES "_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEi" SIXH
#define M_SIXREST "_ZN2nn3hid21IsSixAxisSensorAtRestE" SIXH
static float f32at(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static void t_sixaxis_rows(void) {
    open_npad();
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    uint32_t id = 0, h[4] = {0};
    CHECK_EQ(((FnPIPI)row(M_SIXHANDLES))(&env64, A(h), 4, A(&id), (int32_t)INPUTHOST_NPAD_JOYDUAL), 2);
    CHECK_EQ(h[0], 0x00000005u);
    CHECK_EQ(h[1], 0x00010005u);
    CHECK_EQ(((FnPIPI)row(M_SIXHANDLES))(&env64, A(h), 4, A(&id), (int32_t)INPUTHOST_NPAD_JOYLEFT), 1);
    CHECK_EQ(h[0], 0x00000006u);
    uint8_t st[4 * 0x60 + 8];
    tu.now += 5000000ull;
    ((FnPP)row(M_SIXSTATE))(&env64, A(st), A(&h[0]));   // (the history starts at the first read)
    tu.now += 20000000ull;
    memset(st, 0xAB, sizeof st);
    CHECK_EQ(((FnPIP)row(M_SIXSTATES))(&env64, A(st), 4, A(&h[0])), 4);
    CHECK(u64at(st + 8) > u64at(st + 0x60 + 8));   // newest first
    CHECK(f32at(st + 0x18) == -1.0f && f32at(st + 0x1C) == 0   /* HID gravity frame: -1 G on z flat */ && f32at(st + 0x34) == 1.0f && s32at(st + 0x58) == 1);
    for (int i = 4 * 0x60; i < (int)sizeof st; i++) CHECK(st[i] == 0xAB);
    ((FnPP)row(M_SIXSTATE))(&env64, A(st), A(&h[0]));
    CHECK(s32at(st + 0x58) == 1 && f32at(st + 0x18) == -1.0f);
    CHECK_EQ(((FnPr)row(M_SIXREST))(&env64, A(&h[0])), 1);
    // a flick on a button (motion_buttons): the game's state turns and is not at rest
    inputhost_setting_set(tu.ih, "motion_buttons", "1", INPUTHOST_ORIGIN_PORT);
    inputhost_setting_set(tu.ih, "motion_flick_forward", "a", INPUTHOST_ORIGIN_PORT);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    tu_frame(1);
    tu.now += 50000000ull;
    ((FnPP)row(M_SIXSTATE))(&env64, A(st), A(&h[1]));
    CHECK(f32at(st + 0x1C) < -1.0f && f32at(st + 0x14) < -1.0f);   // (HID frame: the push forward reads as -y)
    CHECK_EQ(((FnPr)row(M_SIXREST))(&env64, A(&h[1])), 0);
    CHECK(tu_logged("six-axis: the game reads motion"));
    // another player's handle (not connected, M3): no samples
    uint32_t h5 = 0x00000403u;
    CHECK_EQ(((FnPIP)row(M_SIXSTATES))(&env64, A(st), 4, A(&h5)), 0);
    close_npad();
}

// ---- the console's own sensor (proposal 20261206-sdkrow-hid-motion): every row present, docked answers, nothing written
#define M_SEVEN(x) "_ZN2nn3hid" x
static void t_sevensixaxis_rows(void) {
    open_npad();
    typedef int32_t (*FnV)(const NxSdkEnv *);
    typedef int32_t (*FnPL)(const NxSdkEnv *, uint64_t, uint64_t);
    typedef int32_t (*FnPI)(const NxSdkEnv *, uint64_t, int32_t);
    uint8_t work[64], st[0x60];
    memset(st, 0xAB, sizeof st);
    CHECK_EQ(((FnPL)row(M_SEVEN("28InitializeSevenSixAxisSensorEPvm")))(&env64, A(work), sizeof work), 0);
    CHECK_EQ(((FnV)row(M_SEVEN("23StartSevenSixAxisSensorEv")))(&env64), 0);
    CHECK_EQ(((FnV)row(M_SEVEN("32ResetSevenSixAxisSensorTimestampEv")))(&env64), 0);
    CHECK_EQ(((FnV)row(M_SEVEN("26IsSevenSixAxisSensorAtRestEv")))(&env64), 1);
    CHECK_EQ(((FnPI)row(M_SEVEN("27GetSevenSixAxisSensorStatesEPNS0_23SevenSixAxisSensorStateEi")))(&env64, A(st), 1), 0);
    for (int i = 0; i < (int)sizeof st; i++) CHECK(st[i] == 0xAB);
    CHECK_EQ(((FnV)row(M_SEVEN("22StopSevenSixAxisSensorEv")))(&env64), 0);
    uint32_t n = 0, fam = 0;
    const NxSdkRow *r = inputhost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) fam += !strcmp(r[i].family, "hid.sevensixaxis") && r[i].tier == NX_SDK_L1;
    CHECK_EQ(fam, 6u);
    close_npad();
}

// ---- six-axis control rows (coverage 12-15): start / stop do nothing, fusion and the zero-drift mode keep the
// game's last choice (the mode read through the guest reference, A64 and A32), reset gives Standard (1) back;
// inputhost_guest_npad_style answers as GetNpadStyleSet
#define M_SIXCTL(x) "_ZN2nn3hid" x SIXH
static void t_sixaxis_control_rows(void) {
    open_npad();
    typedef void (*FnP)(const NxSdkEnv *, uint64_t);
    typedef void (*FnPI)(const NxSdkEnv *, uint64_t, int32_t);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    uint32_t h = 0x00000005u;
    ((FnP)row(M_SIXCTL("18StartSixAxisSensorE")))(&env64, A(&h));
    ((FnP)row(M_SIXCTL("17StopSixAxisSensorE")))(&env64, A(&h));
    FnPr fused = (FnPr)row(M_SIXCTL("28IsSixAxisSensorFusionEnabledE"));
    FnPI fuse = (FnPI)row(M_SIXCTL("25EnableSixAxisSensorFusionE") "b");
    CHECK_EQ(fused(&env64, A(&h)), 1);
    fuse(&env64, A(&h), 0);
    CHECK_EQ(fused(&env64, A(&h)), 0);
    fuse(&env64, A(&h), 2);
    CHECK_EQ(fused(&env64, A(&h)), 1);
    FnPr drift = (FnPr)row(M_SIXCTL("25GetGyroscopeZeroDriftModeE"));
    FnPP set_drift = (FnPP)row(M_SIXCTL("25SetGyroscopeZeroDriftModeE") "RKNS0_22GyroscopeZeroDriftModeE");
    CHECK_EQ(drift(&env64, A(&h)), 1);
    uint32_t mode = 2;   // Tight
    set_drift(&env64, A(&h), A(&mode));
    CHECK_EQ(drift(&env64, A(&h)), 2);
    uint32_t m32 = 0;
    memcpy(g_win + 0x40, &m32, 4);   // Loose, through the 32-bit window
    set_drift(&env32, 0x10, 0x40);
    CHECK_EQ(drift(&env32, 0x10), 0);
    set_drift(&env32, 0x10, 0xFFFFFF00u);   // (unreadable: unchanged)
    CHECK_EQ(drift(&env64, A(&h)), 0);
    ((FnP)row(M_SIXCTL("27ResetGyroscopeZeroDriftModeE")))(&env64, A(&h));
    CHECK_EQ(drift(&env64, A(&h)), 1);
    CHECK_EQ(inputhost_guest_npad_style(NULL, 0), style_of(0));
    CHECK_EQ(inputhost_guest_npad_style(tu.ih, 0), INPUTHOST_NPAD_FULLKEY);
    CHECK_EQ(inputhost_guest_npad_style(tu.ih, 0x10), 0u);   // (Other: no slot)
    close_npad();
}

static const th_case cases[] = {
    TH_CASE(t_npad_state_layout, "CONTRACTS 7 r7"),
    TH_CASE(t_npad_states_newest_only, "CONTRACTS 7 r7"),
    TH_CASE(t_style_follows_mask, "CONTRACTS 7 r7"),
    TH_CASE(t_style_event_on_change, "CONTRACTS 7 r7"),
    TH_CASE(t_show_controller_support, "CONTRACTS 7 r7"),
    TH_CASE(t_show_controller_support_multi, "CONTRACTS 7 r7, 3 r8"),
    TH_CASE(t_vibration_handles, "CONTRACTS 7 r7"),
    TH_CASE(t_sixaxis_rows, "proposal 20261202-virtual-motion"),
    TH_CASE(t_sevensixaxis_rows, "proposal 20261206-sdkrow-hid-motion"),
    TH_CASE(t_sixaxis_control_rows, "proposal 20261202-virtual-motion"),
};
TH_MAIN(cases)
