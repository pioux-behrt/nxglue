// B2: event queues. Opening (results, limits), polling, closing, lossless notifications and their merging.
// (B2: the events); CONTRACTS §1.8 (events_open / poll / close), §2.8 (event queue), §6
// (queues open, depth); (B2: queues, lossless delivery with EV_CACHE; B3: lossy coalescing),
// F6.22 (poll's sentinel). CONTRACTS §1.12: EV_CACHE from prep_add(0, GFXHOST_PREP_LAST) is the one B2 event source;
// lossy kinds (EV_FRAME, EV_TEXTURE_ID) need presents or textures (B3).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

#define EV_CACHE_KIND 7u     // GfxhostEvent.kind is "one GFXHOST_EV_* bit index"; GFXHOST_EV_CACHE is 1 << 7

static const GfxhostShaderBlob g_none;   // n 0: blobs NULL or not (§1.5 r5)
static uint8_t g_code[256];
static GfxhostShaderBlob blob(void) {
    for (unsigned i = 0; i < 256; i++) g_code[i] = (uint8_t)(i * 13 + 5);
    GfxhostShaderBlob b = { .size = sizeof b, .stage = GFXHOST_STAGE_FS, .code = g_code, .len = 256,
                          .const_offset = 192, .const_size = 64 };
    return b;
}
static uint32_t poll(GfxhostEventQueue *q, GfxhostEvent *ev, uint32_t max) {
    memset(ev, 0, max * sizeof *ev);                  // §0 C1 r5 output arrays: the caller sets nothing
    return gfxhost_events_poll(q, ev, max);
}

static void t_events_open_ok(void) {   // §1.8 events_open OK, §2.8 none -> OPEN -> gone
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q1 = NULL, *q2 = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 1, GFXHOST_STATS_FRAME, &q1), GFXHOST_OK);
    CHECK(q1 != NULL);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | GFXHOST_EV_TICKET, GFXHOST_MAX_EVENT_DEPTH, 0, &q2), GFXHOST_OK);
    CHECK(q2 != NULL && q2 != q1);
    GfxhostEventQueue *q3 = NULL;                       // §1.8 r5: unknown stats_level bits are ignored
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 2, 0xFFFF0000u, &q3), GFXHOST_OK);
    if (q3) gfxhost_events_close(q3);
    gfxhost_events_close(q1);
    gfxhost_events_close(q2);
    b2_destroy(&e);
}

static void t_events_open_depth(void) {   // §1.8 E_INVALID depth 0 or > GFXHOST_MAX_EVENT_DEPTH; §6
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 0, 0, &q), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, GFXHOST_MAX_EVENT_DEPTH + 1, 0, &q), GFXHOST_E_INVALID);
    CHECK(b2_err_len(inst) > 0);
    b2_destroy(&e);
}

static void t_events_open_mask(void) {   // §1.8 E_INVALID mask 0 or only unknown bits; unknown bits otherwise ignored
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    EXPECT_RES(gfxhost_events_open(inst, 0, 4, 0, &q), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_events_open(inst, 1ull << 40, 4, 0, &q), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_events_open(inst, (1ull << 40) | (1ull << 63), 4, 0, &q), GFXHOST_E_INVALID);
    q = NULL;
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | (1ull << 40), 4, 0, &q), GFXHOST_OK);
    if (q) gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_events_open_limit(void) {   // §1.8 E_LIMIT, §6 event queues open 8 (GFXHOST_MAX_EVENT_QUEUES)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q[GFXHOST_MAX_EVENT_QUEUES + 1] = { 0 };
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
        CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 2, 0, &q[i]), GFXHOST_OK);
    GfxhostEventQueue *extra = NULL;
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 2, 0, &extra), GFXHOST_E_LIMIT);
    gfxhost_events_close(q[3]);                          // closing one frees its slot
    q[3] = NULL;
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 2, 0, &q[3]), GFXHOST_OK);
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
        if (q[i]) gfxhost_events_close(q[i]);
    b2_destroy(&e);
}

static void t_events_poll_empty(void) {   // §1.8 poll: 0 = empty; §0 table: check last error (cleared on success)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME | GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    GfxhostRuleState rs = { .size = sizeof rs };
    CHECK_RES(gfxhost_rule_state(inst, 0xFFFFFFF0u, &rs), GFXHOST_E_NOT_FOUND);   // leave an error
    GfxhostEvent ev[4];
    CHECK_EQ(poll(q, ev, 4), 0);
    CHECK_EQ(b2_err_len(inst), 0);
    CHECK_EQ(gfxhost_events_poll(q, NULL, 0), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_events_poll_null(void) {   // §0 table: poll 0 on failure, with a last error
    GfxhostEvent ev[2];
    CHECK_EQ(gfxhost_events_poll(NULL, ev, 2), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_events_close_null(void) {   // §0 table: void, misuse ignored
    gfxhost_events_close(NULL);
}

static void t_ev_cache_on_id_off(void) {   // §2.5 OPEN -> OFF sends EV_CACHE (lossless); §1.8; §2.8
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostEvent ev[4];
    uint32_t n = poll(q, ev, 4);
    CHECK_EQ(n, 1);
    EXPECT_EQ(ev[0].size, (uint32_t)sizeof ev[0]);    // §0 C1 r5: the library writes .size
    EXPECT_EQ(ev[0].kind, EV_CACHE_KIND);
    EXPECT_EQ(ev[0].dropped, 0);
    EXPECT_EQ(ev[1].size, 0);                         // nothing past the count
    CHECK_EQ(poll(q, ev, 4), 0);                       // delivered once
    GfxhostCacheState cs = { .size = sizeof cs };
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);  // the state behind the notification
    EXPECT_EQ(cs.id_state, GFXHOST_ID_OFF);
    // EV_CACHE means "the state changed": OFF stays OFF (§2.5), so a second PREP_LAST sends nothing
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    EXPECT_EQ(poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
    // a config id ignores PREP_LAST (§2.5 CONFIG terminal; §1.12): no change, no event
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 1;
    e.cfg.game_id[0] = 0x5c;
    inst = b2_create(&e);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    EXPECT_EQ(poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

// §1.8 poll Post: at most max written; an event that didn't fit stays queued for the next poll. max 0 with an array
// writes nothing and returns 0 (not an error: last error clear).
static void t_events_poll_max(void) {   // §1.8 events_poll; §0 table (0: empty, check last error)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);   // one EV_CACHE waiting
    GfxhostEvent ev[2];
    memset(ev, 0x5A, sizeof ev);
    b2_leave_error();
    CHECK_EQ(gfxhost_events_poll(q, ev, 0), 0);
    EXPECT_EQ(b2_err_len(NULL), 0);                       // a success (§0 table)
    const uint8_t *g = (const uint8_t *)ev;
    for (size_t k = 0; k < sizeof ev; k++) CHECKF(g[k] == 0x5A, "poll with max 0 wrote byte %zu", k);
    CHECK_EQ(gfxhost_events_poll(q, ev, 1), 1);             // still there
    EXPECT_EQ(ev[0].kind, EV_CACHE_KIND);
    g = (const uint8_t *)&ev[1];
    for (size_t k = 0; k < sizeof ev[1]; k++) CHECKF(g[k] == 0x5A, "poll with max 1 wrote past it (byte %zu)", k);
    EXPECT_EQ(gfxhost_events_poll(q, ev, 2), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_ev_only_after_open(void) {   // §1.8 Post: events from the next one generated after the return
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);   // EV_CACHE before the queue exists
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    GfxhostEvent ev[4];
    EXPECT_EQ(poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_ev_mask_filters(void) {   // §1.8 events_open mask; (a queue gets the kinds it asked for)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *frames = NULL, *cache = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME | GFXHOST_EV_TICKET, 4, 0, &frames), GFXHOST_OK);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &cache), GFXHOST_OK);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostEvent ev[4];
    EXPECT_EQ(poll(frames, ev, 4), 0);
    EXPECT_EQ(poll(cache, ev, 4), 1);
    gfxhost_events_close(frames);
    gfxhost_events_close(cache);
    b2_destroy(&e);
}

static void t_ev_every_subscriber(void) {   //: one queue per subscriber, each gets its own copy
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *a = NULL, *b = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &a), GFXHOST_OK);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | GFXHOST_EV_FRAME, 2, 0, &b), GFXHOST_OK);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostEvent ev[4];
    EXPECT_EQ(poll(a, ev, 4), 1);
    EXPECT_EQ(ev[0].kind, EV_CACHE_KIND);
    EXPECT_EQ(poll(b, ev, 4), 1);
    EXPECT_EQ(ev[0].kind, EV_CACHE_KIND);
    gfxhost_events_close(a);
    gfxhost_events_close(b);
    b2_destroy(&e);
}

// Two lossless notifications into a queue of depth 1 merge into one entry with dropped != 0, and the state call
// has the truth (§2.8 "queue full, lossless kind"). The two notifications are the freeze and
// prewarm finishing (§2.5: WAITING -> RUNNING at the freeze -> DONE, each with EV_CACHE). If prewarm is already
// DONE when prep_add returns, the library may have sent a single notification, and the test can't tell, so it
// skips.
static void t_ev_lossless_merge_depth1(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 1, 0, &q), GFXHOST_OK);
    GfxhostShaderBlob b = blob();
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostCacheState cs = { .size = sizeof cs };
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    CHECK_EQ(cs.id_state, GFXHOST_ID_FROZEN);
    if (cs.prewarm_state == GFXHOST_PREWARM_DONE) TH_SKIP("prewarm finished inside prep_add: one change, not two");
    gfxhost_run_jobs(inst, 0);
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    CHECK_EQ(cs.prewarm_state, GFXHOST_PREWARM_DONE);
    GfxhostEvent ev[4];
    uint32_t n = poll(q, ev, 4);
    CHECK_EQ(n, 1);                                   // depth 1 holds one entry
    EXPECT_EQ(ev[0].kind, EV_CACHE_KIND);
    EXPECT(ev[0].dropped != 0);                       // merged: re-read the state
    EXPECT_EQ(poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_ev_lossy_coalesce_newest(void) {   // §2.8 queue full, lossy kind -> newest kept, dropped counts
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_FRAME, 1, 0, &q), GFXHOST_OK);
    nvs_present(s, 3);
    EXPECT_EQ(gfxhost_test_run_frames(e.inst, 3), 3);
    GfxhostEvent ev[4];
    EXPECT_EQ(gfxhost_events_poll(q, ev, 4), 1);   // depth 1: one entry, the newest frame
    EXPECT_EQ(ev[0].a, 3);
    EXPECT_EQ(ev[0].frame, 3);
    EXPECT_EQ(ev[0].dropped, 2);
    EXPECT_EQ(gfxhost_events_poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);
}
static void t_ev_lossy_dropped_count(void) {   //: GfxhostEvent.dropped = events merged since last delivered
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_FRAME, 4, 0, &q), GFXHOST_OK);
    nvs_present(s, 1);
    EXPECT_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    GfxhostEvent ev[4];
    CHECK_EQ(gfxhost_events_poll(q, ev, 4), 1);   // one frame, nothing merged
    EXPECT_EQ(ev[0].dropped, 0);
    nvs_present(s, 5);
    EXPECT_EQ(gfxhost_test_run_frames(e.inst, 5), 5);
    CHECK_EQ(gfxhost_events_poll(q, ev, 4), 1);   // a lossy kind keeps one entry: 4 merged into it
    EXPECT_EQ(ev[0].a, 6);
    EXPECT_EQ(ev[0].dropped, 4);
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);
}
// Tickets under load (C5): readbacks of the presented image, GFXHOST_MAX_READBACKS per frame for 8 frames, into a
// depth-1 EV_TICKET queue that overflows; every ticket's result is still DONE through gfxhost_ticket_state, and the
// queue still delivers (lossless kinds merge, never drop). Texture tickets join with on_texture (M1b).
static void t_ev_depth1_ticket_results(void) {   // F5.13 check: depth 1 under load, every ticket via ticket_state
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_TICKET, 1, 0, &q), GFXHOST_OK);
    GfxhostReadbackDesc d = { .size = sizeof d, .what = 1 };
    static uint32_t px[64 * 64];
    uint32_t done = 0;
    for (int round = 0; round < 8; round++) {
        GfxhostTicket t[GFXHOST_MAX_READBACKS];
        for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++)
            CHECK_RES(gfxhost_readback_request(e.inst, &d, (uint64_t)round * 16 + i, &t[i]), GFXHOST_PENDING);
        nvs_present(s, 1);
        CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
        for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++) {
            uint32_t st = 0;
            uint64_t user = 0;
            for (int k = 0; k < 500; k++) {
                CHECK_RES(gfxhost_ticket_state(e.inst, t[i], &st, &user), GFXHOST_OK);
                if (st != GFXHOST_TICKET_WAITING) break;
                struct timespec ts = { 0, 10 * 1000 * 1000 };
                nanosleep(&ts, NULL);
            }
            EXPECT_EQ(st, GFXHOST_TICKET_DONE);
            EXPECT_EQ(user, (uint64_t)round * 16 + i);
            done += st == GFXHOST_TICKET_DONE;
            EXPECT_RES(gfxhost_readback_take(e.inst, t[i], px, sizeof px, NULL), GFXHOST_OK);
        }
    }
    EXPECT_EQ(done, 8 * GFXHOST_MAX_READBACKS);
    GfxhostEvent ev[4];
    EXPECT(poll(q, ev, 4) >= 1);   // (the queue overflowed and still delivers)
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);
}
// A real submit (C4): the guest's command list reaches the queue at QueueFinish; GFXHOST_FAULT_DEVICE_LOST fires
// there. After it the event is delivered once, the queue still polls and closes (survives loss), and an NVN call is
// a no-op answering NVN's success value (CONTRACTS §1.9), so the guest reaches the port's destroy.
static void t_ev_device_lost(void) {   // §2.8 OPEN -> device lost -> EV_DEVICE_LOST delivered; poll survives loss
    uint64_t after = nvs_lost_after_n();
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_DEVICE_LOST, .after_n = (uint32_t)after, .count = 1 };
    e.test.faults = &f;
    e.test.fault_count = 1;
    NvsScript *s = nvs_frames_start(&e);
    GfxhostProc qinit = gfxhost_proc(e.inst, "nvnQueueInitialize"), sinit = gfxhost_proc(e.inst, "nvnSyncInitialize");
    GfxhostProc fence = gfxhost_proc(e.inst, "nvnQueueFenceSync"), wait = gfxhost_proc(e.inst, "nvnSyncWait");
    GfxhostProc finish = gfxhost_proc(e.inst, "nvnQueueFinish");
    CHECK(qinit && sinit && fence && wait && finish);
    CHECK_RES(nvs_run(s, "$q2 = obj NVNqueue\n$ls = obj NVNsync\n", sizeof "$q2 = obj NVNqueue\n$ls = obj NVNsync\n" - 1), GFXHOST_OK);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_DEVICE_LOST, 4, 0, &q), GFXHOST_OK);
    EXPECT_EQ(gfxhost_device_state(e.inst), GFXHOST_DEVICE_OK);
    GfxhostEvent ev[4];
    EXPECT_EQ(poll(q, ev, 4), 0);
    CHECK_RES(nvs_run(s, nvs_submit_one, sizeof nvs_submit_one - 1), GFXHOST_OK);
    EXPECT_EQ(gfxhost_device_state(e.inst), GFXHOST_DEVICE_LOST);
    uint64_t reached = 0, fired = 0;
    CHECK_RES(gfxhost_test_fault_counts(e.inst, GFXHOST_FAULT_DEVICE_LOST, &reached, &fired), GFXHOST_OK);
    EXPECT_EQ(fired, 1);
    CHECK_EQ(gfxhost_events_poll(q, ev, 4), 1);   // poll survives loss
    EXPECT_EQ(ev[0].kind, 4u);   // (the bit index of GFXHOST_EV_DEVICE_LOST)
    EXPECT_EQ(ev[0].dropped, 0);
    EXPECT_EQ(gfxhost_events_poll(q, ev, 4), 0);   // once
    // NVN after loss: no-ops with NVN's success values (an Initialize is true, a wait already signalled), through
    // the entry points the port resolved before, and one resolved after (gfxhost_proc survives loss: r14, Q4)
    uint64_t vq = nvs_var(s, "$q"), vq2 = nvs_var(s, "$q2"), vs = nvs_var(s, "$ls");
    EXPECT_EQ(nvs_call_proc(s, qinit, (uint64_t[]){ vq2, nvs_var(s, "$qb") }, 2), 1);
    EXPECT_EQ(nvs_call_proc(s, sinit, (uint64_t[]){ vs, nvs_var(s, "$dev") }, 2), 1);
    nvs_call_proc(s, fence, (uint64_t[]){ vq, vs, 0, 0 }, 4);
    EXPECT_EQ(nvs_call_proc(s, wait, (uint64_t[]){ vs, UINT64_MAX }, 2), 0);
    nvs_call_proc(s, finish, (uint64_t[]){ vq }, 1);
    EXPECT(gfxhost_proc(e.inst, "nvnQueueFinish") == finish);   // (the same counting thunk, now a no-op)
    EXPECT_EQ(gfxhost_events_poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);   // survives loss
}
// The worker pools start inside create (B3 H4), so none of them may send EV_THREAD (§1.8 r5); against a library
// with no thread it is a smoke test of the queue with the THREAD kind.
static void t_ev_thread_none_from_create(void) {   // §1.8 r5: threads started inside create send no EV_THREAD
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_THREAD, 16, 0, &q), GFXHOST_OK);
    GfxhostCaps caps = { .size = sizeof caps };
    CHECK_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    GfxhostEvent ev[16];
    EXPECT_EQ(poll(q, ev, 16), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}
// §1.8 r5 EV_THREAD for a thread that starts or ends after create returned. The library's thread started on
// demand is the I/O thread: the id's freeze queues the run's cache housekeeping on it, and it
// ends once idle. Both send EV_THREAD (a = GFXHOST_ROLE_IO, b = 1 started / 0 ended).
static void t_ev_thread(void) {
    B2Env e;
    b2_env_init(&e, 0);   // (worker threads: the I/O thread may start)
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_THREAD, 8, 0, &q), GFXHOST_OK);
    GfxhostEvent ev[8];
    EXPECT_EQ(poll(q, ev, 8), 0);   // (create's own threads send nothing)
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    int started = 0, ended = 0;
    for (int i = 0; i < 400 && !ended; i++) {   // (up to 4 s; it ends 0.5 s after its work)
        uint32_t n = poll(q, ev, 8);
        for (uint32_t k = 0; k < n; k++) {
            EXPECT_EQ(ev[k].kind, 3u);
            EXPECT_EQ(ev[k].a, GFXHOST_ROLE_IO);
            if (ev[k].b == 1) started++;
            else if (ev[k].b == 0 && started) ended++;
        }
        if (!ended) usleep(10000);
    }
    EXPECT_EQ(started, 1);
    EXPECT_EQ(ended, 1);
    GfxhostThreadInfo th[16];
    uint32_t n = gfxhost_threads(inst, th, 16);
    for (uint32_t i = 0; i < n && i < 16; i++) EXPECT(th[i].role != GFXHOST_ROLE_IO);   // ended: not listed
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_events_destroy_closes_open_queues(void) {   // §2.8 OPEN -> gfxhost_destroy -> gone;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);   // leave an undelivered event
    GfxhostEventQueue *q2 = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, GFXHOST_MAX_EVENT_DEPTH, 0, &q2), GFXHOST_OK);
    CHECK_EQ(b2_live().lib.event_queues, 2);
    b2_destroy(&e);                                   // q and q2 are closed by destroy; not used again (C6)
    B2_CHECK_NOTHING_LIVE("after destroy with two queues open");   // closed means freed (gfxhost_test_live, F5.8)
}

// §0 void calls: misuse (a NULL or freed handle) is logged and ignored. Closing a queue twice, or polling a closed
// one, must not touch the freed queue: the second close is logged, the poll is E_INVALID (0, last error set).
static void t_events_close_twice(void) {   // CONTRACTS §0 void calls, §1.8 events_close Post, §0 table events_poll
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL, *other = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q), GFXHOST_OK);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &other), GFXHOST_OK);
    gfxhost_events_close(q);
    unsigned before = b2_log_total;
    gfxhost_events_close(q);                                // a freed handle
    EXPECT(b2_log_total > before);
    before = b2_log_total;
    gfxhost_events_close(NULL);
    EXPECT(b2_log_total > before);
    GfxhostEvent ev[2];
    EXPECT_EQ(poll(q, ev, 2), 0);
    EXPECT(strncmp(b2_err_text(inst), "gfxhost_events_poll: GFXHOST_E_INVALID", 34) == 0);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);   // the other queue is untouched
    EXPECT_EQ(poll(other, ev, 2), 1);
    gfxhost_events_close(other);
    b2_destroy(&e);
}

// C4: events_open allocates (§1.8). Each of its host allocations fails once in turn (GFXHOST_FAULT_ALLOC from the
// first one after create on, §4): E_NO_MEMORY, no queue (the slot stays free), and the call made again succeeds.
static void t_events_open_no_memory(void) {   // C4, C5; §1.8 events_open allocates; §4
    unsigned failures = 0;
    int opened = 0;
    for (uint32_t j = 0; j < 16 && !opened; j++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        uint64_t n = b2_create_allocs(&e);
        b2_fail_alloc(&e, (uint32_t)(n + j));
        GfxhostInstance *inst = b2_create(&e);
        GfxhostEventQueue *q = NULL;
        uint64_t live = b2_live_allocs();
        GfxhostResult r = gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q);
        if (r == GFXHOST_OK) {
            opened = 1;
            CHECK(q != NULL);
            gfxhost_events_close(q);
        } else {
            CHECKF(r == GFXHOST_E_NO_MEMORY, "allocation %u: %s", j, b2_code_name(r));
            CHECK(b2_err_len(inst) > 0);
            CHECKF(b2_live_allocs() == live, "allocation %u: the failed open left %lld host allocations (C5)", j,
                   (long long)(b2_live_allocs() - live));
            CHECK_EQ(b2_live().lib.event_queues, 0);
            failures++;
            GfxhostEventQueue *all[GFXHOST_MAX_EVENT_QUEUES] = { 0 };   // the failed open took no slot
            for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
                CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &all[i]), GFXHOST_OK);
            for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++) gfxhost_events_close(all[i]);
        }
        b2_destroy(&e);
    }
    CHECK(opened);
    CHECKF(failures >= 1, "events_open's allocations can't fail (GFXHOST_FAULT_ALLOC must reach them)");
}

static const th_case cases[] = {
    TH_CASE(t_events_open_ok, "CONTRACTS §1.8; "),
    TH_CASE(t_events_open_depth, "CONTRACTS §1.8 E_INVALID, §6 depth"),
    TH_CASE(t_events_open_mask, "CONTRACTS §1.8 E_INVALID, §0 unknown bits"),
    TH_CASE(t_events_open_limit, "CONTRACTS §1.8 E_LIMIT, §6 queues"),
    TH_CASE(t_events_close_twice, "CONTRACTS §0 void calls, §1.8 events_close / poll"),
    TH_CASE(t_events_open_no_memory, "CONTRACTS §0 C4 C5, §1.8, §4 GFXHOST_FAULT_ALLOC"),
    TH_CASE(t_events_poll_empty, "CONTRACTS §1.8, §0 table; F6.22"),
    TH_CASE(t_events_poll_null, "CONTRACTS §0 table; F6.22"),
    TH_CASE(t_events_close_null, "CONTRACTS §0 table (void)"),
    TH_CASE(t_ev_cache_on_id_off, "CONTRACTS §2.5, §2.8, §1.8; F5.13"),
    TH_CASE(t_events_poll_max, "CONTRACTS §1.8 events_poll Post, §0 table"),
    TH_CASE(t_ev_only_after_open, "CONTRACTS §1.8 Post"),
    TH_CASE(t_ev_mask_filters, "CONTRACTS §1.8; "),
    TH_CASE(t_ev_every_subscriber, "; F5.13"),
    TH_CASE(t_ev_lossless_merge_depth1, "CONTRACTS §2.8 lossless; F5.13 (B3)"),
    TH_CASE(t_ev_lossy_coalesce_newest, "CONTRACTS §2.8 lossy (B3)"),
    TH_CASE(t_ev_lossy_dropped_count, " (B3)"),
    TH_CASE(t_ev_depth1_ticket_results, "F5.13 check (M1b/B3)"),
    TH_CASE(t_ev_device_lost, "CONTRACTS §2.8 (B3)"),
    TH_CASE(t_ev_thread_none_from_create, "CONTRACTS §1.8 r5 EV_THREAD"),
    TH_CASE(t_ev_thread, "CONTRACTS §1.8 r5 EV_THREAD (B3)"),
    TH_CASE(t_events_destroy_closes_open_queues, "CONTRACTS §2.8; "),
};
TH_MAIN(cases)
