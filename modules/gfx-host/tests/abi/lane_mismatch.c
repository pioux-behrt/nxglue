// Must NOT compile (make abi-check expects failure): a worker-lane function in an inline-lane slot.
#include "gfxhost_next.h"

static uint32_t worker_draw(GfxhostWorkerCtx *c, const GfxhostDraw *d, GfxhostDrawEdit *e) {
    (void)c; (void)d; (void)e;
    return 0;
}

void gfxhost_lane_mismatch(GfxhostPlugin *p);
void gfxhost_lane_mismatch(GfxhostPlugin *p) {
    p->on_draw = worker_draw;
}
