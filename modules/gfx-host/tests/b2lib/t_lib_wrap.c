// White-box tests of the library's counters near their maximum (tests/b2lib: they set internal state through
// src/api/api.h and the gfxhost__test_next_serial seam). Built only against the library (make test-b2-lib).
// What each counter promises (CONTRACTS):
//   setter_seq          §1.6 "each successful plain setter takes the next number", 0 = none yet: increasing up to
//                       UINT64_MAX; past it the contract is silent (open point): no crash, the call still succeeds
//   instance serial     internal; 0 means "no instance" to the per-thread state, so it must never be 0
//   rule generation     header "bumps on every enable change": increasing up to UINT64_MAX; past it: changes
//   event dropped       §1.8 / §2.8 a merged lossless event arrives with dropped != 0: saturates, never 0
//   ring head / count   bounded by depth (no wrap), but the ring itself wraps: FIFO order across the end
// B3 counters (guest_frame, GfxhostFrameRecord.serial, ticket ids and generations) aren't reachable in B2.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#define K_TICKET 2u   // GFXHOST_EV_TICKET (lossless)
#define K_FRAME 0u    // GFXHOST_EV_FRAME (lossy)

static GfxhostPacing pacing(void) {
    GfxhostPacing p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.policy = GFXHOST_PACE_TRUTHFUL;
    p.target_interval_ns = 33333333;
    return p;
}

static void t_wrap_setter_seq(void) {   // §1.6 setter counter near UINT64_MAX
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostPacing p = pacing();
    atomic_store(&inst->setter_seq, UINT64_MAX - 3);
    uint64_t prev = UINT64_MAX - 3;
    for (int i = 0; i < 3; i++) {
        CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
        uint64_t s = gfxhost_last_setter_seq(inst);
        CHECKF(s == prev + 1, "setter %d: seq %" PRIu64 " after %" PRIu64, i, s, prev);
        prev = s;
    }
    EXPECT_EQ(prev, UINT64_MAX);
    // past the maximum (open spec point: CONTRACTS doesn't say): the setter still succeeds, nothing crashes
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    printf("    note: the setter after UINT64_MAX got seq %" PRIu64 " (unspecified)\n", gfxhost_last_setter_seq(inst));
    b2_destroy(&e);
}

static unsigned warnings(void) { return b2_log_count[GFXHOST_LOG_WARN]; }
// os_write pairing is keyed by the instance serial, 0 = no pair open. An instance with serial 0 would find a pair
// "already open" on every fresh thread.
static void t_wrap_instance_serial(void) {   // internal: the serial skips 0 when it wraps
    gfxhost__test_next_serial(UINT64_MAX);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(inst->serial, UINT64_MAX);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    inst = b2_create(&e);
    CHECKF(inst->serial != 0, "the serial wrapped to 0");
    EXPECT_EQ(inst->serial, 1);
    unsigned w = warnings();
    gfxhost_os_write_begin(inst, NULL, 0);                  // a fresh pair on this thread: no warning
    gfxhost_os_write_end(inst);
    EXPECT_EQ(warnings(), w);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // and no setter yet on this instance
    b2_destroy(&e);
}

static void t_wrap_rule_generation(void) {   // header GfxhostRuleState.generation: bumps on every change
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    GfxhostShaderRule r;
    b2_plugin(&p, "b2-wrap");
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(1), GFXHOST_Q_SKIP);
    p.rules = &r;
    p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    uint32_t id = gfxhost_plugin_rule_id(inst, 1, 0);
    CHECK(id != 0);
    inst->rules[id - 1].generation = inst->rules[id - 1].applied_generation = UINT64_MAX - 2;
    GfxhostRuleState s = { .size = sizeof s };
    uint64_t prev = UINT64_MAX - 2;
    for (int i = 0; i < 2; i++) {
        CHECK_RES(gfxhost_rule_enable(inst, id, (uint32_t)(i & 1)), GFXHOST_OK);   // 0, 1: two changes
        CHECK_RES(gfxhost_rule_state(inst, id, &s), GFXHOST_OK);
        CHECKF(s.generation == prev + 1, "generation %" PRIu64 " after %" PRIu64, s.generation, prev);
        prev = s.generation;
    }
    EXPECT_EQ(prev, UINT64_MAX);
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);   // past it (open spec point): still a change
    CHECK_RES(gfxhost_rule_state(inst, id, &s), GFXHOST_OK);
    EXPECT(s.generation != prev);
    EXPECT_EQ(s.enabled, 0);
    b2_destroy(&e);
}

static uint32_t poll(GfxhostEventQueue *q, GfxhostEvent *ev, uint32_t max) {
    memset(ev, 0, max * sizeof *ev);
    return gfxhost_events_poll(q, ev, max);
}
static void t_wrap_event_dropped(void) {   // §1.8 / §2.8: merged events count what was folded in, never back to 0
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    GfxhostEvent ev[4];
    // a lossy kind merged into its waiting entry
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 4, 0, &q), GFXHOST_OK);
    gfxhost__event_post(inst, K_FRAME, 1, 0);
    CHECK_EQ(q->count, 1);
    q->ring[q->head].dropped = UINT64_MAX - 1;
    for (int i = 0; i < 3; i++) gfxhost__event_post(inst, K_FRAME, 2 + (uint64_t)i, 0);
    CHECK_EQ(poll(q, ev, 4), 1);
    EXPECT_EQ(ev[0].dropped, UINT64_MAX);
    EXPECT_EQ(ev[0].a, 4);                                // the newest payload
    gfxhost_events_close(q);
    // a lossless kind held back while the ring is full (the overflow entry)
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | GFXHOST_EV_TICKET, 1, 0, &q), GFXHOST_OK);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0);
    gfxhost__event_post(inst, K_TICKET, 0x71, 0);
    CHECK(q->overflow & (1ull << K_TICKET));
    q->over[K_TICKET].dropped = UINT64_MAX - 1;
    for (int i = 0; i < 3; i++) gfxhost__event_post(inst, K_TICKET, 0x72 + (uint64_t)i, 0);
    CHECK_EQ(poll(q, ev, 1), 1);
    EXPECT_EQ(ev[0].kind, GFXHOST__EV_CACHE_KIND);
    CHECK_EQ(poll(q, ev, 4), 1);
    EXPECT_EQ(ev[0].kind, K_TICKET);
    EXPECT_EQ(ev[0].dropped, UINT64_MAX);                 // saturated, not wrapped to 0 ("nothing lost")
    EXPECT_EQ(ev[0].a, 0x74);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_wrap_ring_fifo(void) {   // §1.8 poll: oldest first, also when the ring's storage wraps around
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_TICKET, 3, 0, &q), GFXHOST_OK);
    GfxhostEvent ev[4];
    uint64_t next_post = 1, next_poll = 1;
    for (int round = 0; round < 10; round++) {   // post 2, poll 2: the head walks around the 3 slots
        gfxhost__event_post(inst, K_TICKET, next_post++, 0);
        gfxhost__event_post(inst, K_TICKET, next_post++, 0);
        uint32_t n = poll(q, ev, 2);
        CHECK_EQ(n, 2);
        for (uint32_t k = 0; k < n; k++) {
            CHECKF(ev[k].a == next_poll, "round %d: got %" PRIu64 ", want %" PRIu64, round, ev[k].a, next_poll);
            EXPECT_EQ(ev[k].dropped, 0);
            next_poll++;
        }
    }
    gfxhost__event_post(inst, K_TICKET, next_post++, 0);   // fill it with the head mid-ring, then drain in order
    gfxhost__event_post(inst, K_TICKET, next_post++, 0);
    gfxhost__event_post(inst, K_TICKET, next_post++, 0);
    CHECK_EQ(poll(q, ev, 4), 3);
    for (int k = 0; k < 3; k++) EXPECT_EQ(ev[k].a, next_poll + (uint64_t)k);
    EXPECT_EQ(q->count, 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_wrap_setter_seq, "CONTRACTS §1.6 setter counter (wrap: open point)"),
    TH_CASE(t_wrap_instance_serial, "src/api/create.c serial; CONTRACTS §1.3 os_write pairs"),
    TH_CASE(t_wrap_rule_generation, "header GfxhostRuleState.generation (wrap: open point)"),
    TH_CASE(t_wrap_event_dropped, "CONTRACTS §1.8, §2.8 dropped"),
    TH_CASE(t_wrap_ring_fifo, "CONTRACTS §1.8 events_poll order"),
};
TH_MAIN(cases)
