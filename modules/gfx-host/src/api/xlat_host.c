// gfx-host: the translator's host services inside the B2 library. Built with xlat_shim.h like the
// translator itself, so it sees host.h's table under the shim's name. The translator asks for its GFXHOST_*
// options through the table's setting lookup; the answers are the library's translator options for the process
// (xlat.c sets them once, before the first translation, under the translator's lock), never the environment.
// SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <string.h>

#include "../nvn/host.h"
#include "xlat_opts.h"

GfxhostXlatOpts gfxhost__xlat_opts;

static const char *setting(void *ctx, const char *key) {
    (void)ctx;
    const GfxhostXlatOpts *o = &gfxhost__xlat_opts;
    if (!strcmp(key, "NXGLUE_DEBUG_FEATURE:static_stacks") || !strcmp(key, "NXGLUE_DEBUG_FEATURE:structure")) return o->structured ? "1" : "0";
    if (!strcmp(key, "NXGLUE_DEBUG_FEATURE:inline_c1") || !strcmp(key, "NXGLUE_DEBUG_FEATURE:push_cb")) return o->push ? "1" : "0";
    if (!strcmp(key, "NXGLUE_DEBUG_FEATURE:cb_vec4")) return o->cb_vec4 ? "1" : "0";
    if (!strcmp(key, "NXGLUE_DEBUG_FEATURE:cb_rows")) return o->cb_rows >= 2 ? "2" : o->cb_rows ? "1" : "0";
    return NULL;   // every other option: the translator's default (the stage-A core's with no variable set)
}
GfxhostHost gfxhost__xlat_host = { .setting = setting };

int gfxhost__xlat_fprintf(FILE *f, const char *fmt, ...) {
    if (f == stderr) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}
