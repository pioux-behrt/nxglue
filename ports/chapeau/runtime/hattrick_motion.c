// Down throw on motion buttons (flawfix Brief F). The game picks a cap throw from its pre-input judge
// (PlayerJudgePreInputCapThrow::update): a swing of both hands at once (two motion sensors, a Joy-Con pair) gives a
// throw with a direction (type 4: up = dir y > 0, down = y < 0, spiral = |x| > |y|), read later by
// PlayerSpinCapAttack::setupAttackInfo. With one sensor (a Pro Controller, the one FullKey handle this port reports) a
// single-hand swing stays a plain throw (type 2 / 3) unless it is a spiral or points up: the game has no down throw
// on one sensor. With the player's "Motion on buttons" on, the flick-down button is that down throw, so a single-hand
// swing pointing down (|y| >= |x|, y < 0) is promoted the way the game promotes the up one: type 4, the throw
// direction = the swing's, the second pre-input timer = the first. Nothing changes with motion on buttons off.
// Judge fields (lifted code): +0x28 / +0x2c pre-input frames left (single / double), +0x30 type, +0x34 single-hand dir,
// +0x3c throw dir.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "rt.h"
#include "nxglue_port.h"
#include "inputhost.h"
#include "hattrick.h"
#include "hooks.h"
#include "nxglue_rt_hooks.h"

static GuestFn g_judge_update;

static bool motion_buttons_on(void) {
    InputhostSetting s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    return inputhost_setting_get(nxglue_port_inputhost(), "motion_buttons", &s) == INPUTHOST_OK && s.i;
}

static void judge_update(Cpu *c) {
    uint8_t *j = (uint8_t *)(uintptr_t)c->x[0];
    int32_t was = *(int32_t *)(j + 0x28);
    g_judge_update(c);
    int32_t left = *(int32_t *)(j + 0x28), type = *(int32_t *)(j + 0x30);
    if ((type != 2 && type != 3) || left <= (was > 0 ? was - 1 : 0)) return;   // (a single-hand swing this frame)
    float x = *(float *)(j + 0x34), y = *(float *)(j + 0x38);
    if (!(y < 0.0f) || fabsf(x) > fabsf(y) || !motion_buttons_on()) return;
    *(int32_t *)(j + 0x30) = 4;
    memset(j + 0x34, 0, 8);
    *(float *)(j + 0x3c) = x;
    *(float *)(j + 0x40) = y;
    *(int32_t *)(j + 0x2c) = left;
    if (ct_env("MOTION_TRACE")) LOG("[motion-trace] down throw: single-hand swing (%.2f, %.2f) promoted\n", x, y);
}

void hattrick_motion_boot(void) {
    static bool hooked;
    if (hooked) return;
    hooked = true;
    static const NxrtHookSite k_judge[] = {
        {.build_tag = GAME_ODYSSEY, .symbol = "_ZN27PlayerJudgePreInputCapThrow6updateEv", .fn = judge_update,
         .orig = &g_judge_update, .name = "PlayerJudgePreInputCapThrow::update (down throw on motion buttons)"},
    };
    if (!nxrt_hook_sites(k_judge, 1, "motion")) LOG("[motion] no down throw on motion buttons\n");
}
