// B2: the typed setters and markers: their results, and the instance-wide setter sequence counter.
// (B2: live options as typed calls), F6.14 / N5.2 (observable setter order; M1b);
// CONTRACTS §1.6, §3 (setter seq); (B2: typed setters) (PACE_SKIP).
// When a setter takes effect (setter_seq_applied of a frame) needs recorded presents (B3) and is not tested here.
// CONTRACTS §1.12: in B2 nothing records, so markers give E_NOT_FOUND / E_NOT_RECORDING; the guest clock is B3.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"
#include <math.h>

static GfxhostPacing pacing(uint32_t policy) {
    GfxhostPacing p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.policy = policy;
    p.target_interval_ns = 33333333;
    p.hold_threshold_ns = 20000000;
    p.hold_recover_ns = 2000000000;
    return p;
}
static GfxhostRenderScale scale(uint32_t mode, uint32_t w, uint32_t h, float f) {
    GfxhostRenderScale s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    s.mode = mode;
    s.width = w;
    s.height = h;
    s.factor = f;
    return s;
}
static GfxhostPresentState present(void) {
    GfxhostPresentState s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    s.set = GFXHOST_PRESENT_CROP | GFXHOST_PRESENT_FILTER;
    s.crop[2] = s.crop[3] = 1.0f;
    s.filter = GFXHOST_FILTER_LINEAR;
    return s;
}

// an instance with one plugin and a draw-time rule
typedef struct Inst { B2Env e; GfxhostPlugin p; GfxhostShaderRule r[2]; const GfxhostPlugin *pl[1]; uint32_t rule; } Inst;
static GfxhostInstance *make(Inst *t) {
    b2_env_init(&t->e, B2_SYNC);
    b2_plugin(&t->p, "b2-setters");
    b2_rule(&t->r[0], GFXHOST_STAGE_FS, b2_hash(1), GFXHOST_Q_SKIP);
    b2_rule(&t->r[1], GFXHOST_STAGE_FS, b2_hash(2), GFXHOST_Q_NO_OPT);
    t->p.rules = t->r;
    t->p.rule_count = 2;
    t->pl[0] = &t->p;
    t->e.cfg.plugins = t->pl;
    t->e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&t->e);
    t->rule = gfxhost_plugin_rule_id(inst, 1, 0);
    CHECK(t->rule != 0);
    return inst;
}

static void t_pacing_fixed_display_ticks(void) {   // §1.6 r12 FIXED: display ticks or an interval;
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPacing p = pacing(GFXHOST_PACE_FIXED);
    p.display_ticks = 2;                                                  // every second refresh: interval ignored
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    p.target_interval_ns = 0;
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    p.display_ticks = GFXHOST_MAX_DISPLAY_TICKS;
    p.reserved0 = 5;                                                      // reserved: ignored (§0)
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    uint32_t seq = gfxhost_last_setter_seq(inst);
    p.display_ticks = GFXHOST_MAX_DISPLAY_TICKS + 1;
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_E_LIMIT);
    p.display_ticks = 0;                                                  // neither ticks nor an interval
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "display_ticks") != NULL);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), seq);                        // refused calls take no number
    GfxhostPacing h = pacing(GFXHOST_PACE_HOLD);                          // other policies ignore display_ticks
    h.display_ticks = 3;
    EXPECT_RES(gfxhost_pacing_set(inst, &h), GFXHOST_OK);
    h.display_ticks = GFXHOST_MAX_DISPLAY_TICKS + 1;                      // but it is range-checked
    EXPECT_RES(gfxhost_pacing_set(inst, &h), GFXHOST_E_LIMIT);
    GfxhostPacing z = pacing(GFXHOST_PACE_TRUTHFUL);                      // TRUTHFUL with no interval stays fine
    z.target_interval_ns = 0;
    EXPECT_RES(gfxhost_pacing_set(inst, &z), GFXHOST_OK);
    b2_destroy(&t.e);
}

static void t_pacing_set(void) {   // §1.6 pacing_set: OK; E_UNSUPPORTED for PACE_SKIP (reserved) or unknown; F5.11
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    p = pacing(GFXHOST_PACE_HOLD);
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    p = pacing(GFXHOST_PACE_FIXED);
    p.counter_adjust_ns = -1000;
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    p = pacing(GFXHOST_PACE_SKIP);
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_E_UNSUPPORTED);     //
    p = pacing(0);
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_E_UNSUPPORTED);
    p = pacing(99);
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_E_UNSUPPORTED);
    b2_destroy(&t.e);
}

static void t_render_scale(void) {   // §1.6 set_render_scale: E_INVALID FIXED with a zero size, FACTOR <= 0; F5.11
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostRenderScale s = scale(GFXHOST_SCALE_MATCH, 0, 0, 0.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    s = scale(GFXHOST_SCALE_FIXED, 1280, 720, 0.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    s = scale(GFXHOST_SCALE_FIXED, 0, 0, 0.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, 1.5f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, 0.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, -1.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    b2_destroy(&t.e);
}

static void t_render_scale_open_cases(void) {   // §1.6 r5 set_render_scale: every E_INVALID case, what each mode ignores
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostRenderScale s;
    s = scale(0, 1280, 720, 1.0f);                         // unknown modes
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FACTOR + 1, 1280, 720, 1.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FIXED, 0, 720, 0.0f);            // either size 0
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FIXED, 1280, 0, 0.0f);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, NAN);              // NaN or infinite factors
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, INFINITY);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, -INFINITY);
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_E_INVALID);
    uint64_t seq = gfxhost_last_setter_seq(inst);
    EXPECT_EQ(seq, 0);                                     // none of the refusals took a number
    s = scale(GFXHOST_SCALE_MATCH, 0, 7, NAN);               // MATCH ignores width, height and factor
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    s = scale(GFXHOST_SCALE_FIXED, 640, 360, -2.0f);         // FIXED ignores factor
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    s = scale(GFXHOST_SCALE_FACTOR, 0, 0, 0.5f);             // FACTOR ignores the sizes
    EXPECT_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 3);
    b2_destroy(&t.e);
}

static void t_guest_clock(void) {   // §1.6 set_guest_clock: E_INVALID den 0 or num 0;
    Inst t;
    GfxhostInstance *inst = make(&t);
    // the argument checks are B2 (the §1.6 row; §0 puts E_INVALID arguments before the B3 row code)
    EXPECT_RES(gfxhost_set_guest_clock(inst, 1, 0, 0), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_set_guest_clock(inst, 0, 1, 0), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_set_guest_clock(inst, 0, 0, -5), GFXHOST_E_INVALID);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // r5: and a failure takes no number in any case
    // the OK cases: any rate with a non-zero numerator and denominator, any offset (B3 H9)
    EXPECT_RES(gfxhost_set_guest_clock(inst, 1, 1, 0), GFXHOST_OK);
    EXPECT_RES(gfxhost_set_guest_clock(inst, 2, 1, 1000000), GFXHOST_OK);   // fast-forward
    EXPECT_RES(gfxhost_set_guest_clock(inst, 1, 3, -5), GFXHOST_OK);
    EXPECT_RES(gfxhost_set_guest_clock(inst, 0xFFFFFFFFu, 0xFFFFFFFFu, INT64_MAX), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // no setter number (§1.6 r5)
    b2_destroy(&t.e);
}

static void t_present_set(void) {   // §1.6 present_set OK; C1
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPresentState s = present();
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    s.set |= GFXHOST_PRESENT_ROTATION | GFXHOST_PRESENT_BARS;
    s.rotation = GFXHOST_ROTATE_90;
    s.bars_rgba = 0x000000FFu;
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    s.set = 0xFFFFFFFFu;                                  // unknown set bits ignored (§0); flip 0: no FLIP bit set
    s.rotation = GFXHOST_ROTATE_270;
    s.filter = GFXHOST_FILTER_NEAREST;
    s.flip = 0;
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    EXPECT_RES(gfxhost_present_set(inst, NULL), GFXHOST_E_INVALID);
    b2_destroy(&t.e);
}

static void t_present_set_unknown_values(void) {   // §1.6 r6 E_INVALID: unknown rotation or filter, if selected by set
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPresentState s = present();
    s.set = GFXHOST_PRESENT_ROTATION;
    const uint32_t bad_rot[] = { GFXHOST_ROTATE_270 + 1, 90, 0xFFFFFFFFu };
    for (int i = 0; i < 3; i++) {
        s.rotation = bad_rot[i];
        EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_E_INVALID);
    }
    s.set = GFXHOST_PRESENT_FILTER;
    const uint32_t bad_filter[] = { 0, GFXHOST_FILTER_NEAREST + 1, 99 };
    for (int i = 0; i < 3; i++) {
        s.filter = bad_filter[i];
        EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_E_INVALID);
    }
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // refusals take no number
    s.set = GFXHOST_PRESENT_CROP;                           // neither field selected: their values don't matter
    s.rotation = 90;
    s.filter = 99;
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    b2_destroy(&t.e);
}

static void t_present_set_flip_reserved(void) {   // §1.6 r6 E_UNSUPPORTED: GFXHOST_PRESENT_FLIP with any flip bit
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPresentState s = present();
    s.set = GFXHOST_PRESENT_FLIP;
    const uint32_t bits[] = { GFXHOST_FLIP_H, GFXHOST_FLIP_V, GFXHOST_FLIP_H | GFXHOST_FLIP_V, 1u << 7 };
    for (int i = 0; i < 4; i++) {
        s.flip = bits[i];
        EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_E_UNSUPPORTED);
    }
    // §0 order: E_UNSUPPORTED comes before content errors, so a flip with an unknown rotation or filter is
    // E_UNSUPPORTED, and the content isn't looked at
    s.set = GFXHOST_PRESENT_FLIP | GFXHOST_PRESENT_ROTATION;
    s.flip = GFXHOST_FLIP_H;
    s.rotation = GFXHOST_ROTATE_270 + 1;
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_E_UNSUPPORTED);
    s.set = GFXHOST_PRESENT_FLIP | GFXHOST_PRESENT_FILTER;
    s.rotation = 0;
    s.filter = 0x77;
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_E_UNSUPPORTED);
    s.flip = 0;                                           // without a flip bit, the unknown filter is the error
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_E_INVALID);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // none of the failures took a number
    s = present();
    s.set = GFXHOST_PRESENT_FLIP;
    s.flip = 0;                                           // the set bit with no flip bit: nothing to refuse
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    s.set = GFXHOST_PRESENT_CROP;                           // flip bits without the set bit: not selected
    s.flip = GFXHOST_FLIP_H;
    EXPECT_RES(gfxhost_present_set(inst, &s), GFXHOST_OK);
    b2_destroy(&t.e);
}

// ---- markers from a thread that isn't recording, and unknown command buffers (§1.6)

static void t_markers_not_recording(void) {   // §1.6 E_NOT_RECORDING (CMDBUF_CURRENT on a non-recording thread)
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPresentState ps = present();
    GfxhostScene sc;
    memset(&sc, 0, sizeof sc);
    sc.size = (uint32_t)sizeof sc;
    EXPECT_RES(gfxhost_present_set_at(inst, GFXHOST_CMDBUF_CURRENT, &ps), GFXHOST_E_NOT_RECORDING);
    EXPECT_RES(gfxhost_scene_set(inst, GFXHOST_CMDBUF_CURRENT, &sc), GFXHOST_E_NOT_RECORDING);
    EXPECT_RES(gfxhost_rule_enable_at(inst, GFXHOST_CMDBUF_CURRENT, t.rule, 0), GFXHOST_E_NOT_RECORDING);
    EXPECT_RES(gfxhost_cmd_marker(inst, GFXHOST_CMDBUF_CURRENT, 1, 42), GFXHOST_E_NOT_RECORDING);
    EXPECT_RES(gfxhost_signal(inst, GFXHOST_CMDBUF_CURRENT, GFXHOST_SIG_FORCE_CUT, 0), GFXHOST_E_NOT_RECORDING);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // markers take no number, failures neither
    GfxhostRuleState rs = { .size = sizeof rs };
    CHECK_RES(gfxhost_rule_state(inst, t.rule, &rs), GFXHOST_OK);
    EXPECT_EQ(rs.enabled, 1);                             // C5: nothing changed
    b2_destroy(&t.e);
}

static void t_markers_unknown_cmdbuf(void) {   // §1.6 E_NOT_FOUND: an unknown cb
    Inst t;
    GfxhostInstance *inst = make(&t);
    const uint64_t cb = 0x00000000B2B20000ull;            // not a guest command buffer
    GfxhostPresentState ps = present();
    GfxhostScene sc;
    memset(&sc, 0, sizeof sc);
    sc.size = (uint32_t)sizeof sc;
    EXPECT_RES(gfxhost_present_set_at(inst, cb, &ps), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_scene_set(inst, cb, &sc), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_rule_enable_at(inst, cb, t.rule, 0), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_cmd_marker(inst, cb, 1, 42), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_signal(inst, cb, GFXHOST_SIG_LEVEL_CHANGED, 0), GFXHOST_E_NOT_FOUND);
    b2_destroy(&t.e);
}

// §0 r5 precedence: C2, C1, C3, then E_NOT_FOUND, E_NOT_RECORDING, E_UNSUPPORTED, E_LIMIT, then content
static void t_marker_error_precedence(void) {
    Inst t;
    GfxhostInstance *inst = make(&t);
    uint32_t translation = gfxhost_plugin_rule_id(inst, 1, 1);   // NO_OPT
    CHECK(translation != 0);
    const uint64_t cb = 0x00000000B2B20000ull;
    // the examples §0 gives
    EXPECT_RES(gfxhost_rule_enable_at(inst, GFXHOST_CMDBUF_CURRENT, translation, 0), GFXHOST_E_NOT_RECORDING);
    EXPECT_RES(gfxhost_rule_enable_at(inst, GFXHOST_CMDBUF_CURRENT, 0xFFFFFFF0u, 0), GFXHOST_E_NOT_FOUND);
    // E_NOT_FOUND (unknown cb) before E_UNSUPPORTED (translation rule)
    EXPECT_RES(gfxhost_rule_enable_at(inst, cb, translation, 0), GFXHOST_E_NOT_FOUND);
    // E_NOT_FOUND (unknown plugin) before E_NOT_RECORDING
    EXPECT_RES(gfxhost_cmd_marker(inst, GFXHOST_CMDBUF_CURRENT, 9, 1), GFXHOST_E_NOT_FOUND);
    // C1 before E_NOT_RECORDING and E_NOT_FOUND
    EXPECT_RES(gfxhost_present_set_at(inst, GFXHOST_CMDBUF_CURRENT, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_scene_set(inst, cb, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_rule_enable_at(NULL, GFXHOST_CMDBUF_CURRENT, 0xFFFFFFF0u, 0), GFXHOST_E_INVALID);
    // add_variants: E_NOT_FOUND (plugin) before E_LIMIT, and E_LIMIT whatever the content
    const uint64_t big = (uint64_t)GFXHOST_MAX_VARIANT_TEXT + 1;
    char *junk = malloc((size_t)big);
    CHECK(junk != NULL);
    memset(junk, 'x', (size_t)big);                       // not valid records, and one byte over the limit
    EXPECT_RES(gfxhost_add_variants(inst, 9, junk, big, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_add_variants(inst, 1, junk, big, GFXHOST_VARIANTS_FMT_V1 + 99), GFXHOST_E_UNSUPPORTED);
    EXPECT_RES(gfxhost_add_variants(inst, 1, junk, big, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_LIMIT);   // not E_INVALID
    free(junk);
    b2_destroy(&t.e);
}

// ---- the setter sequence (§1.6, §3)

static void t_setter_seq_starts_at_one(void) {   // §1.6: the counter starts at 1
    Inst t;
    GfxhostInstance *inst = make(&t);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 1);
    b2_destroy(&t.e);
}

static void t_setter_seq_every_plain_setter(void) {   // §1.6: every successful plain setter takes the next number
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPresentState ps = present();
    GfxhostPacing p = pacing(GFXHOST_PACE_HOLD);
    GfxhostRenderScale s = scale(GFXHOST_SCALE_FACTOR, 0, 0, 2.0f);
    CHECK_RES(gfxhost_present_set(inst, &ps), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 1);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 2);
    CHECK_RES(gfxhost_set_render_scale(inst, &s), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 3);
    CHECK_RES(gfxhost_rule_enable(inst, t.rule, 0), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 4);
    CHECK_RES(gfxhost_rule_enable(inst, t.rule, 0), GFXHOST_OK);   // same state: still a successful plain setter
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 5);
    b2_destroy(&t.e);
}

static void t_setter_seq_failure_takes_none(void) {   // §1.6 "every successful plain setter"; §0 C5
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPacing ok = pacing(GFXHOST_PACE_TRUTHFUL), bad = pacing(GFXHOST_PACE_SKIP);
    CHECK_RES(gfxhost_pacing_set(inst, &ok), GFXHOST_OK);
    uint64_t s = gfxhost_last_setter_seq(inst);
    CHECK_RES(gfxhost_pacing_set(inst, &bad), GFXHOST_E_UNSUPPORTED);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), s);
    GfxhostRenderScale z = scale(GFXHOST_SCALE_FACTOR, 0, 0, 0.0f);
    CHECK_RES(gfxhost_set_render_scale(inst, &z), GFXHOST_E_INVALID);
    CHECK_RES(gfxhost_rule_enable(inst, 0xFFFFFFF0u, 1), GFXHOST_E_NOT_FOUND);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), s);
    CHECK_RES(gfxhost_pacing_set(inst, &ok), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), s + 1);         // the failures consumed no number
    b2_destroy(&t.e);
}

static GfxhostInstance *g_inst;
static uint64_t g_thread_seq[2];
static void *setter_thread(void *arg) {
    uint64_t *out = arg;
    out[0] = gfxhost_last_setter_seq(g_inst);               // nothing on this thread yet
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    gfxhost_pacing_set(g_inst, &p);
    out[1] = gfxhost_last_setter_seq(g_inst);
    return NULL;
}
static void t_setter_seq_per_thread(void) {   // header: "only the 'last on this thread' is per thread"; §1.6
    Inst t;
    GfxhostInstance *inst = make(&t);
    g_inst = inst;
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    uint64_t mine = gfxhost_last_setter_seq(inst);
    CHECK_EQ(mine, 2);
    pthread_t th;
    pthread_create(&th, NULL, setter_thread, g_thread_seq);
    pthread_join(th, NULL);
    EXPECT_EQ(g_thread_seq[0], 0);
    EXPECT_EQ(g_thread_seq[1], mine + 1);                 // the next number of the one counter
    EXPECT_EQ(gfxhost_last_setter_seq(inst), mine);          // ours unchanged
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), mine + 2);
    b2_destroy(&t.e);
}

// The counter belongs to the instance (§1.6 "instance-wide"): a new instance starts again at 1, and the thread's
// "last" number from the old one isn't reported for the new one, even at the same address.
static void t_setter_seq_per_instance(void) {   // §1.6 last_setter_seq: 0 until this thread's first setter
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    for (int i = 0; i < 3; i++) CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    CHECK_EQ(gfxhost_last_setter_seq(inst), 3);
    b2_destroy(&t.e);
    for (int round = 0; round < 3; round++) {
        inst = make(&t);
        EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);
        CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
        EXPECT_EQ(gfxhost_last_setter_seq(inst), 1);
        b2_destroy(&t.e);
    }
}

static void t_setter_seq_not_reset(void) {   // §1.6: never reset, not by gfxhost_reset
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    for (int i = 0; i < 3; i++) CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    uint64_t s = gfxhost_last_setter_seq(inst);
    gfxhost_reset(inst);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), s + 1);
    b2_destroy(&t.e);
}

#define SEQ_THREADS 8
#define SEQ_CALLS 4000
static uint64_t g_seqs[SEQ_THREADS][SEQ_CALLS];
static pthread_barrier_t g_seq_start;   // all workers start together, so the calls really overlap
static void *seq_worker(void *arg) {
    uint64_t *out = arg;
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    GfxhostPresentState ps = present();
    pthread_barrier_wait(&g_seq_start);
    for (int i = 0; i < SEQ_CALLS; i++) {
        GfxhostResult r = (i & 1) ? gfxhost_present_set(g_inst, &ps) : gfxhost_pacing_set(g_inst, &p);
        out[i] = r == GFXHOST_OK ? gfxhost_last_setter_seq(g_inst) : 0;
    }
    return NULL;
}
static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
static void t_setter_seq_concurrent(void) {   // §1.6: thread-safe; one instance-wide counter, each number once
    Inst t;
    GfxhostInstance *inst = make(&t);
    g_inst = inst;
    pthread_t th[SEQ_THREADS];
    pthread_barrier_init(&g_seq_start, NULL, SEQ_THREADS);
    for (int i = 0; i < SEQ_THREADS; i++) pthread_create(&th[i], NULL, seq_worker, g_seqs[i]);
    for (int i = 0; i < SEQ_THREADS; i++) pthread_join(th[i], NULL);
    pthread_barrier_destroy(&g_seq_start);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // the workers' numbers are theirs, not this thread's
    static uint64_t all[SEQ_THREADS * SEQ_CALLS];
    for (int i = 0; i < SEQ_THREADS; i++) {
        for (int k = 0; k < SEQ_CALLS; k++) {
            CHECKF(g_seqs[i][k] != 0, "thread %d call %d failed", i, k);
            if (k) CHECKF(g_seqs[i][k] > g_seqs[i][k - 1], "thread %d: seq went from %" PRIu64 " to %" PRIu64,
                          i, g_seqs[i][k - 1], g_seqs[i][k]);
            all[i * SEQ_CALLS + k] = g_seqs[i][k];
        }
    }
    qsort(all, SEQ_THREADS * SEQ_CALLS, sizeof all[0], cmp_u64);
    for (int i = 0; i < SEQ_THREADS * SEQ_CALLS; i++) CHECK_EQ(all[i], (uint64_t)i + 1);   // exactly 1..N
    b2_destroy(&t.e);
}

static void t_setter_seq_guest_clock(void) {   // §1.6 r5: set_guest_clock takes no setter number
    Inst t;
    GfxhostInstance *inst = make(&t);
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    CHECK_RES(gfxhost_set_guest_clock(inst, 2, 1, 0), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 1);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 2);
    b2_destroy(&t.e);
}
static void t_setter_applied_frame(void) {   // §3: the first record with setter_seq_applied >= s is the frame
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostPresentState ps;
    memset(&ps, 0, sizeof ps);
    ps.size = (uint32_t)sizeof ps;
    ps.set = GFXHOST_PRESENT_FILTER;
    ps.filter = GFXHOST_FILTER_NEAREST;
    CHECK_RES(gfxhost_present_set(e.inst, &ps), GFXHOST_OK);
    uint64_t s1 = gfxhost_last_setter_seq(e.inst);
    nvs_present(s, 2);   // presents 1 and 2: both after s1
    CHECK_RES(gfxhost_present_set(e.inst, &ps), GFXHOST_OK);
    uint64_t s2 = gfxhost_last_setter_seq(e.inst);
    EXPECT(s2 > s1);
    nvs_present(s, 1);   // present 3: after s2
    EXPECT_EQ(gfxhost_test_run_frames(e.inst, 3), 3);
    GfxhostFrameRecord r[4];
    for (uint32_t i = 1; i <= 3; i++) {
        memset(&r[i], 0, sizeof r[i]);
        r[i].size = (uint32_t)sizeof r[i];
        CHECK_RES(gfxhost_stats(e.inst, i, &r[i]), GFXHOST_OK);
        EXPECT_EQ(r[i].serial, i);
    }
    EXPECT(r[1].setter_seq_applied >= s1);   // the first record with seq >= s1 is frame 1
    EXPECT(r[2].setter_seq_applied < s2);    // s2 returned after present 2 was recorded
    EXPECT(r[3].setter_seq_applied >= s2);   // ... so present 3 is its frame
    nvs_close(s);
    b2_destroy(&e);
}
// §1.6 lanes P, R: the plain setters from present_record take numbers like any other, and apply at the next
// recorded present (header present_record: "A plain setter from here applies at the next recorded present")
typedef struct PrSeen {
    int calls;
    GfxhostResult ps, pace, scale, rule, clock;
    uint64_t seq_first, seq_last, seq_clock;
} PrSeen;
static PrSeen g_pr;
static GfxhostInstance *g_pr_inst;
static uint32_t g_pr_rule;
static void pr_setters(void *ctx, const GfxhostPresentTarget *t) {
    (void)ctx, (void)t;
    if (g_pr.calls++) return;
    GfxhostPresentState ps;
    memset(&ps, 0, sizeof ps);
    ps.size = (uint32_t)sizeof ps;
    ps.set = GFXHOST_PRESENT_FILTER;
    ps.filter = GFXHOST_FILTER_NEAREST;
    g_pr.ps = gfxhost_present_set(g_pr_inst, &ps);
    g_pr.seq_first = gfxhost_last_setter_seq(g_pr_inst);
    GfxhostPacing p = pacing(GFXHOST_PACE_TRUTHFUL);
    g_pr.pace = gfxhost_pacing_set(g_pr_inst, &p);
    GfxhostRenderScale rs;
    memset(&rs, 0, sizeof rs);
    rs.size = (uint32_t)sizeof rs;
    rs.mode = GFXHOST_SCALE_MATCH;
    g_pr.scale = gfxhost_set_render_scale(g_pr_inst, &rs);
    g_pr.rule = gfxhost_rule_enable(g_pr_inst, g_pr_rule, 0);
    g_pr.seq_last = gfxhost_last_setter_seq(g_pr_inst);
    g_pr.clock = gfxhost_set_guest_clock(g_pr_inst, 1, 1, 0);   // (no number: not frame-aligned)
    g_pr.seq_clock = gfxhost_last_setter_seq(g_pr_inst);
}
static void t_setters_from_present_lane(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    static GfxhostPlugin pl;
    static GfxhostShaderRule r;
    static const GfxhostPlugin *pls[1];
    nvs_frames_init(&e, &heap);
    b2_plugin(&pl, "b2-present-setters");
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(7), GFXHOST_Q_SKIP);
    pl.rules = &r;
    pl.rule_count = 1;
    pls[0] = &pl;
    e.cfg.plugins = pls;
    e.cfg.plugin_count = 1;
    e.host.present_record = pr_setters;
    memset(&g_pr, 0, sizeof g_pr);
    NvsScript *s = nvs_frames_start(&e);
    g_pr_inst = e.inst;
    g_pr_rule = gfxhost_plugin_rule_id(e.inst, 1, 0);
    CHECK(g_pr_rule != 0);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    CHECKF(g_pr.calls == 1, "present_record ran %d times for one frame", g_pr.calls);
    EXPECT_RES(g_pr.ps, GFXHOST_OK);
    EXPECT_RES(g_pr.pace, GFXHOST_OK);
    EXPECT_RES(g_pr.scale, GFXHOST_OK);
    EXPECT_RES(g_pr.rule, GFXHOST_OK);
    EXPECT_RES(g_pr.clock, GFXHOST_OK);
    EXPECT_EQ(g_pr.seq_first, 1);                    // the instance's first setters
    EXPECT_EQ(g_pr.seq_last, g_pr.seq_first + 3);
    EXPECT_EQ(g_pr.seq_clock, g_pr.seq_last);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    GfxhostFrameRecord fr[3];
    for (uint32_t i = 1; i <= 2; i++) {
        memset(&fr[i], 0, sizeof fr[i]);
        fr[i].size = (uint32_t)sizeof fr[i];
        CHECK_RES(gfxhost_stats(e.inst, i, &fr[i]), GFXHOST_OK);
    }
    EXPECT(fr[1].setter_seq_applied < g_pr.seq_first);   // recorded before present_record ran
    EXPECT_EQ(fr[2].setter_seq_applied, g_pr.seq_last);  // the next recorded present has all four
    EXPECT_EQ(g_pr.calls, 2);
    nvs_close(s);
    b2_destroy(&e);
}

// §1.6 r12 FIXED applied: frames run no closer than target_interval_ns, from the frame
// whose recorded present came after the setter
static void t_pacing_fixed_applied(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostPacing p = pacing(GFXHOST_PACE_FIXED);
    p.target_interval_ns = 40000000;   // 25 fps
    CHECK_RES(gfxhost_pacing_set(e.inst, &p), GFXHOST_OK);
    nvs_present(s, 3);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 3), 3);
    GfxhostFrameRecord r[4];
    for (uint32_t i = 1; i <= 3; i++) {
        memset(&r[i], 0, sizeof r[i]);
        r[i].size = (uint32_t)sizeof r[i];
        CHECK_RES(gfxhost_stats(e.inst, i, &r[i]), GFXHOST_OK);
    }
    EXPECT(r[2].present_interval_ns >= 40000000);
    EXPECT(r[3].present_interval_ns >= 40000000);
    EXPECT(r[3].presented_ns - r[1].presented_ns >= 80000000);
    nvs_close(s);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_pacing_fixed_display_ticks, "CONTRACTS §1.6 r12 FIXED, §6 GFXHOST_MAX_DISPLAY_TICKS; "),
    TH_CASE(t_pacing_set, "CONTRACTS §1.6 pacing_set; F5.11"),
    TH_CASE(t_render_scale, "CONTRACTS §1.6 set_render_scale; F5.11"),
    TH_CASE(t_render_scale_open_cases, "CONTRACTS §1.6 r5 set_render_scale"),
    TH_CASE(t_guest_clock, "CONTRACTS §1.6 set_guest_clock; F5.11 (B3)"),
    TH_CASE(t_present_set, "CONTRACTS §1.6 present_set, §0; F5.11"),
    TH_CASE(t_present_set_unknown_values, "CONTRACTS §1.6 r6 present_set E_INVALID; header GFXHOST_ROTATE_*"),
    TH_CASE(t_present_set_flip_reserved, "CONTRACTS §1.6 r6 present_set E_UNSUPPORTED; header GFXHOST_FLIP_*"),
    TH_CASE(t_markers_not_recording, "CONTRACTS §1.6 E_NOT_RECORDING; F5.9"),
    TH_CASE(t_markers_unknown_cmdbuf, "CONTRACTS §1.6 E_NOT_FOUND"),
    TH_CASE(t_marker_error_precedence, "CONTRACTS §0 r5 precedence, §1.6, §1.5 add_variants"),
    TH_CASE(t_setter_seq_starts_at_one, "CONTRACTS §1.6 setter counter; F6.14"),
    TH_CASE(t_setter_seq_every_plain_setter, "CONTRACTS §1.6; F5.11, F6.14"),
    TH_CASE(t_setter_seq_failure_takes_none, "CONTRACTS §1.6, §0 C5"),
    TH_CASE(t_setter_seq_per_thread, "CONTRACTS §1.6 last_setter_seq; header"),
    TH_CASE(t_setter_seq_per_instance, "CONTRACTS §1.6 instance-wide counter, last_setter_seq"),
    TH_CASE(t_setter_seq_not_reset, "CONTRACTS §1.6"),
    TH_CASE(t_setter_seq_concurrent, "CONTRACTS §1.6 thread-safe, linearised counter"),
    TH_CASE(t_setter_seq_guest_clock, "CONTRACTS §1.6 r5 (B3)"),
    TH_CASE(t_setter_applied_frame, "CONTRACTS §3 (B3)"),
    TH_CASE(t_pacing_fixed_applied, "CONTRACTS §1.6 r12 FIXED applied (B3 C2b)"),
    TH_CASE(t_setters_from_present_lane, "CONTRACTS §1.6 lane R (B3)"),
};
TH_MAIN(cases)
