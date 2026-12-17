// White-box tests of the event queues (src/api/events.c): the full-queue rules of CONTRACTS §1.8 / §2.8 with kinds a
// B2 build never sends (EV_CACHE is its only source, §1.12), posted through the library's own gfxhost__event_post.
// Built only against the library (make test-b2-lib).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#define K_TICKET 2u           // GFXHOST_EV_TICKET (lossless)
#define K_THREAD 3u           // GFXHOST_EV_THREAD (lossless)
#define K_FRAME 0u            // GFXHOST_EV_FRAME (lossy)

static uint32_t poll(GfxhostEventQueue *q, GfxhostEvent *ev, uint32_t max) {
    memset(ev, 0, max * sizeof *ev);
    return gfxhost_events_poll(q, ev, max);
}

// §1.8 / §2.8: a lossless kind is never dropped. A depth-1 queue full of EV_CACHE gets an EV_TICKET: the waiting
// EV_CACHE is still delivered, and the ticket arrives with the next poll, merged (dropped != 0: re-read the state).
static void t_lib_full_queue_keeps_lossless(void) {   // CONTRACTS §1.8 poll Post, §2.8 "queue full, lossless kind"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | GFXHOST_EV_TICKET, 1, 0, &q), GFXHOST_OK);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0);
    gfxhost__event_post(inst, K_TICKET, 0x71, 0x72);     // the queue is full of another kind
    GfxhostEvent ev[4];
    CHECK_EQ(poll(q, ev, 1), 1);
    EXPECT_EQ(ev[0].kind, GFXHOST__EV_CACHE_KIND);       // not overwritten
    EXPECT_EQ(ev[0].dropped, 0);
    CHECK_EQ(poll(q, ev, 4), 1);                       // the held-back ticket, on the next poll
    EXPECT_EQ(ev[0].kind, K_TICKET);
    EXPECT(ev[0].dropped != 0);
    EXPECT_EQ(ev[0].a, 0x71);
    EXPECT_EQ(ev[0].size, sizeof ev[0]);
    CHECK_EQ(poll(q, ev, 4), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

// Several kinds held back at once, each merged into one entry; a poll with room returns them all, and later
// events of a held-back kind fold into its entry (the newest payload wins).
static void t_lib_full_queue_merges_per_kind(void) {   // CONTRACTS §2.8 "merged into one entry with dropped != 0"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | GFXHOST_EV_TICKET | GFXHOST_EV_THREAD, 2, 0, &q), GFXHOST_OK);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 1, 0);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 2, 0);   // room: its own entry (lossless)
    for (uint64_t i = 0; i < 3; i++) gfxhost__event_post(inst, K_TICKET, 10 + i, 0);
    gfxhost__event_post(inst, K_THREAD, 20, 0);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 3, 0);   // full, its kind waiting: merged into the newest
    GfxhostEvent ev[8];
    CHECK_EQ(poll(q, ev, 8), 4);
    EXPECT_EQ(ev[0].kind, GFXHOST__EV_CACHE_KIND);
    EXPECT_EQ(ev[0].a, 1);
    EXPECT_EQ(ev[0].dropped, 0);
    EXPECT_EQ(ev[1].kind, GFXHOST__EV_CACHE_KIND);
    EXPECT_EQ(ev[1].a, 3);
    EXPECT_EQ(ev[1].dropped, 1);
    EXPECT_EQ(ev[2].kind, K_TICKET);                       // three tickets, one entry
    EXPECT_EQ(ev[2].a, 12);
    EXPECT_EQ(ev[2].dropped, 3);
    EXPECT_EQ(ev[3].kind, K_THREAD);
    EXPECT_EQ(ev[3].a, 20);
    EXPECT(ev[3].dropped != 0);
    CHECK_EQ(poll(q, ev, 8), 0);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

// A lossy kind that finds the queue full of other kinds is held back too, coalesced to the newest (B3 sends them).
static void t_lib_full_queue_lossy_coalesced(void) {   // CONTRACTS §2.8 "queue full, lossy kind"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_CACHE | GFXHOST_EV_FRAME, 1, 0, &q), GFXHOST_OK);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0);
    gfxhost__event_post(inst, K_FRAME, 1, 0);
    gfxhost__event_post(inst, K_FRAME, 2, 0);
    GfxhostEvent ev[4];
    CHECK_EQ(poll(q, ev, 4), 2);
    EXPECT_EQ(ev[0].kind, GFXHOST__EV_CACHE_KIND);
    EXPECT_EQ(ev[1].kind, K_FRAME);
    EXPECT_EQ(ev[1].a, 2);                                 // the newest
    EXPECT_EQ(ev[1].dropped, 1);                           // one coalesced
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_full_queue_keeps_lossless, "CONTRACTS §1.8, §2.8 (white-box)"),
    TH_CASE(t_lib_full_queue_merges_per_kind, "CONTRACTS §2.8 (white-box)"),
    TH_CASE(t_lib_full_queue_lossy_coalesced, "CONTRACTS §2.8 (white-box)"),
};
TH_MAIN(cases)
