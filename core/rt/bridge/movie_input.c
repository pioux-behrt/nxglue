// core/rt bridge: the movie binder's player input (nxglue_rt_bridge.h NxrtMovieInput, shape entry-defaults e). The
// entry sets it once its input-host instance exists; binders/nxglue_rt_movie.h reads it on the game's movie thread.
// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <string.h>

#include "nxglue_rt.h"
#include "nxglue_rt_bridge.h"

static NxrtMovieInput g_in[2];   // (a later set fills the other copy: a reader of the current one keeps its values)
static _Atomic(const NxrtMovieInput *) g_cur;
static atomic_uint g_next;

NxrtErr nxrt_bridge_movie_input_set(const NxrtMovieInput *in) {
    if (!in) { atomic_store_explicit(&g_cur, NULL, memory_order_release); return NXRT_OK; }
    if (in->size < sizeof(uint32_t)) return NXRT_E_ARG;
    NxrtMovieInput *v = &g_in[atomic_fetch_add(&g_next, 1) & 1];
    memset(v, 0, sizeof *v);
    memcpy(v, in, in->size < sizeof *v ? in->size : sizeof *v);
    v->size = sizeof *v;
    atomic_store_explicit(&g_cur, v, memory_order_release);
    return NXRT_OK;
}
const NxrtMovieInput *nxrt_bridge_movie_input(void) { return atomic_load_explicit(&g_cur, memory_order_acquire); }
