// tools/ir-hooks/ir_hooks.c: a tiny harness that drives the three generic stand-in hooks together, the way a port
// would wire them (no game, no port: a made-up "pose selector" stand-in).
//   sys-host  syshost_irs.h: the camera seam. Default no camera; a provider; the mode notification from a port's
//             guest-function hook (syshost_irs_notify_mode) turns the stand-in on and off.
//   input-host port actions: three poses picked directly by d-pad directions or face buttons (six actions, one
//             group, WITHHOLD), on only while the camera mode runs.
//   gfx-host  HUD layers: the overlay is an opaque sink here (the harness has no GPU); the gfx-host test draws them.
// Exit 0 and "ir-hooks: ok" when every step checks. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syshost.h"
#include "syshost_irs.h"
#include "inputhost.h"
#include "inputhost_test.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- a minimal sys-host host table (no guest memory is touched by these calls)
static uint8_t arena[1 << 16];
static void h_log(void *c, int l, const char *m) { (void)c; if (l <= SYSHOST_LOG_WARN) printf("  syshost: %s\n", m); }
static void h_fatal(void *c, const char *m) { (void)c; printf("FATAL %s\n", m); exit(2); }
static void *h_alloc(void *c, uint64_t s, uint64_t a, uint64_t *g) { (void)c, (void)a; *g = 0x1000; return s <= sizeof arena ? arena : NULL; }
static void h_free(void *c, uint64_t g) { (void)c, (void)g; }
static void *h_g2h(void *c, uint64_t g, uint64_t s, int w) { (void)c, (void)w; return g >= 0x1000 && g + s <= 0x1000 + sizeof arena ? arena + (g - 0x1000) : NULL; }
static uint64_t now_ns;
static uint64_t i_now(void *c) { (void)c; return now_ns; }
static void i_log(void *c, int l, const char *m) { (void)c; if (l <= 1) printf("  inputhost: %s", m); }

// ---- the stand-in (what a port's own code would hold)
#define GROUP 1
enum { POSE_A, POSE_B, POSE_C };
static const int POSE_COUNT[3] = { 0, 5, 2 };   // made-up per-pose values the provider reports
typedef struct Stand {
    InputhostInstance *ih;
    int on;            // the camera mode runs (overlay shown, group on)
    int pose;
    int overlay_shows, overlay_hides;
} Stand;
static void st_mode(void *ctx, int npad, uint32_t kind, const void *cfg, uint32_t n) {
    (void)npad, (void)cfg, (void)n;
    Stand *s = (Stand *)ctx;
    int on = kind == SYSHOST_IRS_HAND;
    if (on == s->on) return;
    s->on = on;
    inputhost_action_group_enable(s->ih, GROUP, on);
    if (on) s->pose = POSE_A, s->overlay_shows++; else s->overlay_hides++;   // (a port: gfxhost_hud_layer_set / _fade)
}
static uint32_t st_state(void *ctx, int npad, uint32_t kind, void *out, uint32_t cap, uint64_t sn) {
    (void)npad, (void)kind, (void)sn;
    Stand *s = (Stand *)ctx;
    if (cap < 8) return 0;
    uint8_t *o = (uint8_t *)out;                    // a made-up record: five "raised" flags and the pose
    memset(o, 0, 8);
    for (int i = 0; i < POSE_COUNT[s->pose]; i++) o[i] = 1;
    o[5] = (uint8_t)s->pose;
    return 8;
}
static uint32_t st_status(void *ctx, int npad) { (void)ctx, (void)npad; return SYSHOST_IRS_AVAILABLE; }
static void st_frame(Stand *s) {                    // once per frame: the actions pick the pose
    uint32_t pressed = 0;
    inputhost_action_poll(s->ih, 0, &pressed, NULL);
    for (int a = 0; a < 6; a++) if (pressed >> a & 1) s->pose = a % 3;
}

static int raised(SyshostInstance *hh) {
    uint8_t rec[16];
    uint32_t n = 0;
    uint64_t sn = 0;
    syshost_irs_poll(hh, 0, rec, sizeof rec, &n, &sn);
    if (n != 8) return -1;
    int k = 0;
    for (int i = 0; i < 5; i++) k += rec[i];
    return k;
}
static void press(InputhostFake *fk, Stand *s, int code) {
    inputhost_fake_button(fk, 1, code, 1), now_ns += 16666667ull, inputhost_frame(s->ih, 0), st_frame(s);
    inputhost_fake_button(fk, 1, code, 0), now_ns += 16666667ull, inputhost_frame(s->ih, 0);
}
static uint32_t game_buttons(InputhostInstance *ih) {
    InputhostPlayerState p = { sizeof p };
    inputhost_player_state(ih, 0, &p);
    return p.buttons;
}

int main(void) {
    SyshostHost hh_host = { sizeof hh_host, NXGLUE_ABI, NULL, h_log, h_fatal, h_alloc, h_free, h_g2h };
    SyshostConfig hc = { sizeof hc, NXGLUE_ABI, &hh_host, SYSHOST_GUEST_LP64, 0, NULL };
    SyshostInstance *hh = NULL;
    CHECK(syshost_create(&hc, &hh) == SYSHOST_OK);
    InputhostHost ihh = { sizeof ihh, NXGLUE_ABI, NULL, i_log, i_now, NULL, NULL, NULL };
    InputhostConfig ic = { sizeof ic, NXGLUE_ABI, &ihh, NULL, 1, NULL, 0, 0, 0, 0 };
    InputhostInstance *ih = NULL;
    CHECK(inputhost_create(&ic, &ih) == INPUTHOST_OK);
    if (!hh || !ih) return 1;
    InputhostFake *fk = inputhost_fake_create(ih, NULL);
    InputhostFakePad pad = { sizeof pad, INPUTHOST_FAMILY_GENERIC, 0, 0, 1, 1, "Fake pad", "s1", NULL };
    CHECK(inputhost_fake_pad_add(fk, 1, &pad) != 0);

    // 1. defaults: no camera, nothing withheld
    CHECK(syshost_irs_status(hh, 0) == SYSHOST_IRS_UNSUPPORTED);
    CHECK(raised(hh) == -1);
    printf("step 1 default: no camera, no data\n");

    // 2. the port registers the stand-in: three poses on the d-pad and the face buttons, withheld in the mode
    Stand s = { ih, 0, 0, 0, 0 };
    static const InputhostActionDesc acts[6] = {
        { sizeof(InputhostActionDesc), "pose_a_dpad", "Pose A (d-pad)", INPUTHOST_PADH_DPAD_LEFT, 0, INPUTHOST_ACT_WITHHOLD, GROUP },
        { sizeof(InputhostActionDesc), "pose_b_dpad", "Pose B (d-pad)", INPUTHOST_PADH_DPAD_UP, 0, INPUTHOST_ACT_WITHHOLD, GROUP },
        { sizeof(InputhostActionDesc), "pose_c_dpad", "Pose C (d-pad)", INPUTHOST_PADH_DPAD_RIGHT, 0, INPUTHOST_ACT_WITHHOLD, GROUP },
        { sizeof(InputhostActionDesc), "pose_a_face", "Pose A (button)", INPUTHOST_PADH_WEST, 0, INPUTHOST_ACT_WITHHOLD, GROUP },
        { sizeof(InputhostActionDesc), "pose_b_face", "Pose B (button)", INPUTHOST_PADH_NORTH, 0, INPUTHOST_ACT_WITHHOLD, GROUP },
        { sizeof(InputhostActionDesc), "pose_c_face", "Pose C (button)", INPUTHOST_PADH_EAST, 0, INPUTHOST_ACT_WITHHOLD, GROUP },
    };
    CHECK(inputhost_actions_declare(ih, acts, 6) == INPUTHOST_OK);
    SyshostIrProvider p = { sizeof p, &s, st_status, st_mode, st_state };
    CHECK(syshost_irs_set_provider(hh, -1, &p) == SYSHOST_OK);
    inputhost_fake_button(fk, 1, INPUTHOST_PADH_DPAD_UP, 1), inputhost_frame(ih, 0);
    CHECK(game_buttons(ih) & INPUTHOST_BTN_DPAD_UP);            // mode off: the d-pad is the game's
    inputhost_fake_button(fk, 1, INPUTHOST_PADH_DPAD_UP, 0), inputhost_frame(ih, 0);
    printf("step 2 stand-in registered, mode off: controls reach the game\n");

    // 3. the game enters the mode (a port's guest-function hook reports it)
    uint8_t cfg[4] = { 1, 0, 0, 0 };
    CHECK(syshost_irs_notify_mode(hh, 0, SYSHOST_IRS_HAND, cfg, sizeof cfg) == SYSHOST_OK);
    CHECK(s.on == 1 && s.overlay_shows == 1);
    CHECK(raised(hh) == 0);                                     // starts at pose A
    static const struct { int code, count; const char *name; } steps[] = {
        { INPUTHOST_PADH_DPAD_UP, 5, "d-pad up" }, { INPUTHOST_PADH_DPAD_RIGHT, 2, "d-pad right" },
        { INPUTHOST_PADH_DPAD_LEFT, 0, "d-pad left" }, { INPUTHOST_PADH_NORTH, 5, "north" },
        { INPUTHOST_PADH_EAST, 2, "east" }, { INPUTHOST_PADH_WEST, 0, "west" },
    };
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        inputhost_fake_button(fk, 1, steps[i].code, 1), now_ns += 16666667ull, inputhost_frame(ih, 0);
        CHECK(!(game_buttons(ih) & (INPUTHOST_BTN_DPAD_UP | INPUTHOST_BTN_DPAD_LEFT | INPUTHOST_BTN_DPAD_RIGHT |
                                    INPUTHOST_BTN_NORTH | INPUTHOST_BTN_EAST | INPUTHOST_BTN_WEST)));   // withheld
        st_frame(&s);
        inputhost_fake_button(fk, 1, steps[i].code, 0), now_ns += 16666667ull, inputhost_frame(ih, 0);
        int k = raised(hh);
        CHECK(k == steps[i].count);
        printf("step 3 %-11s -> %d raised\n", steps[i].name, k);
    }
    uint64_t sns[5];
    uint32_t cnt = 0;
    uint8_t ring[5][8];
    CHECK(syshost_irs_states(hh, 0, ring, 8, 5, 0, sns, &cnt) == SYSHOST_OK && cnt == 5 && sns[0] > sns[1]);

    // 4. remap one action and check the new control picks the pose
    CHECK(inputhost_bind_set(ih, 0, INPUTHOST_DEV_PAD, INPUTHOST_ACTION(1), INPUTHOST_PADH_LSHOULDER) == INPUTHOST_OK);
    press(fk, &s, INPUTHOST_PADH_LSHOULDER);
    CHECK(raised(hh) == 5);
    printf("step 4 remapped pose B to the left shoulder: %d raised\n", 5);

    // 5. the game leaves the mode: overlay hides, the controls are the game's again
    CHECK(syshost_irs_notify_mode(hh, 0, SYSHOST_IRS_NONE, NULL, 0) == SYSHOST_OK);
    CHECK(s.on == 0 && s.overlay_hides == 1);
    inputhost_fake_button(fk, 1, INPUTHOST_PADH_DPAD_UP, 1), inputhost_frame(ih, 0);
    CHECK(game_buttons(ih) & INPUTHOST_BTN_DPAD_UP);
    CHECK(raised(hh) == -1);
    printf("step 5 mode off: overlay hidden, controls reach the game, no data\n");

    inputhost_fake_destroy(fk);
    inputhost_destroy(ih);
    syshost_destroy(hh);
    printf(fails ? "ir-hooks: FAILED (%d)\n" : "ir-hooks: ok\n", fails);
    return fails ? 1 : 0;
}
