// gfx-host: lane enforcement (CONTRACTS §0 lanes and C2). The marker is per thread; the library sets
// it around each callback it calls. Kept out of errors.c, which LAS Recomp's host adapter links on its own.
// SPDX-License-Identifier: MIT
#include "api.h"

_Thread_local uint32_t gfxhost__lane;

static const char *lane_name(uint32_t l) {
    switch (l) {
    case GFXHOST__LANE_R: return "the present lane (inside present_record)";
    case GFXHOST__LANE_I: return "the inline lane (inside on_draw, on_texture, on_target_create or a pass)";
    case GFXHOST__LANE_W: return "the worker lane (inside on_shader or on_texture_data)";
    default: return "this lane";
    }
}

GfxhostResult gfxhost__wrong_lane(const char *call) {
    GfxhostResult r = gfxhost__fail(GFXHOST_E_WRONG_LANE, call, "not callable from %s", lane_name(gfxhost__lane));
#ifdef GFXHOST_VALIDATE
    GfxhostInstance *inst = gfxhost__live;
    if (inst && inst->host.fatal) inst->host.fatal(inst->host.host_ctx, call);
#endif
    return r;
}

void gfxhost__wrong_lane_void(const char *call) {
#ifdef GFXHOST_VALIDATE
    GfxhostInstance *inst = gfxhost__live;
    if (inst && inst->host.fatal) inst->host.fatal(inst->host.host_ctx, call);
#endif
    gfxhost__log(gfxhost__live, GFXHOST_LOG_WARN, "%s: not callable from %s (ignored)", call, lane_name(gfxhost__lane));
}
