// The run-ident line at the kernel's first boot (proposal multi/20261125-run-ident): the kernel's title id,
// game code library id and host log around the kernel-free line (src/ident_line.c, nxglue_ident.h, NXGLUE_RT_ABI 7).
// SPDX-License-Identifier: MIT
#include "kernel/internal.h"
#include "nxglue_ident.h"

static void host_log(void *ctx, const char *line) {
    (void)ctx;
    if (nxrt_k.host.log) nxrt_k.host.log(nxrt_k.host.ctx, line);
    else fputs(line, stderr);
}

void nxrt_ident_log(void) {
    const NxrtGamelibTables *t = nxrt_gamelib_tables();
    nxrt_ident_line(nxrt_k.prof.title_id, t ? t->id : NULL, host_log, NULL);
}
