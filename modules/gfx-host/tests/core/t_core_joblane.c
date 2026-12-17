// tests/core/t_core_joblane.c: the worker pool's two lanes (src/nvn/vulkan/joblane.h): a draw's own build is taken
// before prepare / replay jobs queued earlier, in order; a job a draw was skipped for moves from the background lane
// to the critical one; a bake-waited job jumps to the head, also one pushed after the wait began; a burst worker
// (critical only) never takes a background job. No GPU, no threads.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "vulkan/joblane.h"

static int objs[64];
static LaneJob jobs_[64];
static LaneJob *mk(int i) { jobs_[i] = (LaneJob){NULL, NULL, &objs[i], NULL}; return &jobs_[i]; }
static int pop_id(JobLanes *q, bool crit_only) {
    LaneJob *j = jl_pop(q, crit_only);
    return j ? (int)((const int *)j->obj - objs) : -1;
}

static void t_crit_before_bg(void) {
    JobLanes q = {0};
    for (int i = 0; i < 5; i++) jl_push(&q, mk(i), LANE_BG);  // (replay jobs first)
    jl_push(&q, mk(10), LANE_CRIT);
    jl_push(&q, mk(11), LANE_CRIT);
    CHECK(jl_count(&q, LANE_BG) == 5 && jl_count(&q, LANE_CRIT) == 2);
    CHECK(pop_id(&q, false) == 10 && pop_id(&q, false) == 11);  // (critical in order)
    for (int i = 0; i < 5; i++) CHECK(pop_id(&q, false) == i);  // (then background in order)
    CHECK(pop_id(&q, false) == -1 && !q.head[0] && !q.tail[0] && !q.head[1] && !q.tail[1]);
}

static void t_skipped_moves_to_crit_tail(void) {
    JobLanes q = {0};
    for (int i = 0; i < 4; i++) jl_push(&q, mk(i), LANE_BG);
    jl_push(&q, mk(10), LANE_CRIT);
    CHECK(jl_urge(&q, &objs[2], false));  // (a draw was skipped for 2: behind 10, ahead of 0 1 3)
    CHECK(!jl_urge(&q, &objs[10], false));  // (already critical: stays)
    CHECK(jl_count(&q, LANE_BG) == 3 && jl_count(&q, LANE_CRIT) == 2);
    int want[] = {10, 2, 0, 1, 3, -1};
    for (int i = 0; i < 6; i++) CHECK(pop_id(&q, false) == want[i]);
}

static void t_bake_jumps_to_head(void) {
    JobLanes q = {0};
    for (int i = 0; i < 3; i++) jl_push(&q, mk(i), LANE_CRIT);
    jl_push(&q, mk(5), LANE_BG);
    CHECK(jl_urge(&q, &objs[2], true));  // (critical, last: to the head)
    CHECK(jl_urge(&q, &objs[5], true));  // (background: to the head, before 2)
    int want[] = {5, 2, 0, 1, -1};
    for (int i = 0; i < 5; i++) CHECK(pop_id(&q, false) == want[i]);
    CHECK(q.urged[1] == 2 && q.urged[0] == 0);
}

static void t_bake_before_push(void) {  // (a program still translating: its compile job comes later)
    JobLanes q = {0};
    jl_push(&q, mk(0), LANE_CRIT);
    jl_push(&q, mk(1), LANE_CRIT);
    CHECK(!jl_urge(&q, &objs[7], true));
    jl_push(&q, mk(2), LANE_CRIT);
    jl_push(&q, mk(7), LANE_CRIT);  // (pushed after the wait began: first)
    jl_push(&q, mk(8), LANE_BG);
    int want[] = {7, 0, 1, 2, 8, -1};
    for (int i = 0; i < 6; i++) CHECK(pop_id(&q, false) == want[i]);
    jl_push(&q, mk(7), LANE_CRIT);  // (remembered once only)
    jl_push(&q, mk(3), LANE_CRIT);
    CHECK(pop_id(&q, false) == 7 && pop_id(&q, false) == 3);
}

static void t_burst_worker_crit_only(void) {
    JobLanes q = {0};
    jl_push(&q, mk(0), LANE_BG);
    CHECK(pop_id(&q, true) == -1 && jl_count(&q, LANE_BG) == 1);
    jl_push(&q, mk(1), LANE_CRIT);
    CHECK(pop_id(&q, true) == 1 && pop_id(&q, true) == -1 && pop_id(&q, false) == 0);
}

static void t_tail_kept_after_take(void) {  // (taking the last job of a lane keeps its tail right for the next push)
    JobLanes q = {0};
    jl_push(&q, mk(0), LANE_BG);
    jl_push(&q, mk(1), LANE_BG);
    CHECK(jl_urge(&q, &objs[1], false));
    jl_push(&q, mk(2), LANE_BG);
    CHECK(q.tail[LANE_BG] == &jobs_[2] && q.head[LANE_BG] == &jobs_[0]);
    int want[] = {1, 0, 2, -1};
    for (int i = 0; i < 4; i++) CHECK(pop_id(&q, false) == want[i]);
}

static const th_case cases[] = {
    TH_CASE(t_crit_before_bg, "pipeline-precompile L0"),
    TH_CASE(t_skipped_moves_to_crit_tail, ""),
    TH_CASE(t_bake_jumps_to_head, ""),
    TH_CASE(t_bake_before_push, ""),
    TH_CASE(t_burst_worker_crit_only, ""),
    TH_CASE(t_tail_kept_after_take, ""),
};
TH_MAIN(cases)
