// gfx-host: event queues (CONTRACTS §1.8). Each queue is a ring of depth entries.
// - Room in the ring: a lossless event takes a new entry. A lossy one replaces a waiting entry of its kind (the
//   newest wins, dropped counts the ones replaced), else takes a new entry.
// - The ring full: an event merges into a waiting entry of its kind (lossless: dropped + 1, "re-read the state";
//   lossy: the newest wins). With none waiting, it goes to the queue's overflow slot for its kind (one per kind,
//   merged the same way), and poll moves that entry to the ring's end as soon as it frees a slot. So a lossless
//   kind is never dropped (§1.8, §2.8), whatever else fills the queue, and arrives with dropped != 0.
// B2's only source is EV_CACHE (§1.12); lossy kinds come in B3.
// SPDX-License-Identifier: MIT
#include "api.h"

// the kinds 1.0 knows (bit 5 is reserved for the device-recreate extension)
#define KNOWN_KINDS (GFXHOST_EV_FRAME | GFXHOST_EV_TEXTURE_ID | GFXHOST_EV_TICKET | GFXHOST_EV_THREAD | GFXHOST_EV_DEVICE_LOST | \
                     GFXHOST_EV_RETRANSLATED | GFXHOST_EV_CACHE)
#define LOSSY_KINDS (GFXHOST_EV_FRAME | GFXHOST_EV_TEXTURE_ID)

GfxhostResult gfxhost_events_open(GfxhostInstance *inst, uint64_t mask, uint32_t depth, uint32_t stats_level,
                              GfxhostEventQueue **out) {
    GFXHOST__LANE("gfxhost_events_open", GFXHOST__ON_P);
    static const char *call = "gfxhost_events_open";
    if (!gfxhost__is_live(inst) || !out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", inst ? "out" : "inst");
    if (!(mask & KNOWN_KINDS)) return gfxhost__fail(GFXHOST_E_INVALID, call, "mask 0x%llx has no known kind", (unsigned long long)mask);
    if (depth == 0 || depth > GFXHOST_MAX_EVENT_DEPTH)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "depth %u: must be 1..%u", depth, GFXHOST_MAX_EVENT_DEPTH);
    GFXHOST__ALIVE(call);
    pthread_mutex_lock(&inst->lock);
    uint32_t slot = GFXHOST_MAX_EVENT_QUEUES;
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
        if (!inst->queues[i]) { slot = i; break; }
    if (slot == GFXHOST_MAX_EVENT_QUEUES) {
        pthread_mutex_unlock(&inst->lock);
        return gfxhost__fail(GFXHOST_E_LIMIT, call, "%u queues are open (GFXHOST_MAX_EVENT_QUEUES)", GFXHOST_MAX_EVENT_QUEUES);
    }
    GfxhostEventQueue *q = gfxhost__calloc(&inst->fs, 1, sizeof *q);
    GfxhostEvent *ring = q ? gfxhost__calloc(&inst->fs, depth, sizeof *ring) : NULL;
    if (!ring) {
        pthread_mutex_unlock(&inst->lock);
        gfxhost__free(q);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "queue of depth %u", depth);
    }
    q->inst = inst;
    q->mask = mask & KNOWN_KINDS;
    q->depth = depth;
    q->stats_level = stats_level & (GFXHOST_STATS_FRAME | GFXHOST_STATS_PASSES | GFXHOST_STATS_GPU_PASSES | GFXHOST_STATS_DRAWS);
    q->ring = ring;
    inst->queues[slot] = q;
#ifdef GFXHOST_TESTING
    atomic_fetch_add(&gfxhost__live_queues, 1);
#endif
    pthread_mutex_unlock(&inst->lock);
    *out = q;
    gfxhost__use(inst, GFXHOST__U_EVENTS_OPEN);
    return gfxhost__ok(GFXHOST_OK);
}

static int queue_slot(GfxhostInstance *inst, const GfxhostEventQueue *q) {
    for (int i = 0; i < (int)GFXHOST_MAX_EVENT_QUEUES; i++)
        if (inst->queues[i] == q) return i;
    return -1;
}

// The live instance whose open queue q is, with inst->lock held; NULL (no lock) if q is NULL, no instance is live,
// or q is not one of its open queues. Nothing is read through q, which may be a closed queue (freed memory), so
// a second close or a poll after close is caught, not a use after free. (A closed queue's address can be reused
// by a later events_open; the call then reaches that queue. Only GFXHOST_VALIDATE could tell, C6.)
static GfxhostInstance *lock_open_queue(const GfxhostEventQueue *q, int *slot) {
    GfxhostInstance *inst = gfxhost__live;   // (no destroy runs concurrently: §1.2 destroy Pre)
    if (!q || !inst) return NULL;
    pthread_mutex_lock(&inst->lock);
    int i = queue_slot(inst, q);
    if (i < 0) {
        pthread_mutex_unlock(&inst->lock);
        return NULL;
    }
    if (slot) *slot = i;
    return inst;
}

uint32_t gfxhost_events_poll(GfxhostEventQueue *q, GfxhostEvent *out, uint32_t max) {
    GFXHOST__LANE_OR("gfxhost_events_poll", GFXHOST__ON_PR, 0);
    static const char *call = "gfxhost_events_poll";
    if (!q) return (void)gfxhost__fail(GFXHOST_E_INVALID, call, "q is NULL"), 0;
    if (!out && max) return (void)gfxhost__fail(GFXHOST_E_INVALID, call, "out is NULL with max %u", max), 0;
    GfxhostInstance *inst = lock_open_queue(q, NULL);
    if (!inst) return (void)gfxhost__fail(GFXHOST_E_INVALID, call, "q is not an open queue (closed, or its instance destroyed)"), 0;
    uint32_t n = 0;
    while (n < max && q->count) {
        out[n] = q->ring[q->head];
        out[n].size = (uint32_t)sizeof *out;
        q->head = (q->head + 1) % q->depth;
        q->count--;
        n++;
        // the slot just freed takes a held-back kind (lowest bit first: all of them are newer than the ring's
        // entries, and each is one merged entry), so this poll can already return it
        if (q->overflow) {
            uint32_t k = (uint32_t)__builtin_ctzll(q->overflow);
            q->overflow &= q->overflow - 1;
            q->ring[(q->head + q->count++) % q->depth] = q->over[k];
        }
    }
    pthread_mutex_unlock(&inst->lock);
    gfxhost__clear_error();
    return n;
}

static void queue_free(GfxhostEventQueue *q) {
#ifdef GFXHOST_TESTING
    atomic_fetch_sub(&gfxhost__live_queues, 1);
#endif
    gfxhost__free(q->ring);
    gfxhost__free(q);
}

// void: misuse is logged and ignored (§0); with no live instance there is no host to log to
void gfxhost_events_close(GfxhostEventQueue *q) {
    GFXHOST__LANE_VOID("gfxhost_events_close", GFXHOST__ON_P);
    int i = -1;
    GfxhostInstance *inst = lock_open_queue(q, &i);
    if (!inst) {
        if (gfxhost__live)
            gfxhost__log(gfxhost__live, GFXHOST_LOG_WARN, "gfxhost_events_close: %s\n",
                       q ? "not an open queue (closed twice?)" : "q is NULL");
        return;
    }
    inst->queues[i] = NULL;
    pthread_mutex_unlock(&inst->lock);
    if (q->full_merges)  // (the ring was too shallow for the poller at least once)
        gfxhost__log(inst, GFXHOST_LOG_INFO, "[rings] events queue depth %u: hw %u, %llu merged when full\n", q->depth, q->hw,
                 (unsigned long long)q->full_merges);
    queue_free(q);
}

void gfxhost__events_close_all(GfxhostInstance *inst) {
    pthread_mutex_lock(&inst->lock);
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
        if (inst->queues[i]) queue_free(inst->queues[i]), inst->queues[i] = NULL;
    pthread_mutex_unlock(&inst->lock);
}

// one more event of e's kind folded into e: the newest payload wins, dropped counts what was folded in
static void merge(GfxhostEvent *e, const GfxhostEvent *ev) {
    if (e->dropped != UINT64_MAX) e->dropped++;   // saturates: a lossless entry never comes back to dropped 0
    e->frame = ev->frame, e->a = ev->a, e->b = ev->b;
}

// kind: the bit index (< GFXHOST__EV_KINDS). Called without inst->lock held.
void gfxhost__event_post(GfxhostInstance *inst, uint32_t kind, uint64_t a, uint64_t b) {
    gfxhost__event_post_frame(inst, kind, UINT64_MAX, a, b);
}
// frame: the event's guest frame (UINT64_MAX: the current one)
void gfxhost__event_post_frame(GfxhostInstance *inst, uint32_t kind, uint64_t frame, uint64_t a, uint64_t b) {
    if (kind >= GFXHOST__EV_KINDS) return;
    uint64_t bit = 1ull << kind;
    pthread_mutex_lock(&inst->lock);
    if (frame == UINT64_MAX) frame = inst->guest_frame;
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++) {
        GfxhostEventQueue *q = inst->queues[i];
        if (!q || !(q->mask & bit)) continue;
        GfxhostEvent ev = { .size = sizeof ev, .kind = kind, .frame = frame, .a = a, .b = b };
        GfxhostEvent *same = NULL;   // the newest waiting entry of this kind
        for (uint32_t k = 0; k < q->count; k++) {
            GfxhostEvent *e = &q->ring[(q->head + k) % q->depth];
            if (e->kind == kind) same = e;
        }
        if (q->overflow & bit) merge(&q->over[kind], &ev), q->full_merges++;  // (the ring is full: it is newer than same)
        else if (same && (bit & LOSSY_KINDS)) merge(same, &ev);
        else if (q->count < q->depth) {
            q->ring[(q->head + q->count++) % q->depth] = ev;
            if (q->count > q->hw) q->hw = q->count;
        } else if (same) {
            merge(same, &ev);
            q->full_merges++;
        }
        else {
            q->full_merges++;
            ev.dropped = (bit & LOSSY_KINDS) ? 0 : 1;   // lossless and held back: re-read the state
            q->over[kind] = ev;
            q->overflow |= bit;
        }
    }
    pthread_mutex_unlock(&inst->lock);
}
