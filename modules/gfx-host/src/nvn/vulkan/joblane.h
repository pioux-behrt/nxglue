// SPDX-License-Identifier: MIT
// joblane.h: the worker pool's two lanes (exec.c run_job / worker; the translator queue uses the critical lane only).
// One FIFO made a draw's own build wait behind every prepare / replay job queued before it, and a bake draw (which
// holds the render thread up to 10 s, bake_wait) behind every other build: the cold stage-entry worst frame was a
// queue, not one slow build.
//   LANE_CRIT  builds a draw asked for (first use) or was skipped for: taken first, in order.
//   LANE_BG    prepare and seen-list replay jobs: taken only when the critical lane is empty.
// jl_urge(obj, false) moves a queued background job for obj to the critical lane's tail (a draw was skipped for
// it); jl_urge(obj, true) moves it, from either lane, to the critical lane's head (a bake draw waits for it). An
// object not queued yet (a program still translating) is remembered for to_head, and its job goes to the head when
// it is pushed. obj is the object the job builds (Prog, Pipe, CsProg): only its address is compared.
// Not thread-safe: the caller holds its queue lock. Header-only, so tests/core/t_core_joblane.c builds it alone.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { LANE_CRIT = 0, LANE_BG = 1, LANE_N = 2 };
#define JL_WANT 8  // objects remembered for the head (bake waits are rare: a few per stage entry)

typedef struct LaneJob { void (*fn)(void *); void *arg; const void *obj; struct LaneJob *next; } LaneJob;
typedef struct {
    LaneJob *head[LANE_N], *tail[LANE_N];
    uint32_t n[LANE_N];
    const void *want[JL_WANT];  // (to_head urges for objects not queued yet; a ring)
    uint32_t want_next;
    uint64_t urged[2];          // (statistics: moved to the critical tail / to the head)
} JobLanes;

static inline void jl_push_head_(JobLanes *q, int lane, LaneJob *j) {
    j->next = q->head[lane];
    q->head[lane] = j;
    if (!q->tail[lane]) q->tail[lane] = j;
    q->n[lane]++;
}
static inline void jl_push_tail_(JobLanes *q, int lane, LaneJob *j) {
    j->next = NULL;
    if (q->tail[lane]) q->tail[lane]->next = j; else q->head[lane] = j;
    q->tail[lane] = j;
    q->n[lane]++;
}
// takes the first job of the lane for obj out of it; NULL: none
static inline LaneJob *jl_take_(JobLanes *q, int lane, const void *obj) {
    LaneJob *prev = NULL;
    for (LaneJob *j = q->head[lane]; j; prev = j, j = j->next) {
        if (j->obj != obj) continue;
        if (prev) prev->next = j->next; else q->head[lane] = j->next;
        if (q->tail[lane] == j) q->tail[lane] = prev;
        q->n[lane]--;
        j->next = NULL;
        return j;
    }
    return NULL;
}
static inline bool jl_wanted_(JobLanes *q, const void *obj) {
    if (!obj) return false;
    for (int i = 0; i < JL_WANT; i++)
        if (q->want[i] == obj) { q->want[i] = NULL; return true; }
    return false;
}

// queue j (fn, arg, obj filled in) on lane; a job whose obj a bake draw waits for goes to the critical head
static inline void jl_push(JobLanes *q, LaneJob *j, int lane) {
    if (jl_wanted_(q, j->obj)) jl_push_head_(q, LANE_CRIT, j);
    else jl_push_tail_(q, lane, j);
}

// the next job: the critical lane first; crit_only (a burst worker) never takes a background job. NULL: none
static inline LaneJob *jl_pop(JobLanes *q, bool crit_only) {
    for (int lane = 0; lane < (crit_only ? 1 : LANE_N); lane++) {
        LaneJob *j = q->head[lane];
        if (!j) continue;
        q->head[lane] = j->next;
        if (!q->head[lane]) q->tail[lane] = NULL;
        q->n[lane]--;
        j->next = NULL;
        return j;
    }
    return NULL;
}

// see the top; true when a queued job moved
static inline bool jl_urge(JobLanes *q, const void *obj, bool to_head) {
    if (!obj) return false;
    LaneJob *j = jl_take_(q, LANE_BG, obj);
    if (!j && to_head) j = jl_take_(q, LANE_CRIT, obj);
    if (j) {
        if (to_head) jl_push_head_(q, LANE_CRIT, j); else jl_push_tail_(q, LANE_CRIT, j);
        q->urged[to_head]++;
        return true;
    }
    if (to_head) {  // (not queued yet, or running: its job, when it comes, goes first)
        for (int i = 0; i < JL_WANT; i++) if (q->want[i] == obj) return false;
        q->want[q->want_next++ % JL_WANT] = obj;
    }
    return false;
}

static inline uint32_t jl_count(const JobLanes *q, int lane) { return q->n[lane]; }
