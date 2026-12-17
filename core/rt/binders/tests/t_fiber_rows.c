// nxglue_rt_guestlifter_fibers.h in table mode (NXRT_GL_FIBERS_ROWS_TABLE, the port entry's form, shape sdk-rows-2
// g; make binders-fibers): the four nn::os fiber names resolve only when the port's .rt.flags has NXRT_F_FIBERS, and
// nothing else does; the table form leaves no HLE section rows behind (a port without the flag sees today's
// behaviour). SPDX-License-Identifier: MIT
#include "hle.h"
#include "kernel.h"
#define NXRT_GL_FIBERS_ROWS_TABLE 1
#include "nxglue_rt_guestlifter_fibers.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void) {
    static const char *const names[] = {NXRT_GL_FIBER_SYM_INIT, NXRT_GL_FIBER_SYM_FINI, NXRT_GL_FIBER_SYM_SWITCH, NXRT_GL_FIBER_SYM_CURRENT};
    for (size_t i = 0; i < 4; i++) {
        CHECK(nxrt_gl_fibers__symbol(names[i]) != NULL);
        CHECK(nxrt_gl_fibers__row(NXRT_F_FIBERS, names[i]) == nxrt_gl_fibers__symbol(names[i]));
        CHECK(nxrt_gl_fibers__row(NXRT_F_FIBERS | 0x01u, names[i]) != NULL);   // (with other flags too)
        CHECK(nxrt_gl_fibers__row(0, names[i]) == NULL);                        // no flag: no row
        CHECK(nxrt_gl_fibers__row(~NXRT_F_FIBERS, names[i]) == NULL);
    }
    CHECK(nxrt_gl_fibers__row(NXRT_F_FIBERS, "_ZN2nn2os5OtherEv") == NULL);
    CHECK(nxrt_gl_fibers__row(NXRT_F_FIBERS, "_ZN2nn2os15InitializeFiberEv") == NULL);   // (the exact name only)
    if (fails) { fprintf(stderr, "t_fiber_rows: %d failure(s)\n", fails); return 1; }
    printf("t_fiber_rows: ok\n");
    return 0;
}
