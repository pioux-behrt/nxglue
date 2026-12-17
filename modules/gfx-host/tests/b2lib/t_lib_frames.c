// White-box tests of frames (src/api/frames.c) without the core: the recorded / executed moments
// called directly, as the C0 bridge's hooks call them. A recorded present copies the plain setters' state as of its
// setter number, and the frame uses that copy when it executes; FIXED pacing waits from the previous executed frame.
// The black-box side (through the scripted guest) is tests/b2/t_setters.c.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static GfxhostPresentState filter(uint32_t f) {
    GfxhostPresentState s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    s.set = GFXHOST_PRESENT_FILTER;
    s.filter = f;
    return s;
}

static void t_lib_frames_state_per_present(void) {   // CONTRACTS §1.6: a plain setter applies at the next recorded present
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostOut o;
    EXPECT_EQ(gfxhost__frame_pace(inst, &o), 0);              // nothing pending: the defaults
    EXPECT_EQ(o.filter, GFXHOST_FILTER_LINEAR);
    EXPECT_EQ(o.pacing.policy, GFXHOST_PACE_TRUTHFUL);
    EXPECT_EQ(o.scale.mode, GFXHOST_SCALE_MATCH);
    EXPECT(o.crop[2] == 1.0f && o.crop[3] == 1.0f);
    GfxhostPresentState s = filter(GFXHOST_FILTER_NEAREST);
    CHECK_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    gfxhost__frame_recorded(inst);                             // present 1: NEAREST
    s = filter(GFXHOST_FILTER_LINEAR);
    s.set |= GFXHOST_PRESENT_CROP;
    s.crop[0] = 0.25f, s.crop[1] = 0.0f, s.crop[2] = 0.5f, s.crop[3] = 1.0f;
    CHECK_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    GfxhostRenderScale rs = { .size = sizeof rs, .mode = GFXHOST_SCALE_FIXED, .width = 320, .height = 180 };
    CHECK_RES(gfxhost_set_render_scale(inst, &rs), GFXHOST_OK);
    gfxhost__frame_recorded(inst);                             // present 2: LINEAR, the crop, the scale
    s = filter(GFXHOST_FILTER_NEAREST);
    s.set = GFXHOST_PRESENT_ROTATION;                          // (only ROTATION selected: the filter stays)
    s.rotation = GFXHOST_ROTATE_90;
    CHECK_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);      // after present 2: not in it
    CHECK_EQ(gfxhost__frame_pace(inst, &o), 1);
    EXPECT_EQ(o.filter, GFXHOST_FILTER_NEAREST);
    EXPECT(o.crop[0] == 0.0f && o.crop[2] == 1.0f);
    gfxhost__frame_executed(inst, 0);
    CHECK_EQ(gfxhost__frame_pace(inst, &o), 1);
    EXPECT_EQ(o.filter, GFXHOST_FILTER_LINEAR);
    EXPECT(o.crop[0] == 0.25f && o.crop[2] == 0.5f);
    EXPECT_EQ(o.scale.mode, GFXHOST_SCALE_FIXED);
    EXPECT_EQ(o.scale.width, 320);
    EXPECT_EQ(o.rotation, GFXHOST_ROTATE_0);
    gfxhost__frame_executed(inst, 0);
    pthread_mutex_lock(&inst->lock);
    EXPECT_EQ(inst->out.rotation, GFXHOST_ROTATE_90);         // the instance's state has it, for present 3
    EXPECT_EQ(inst->out.filter, GFXHOST_FILTER_LINEAR);
    pthread_mutex_unlock(&inst->lock);
    b2_destroy(&e);
}

// CONTRACTS §1.6 r12 FIXED: every target_interval_ns, or every display_ticks refreshes (no display: the nominal 60 Hz,
// D20), from the previous executed frame; TRUTHFUL with no display doesn't wait
static uint64_t interval_of(GfxhostInstance *inst, uint64_t serial) {
    GfxhostFrameRecord r = { .size = sizeof r };
    CHECK_RES(gfxhost_stats(inst, serial, &r), GFXHOST_OK);
    return r.present_interval_ns;
}
static void run_one(GfxhostInstance *inst) {
    gfxhost__frame_recorded(inst);
    gfxhost__frame_pace(inst, NULL);
    gfxhost__frame_executed(inst, 0);
}
static void t_lib_frames_fixed_pacing(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostPacing p = { .size = sizeof p, .policy = GFXHOST_PACE_FIXED, .target_interval_ns = 30000000 };
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    for (int i = 0; i < 3; i++) run_one(inst);
    EXPECT(interval_of(inst, 2) >= 30000000);
    EXPECT(interval_of(inst, 3) >= 30000000);
    p.display_ticks = 2;                                       // two refreshes: target_interval_ns ignored
    p.target_interval_ns = 1;
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    run_one(inst);
    EXPECT(interval_of(inst, 4) >= 2 * GFXHOST__NOMINAL_REFRESH_NS);
    p.policy = GFXHOST_PACE_TRUTHFUL;
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    run_one(inst);
    EXPECT(interval_of(inst, 5) < 2 * GFXHOST__NOMINAL_REFRESH_NS);   // (no wait: well under two refreshes)
    b2_destroy(&e);
}

static void t_lib_frames_scale_compute(void) {   // D26: the three modes against the guest size and the output
    float x = 0, y = 0;
    GfxhostRenderScale m = { .size = sizeof m, .mode = GFXHOST_SCALE_MATCH };
    EXPECT_EQ(gfxhost__scale_compute(&m, 1280, 720, 0, 0, &x, &y), 0);       // no output: the game's size
    EXPECT(x == 1.0f && y == 1.0f);
    gfxhost__scale_compute(&m, 1280, 720, 2560, 1600, &x, &y);               // fitted, the shape kept
    EXPECT(x == 2.0f && y == 2.0f);
    GfxhostRenderScale f = { .size = sizeof f, .mode = GFXHOST_SCALE_FIXED, .width = 1920, .height = 1080 };
    gfxhost__scale_compute(&f, 1280, 720, 0, 0, &x, &y);
    EXPECT(x == 1.5f && y == 1.5f);
    GfxhostRenderScale k = { .size = sizeof k, .mode = GFXHOST_SCALE_FACTOR, .factor = 0.5f };
    gfxhost__scale_compute(&k, 1280, 720, 4000, 4000, &x, &y);               // FACTOR ignores the output
    EXPECT(x == 0.5f && y == 0.5f);
    k.factor = 40.0f;                                                         // past 16 and 16384 pixels: clamped
    EXPECT_EQ(gfxhost__scale_compute(&k, 1920, 1080, 0, 0, &x, &y), 1);
    EXPECT(x * 1920.0f <= 16384.0f && y <= 16.0f);
    k.factor = 0.001f;
    EXPECT_EQ(gfxhost__scale_compute(&k, 1920, 1080, 0, 0, &x, &y), 1);
    EXPECT(x == 1.0f / 16.0f);
    EXPECT_EQ(gfxhost__scale_compute(&k, 0, 1080, 0, 0, &x, &y), 0);         // (no size: 1)
    EXPECT(x == 1.0f);
}

static const th_case cases[] = {
    TH_CASE(t_lib_frames_scale_compute, "CONTRACTS §1.6 set_render_scale modes; "),
    TH_CASE(t_lib_frames_state_per_present, "CONTRACTS §1.6 setters at the next recorded present; "),
    TH_CASE(t_lib_frames_fixed_pacing, "CONTRACTS §1.6 r12 FIXED, display_ticks; "),
};
TH_MAIN(cases)
