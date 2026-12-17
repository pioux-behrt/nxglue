// nxglue run-ident, kernel-free (core/rt CONTRACTS 14, NXGLUE_RT_ABI 7): the "[run-ident] v1" line that names what
// actually runs (the executable's and each mapped non-system library's path and GNU build id, the "nxglue" ELF notes
// of the libraries linked in, the port commit the link step wrote, the title and game code ids), for a port with no
// core/rt kernel (an outside renderer's port); the kernel writes it itself at its first boot. Bench and gate tools
// check it (scripts/run-ident-check.sh): a run without a matching line is UNVERIFIED. Linking needs only
// libnxglue_rt.a's ident_line.o (no kernel symbol). SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NXGLUE_IDENT_LINE_MAX 4096   // the line's size at most, '\n' and NUL included
typedef void (*NxglueIdentLogFn)(void *ctx, const char *line);   // line: one line ending in '\n'

// The line into buf (cap bytes, NUL-terminated, ending in '\n'; cut short to fit), every call; any thread. gamelib_id
// NULL or "": "-". Returns its length (0: buf NULL or cap 0).
size_t nxrt_ident_format(char *buf, size_t cap, uint64_t title_id, const char *gamelib_id);
// Once per process (the kernel's boot line included): the line to log(ctx, line), or stderr when log is NULL.
// 1: written now; 0: written before.
int nxrt_ident_line(uint64_t title_id, const char *gamelib_id, NxglueIdentLogFn log, void *ctx);

#ifdef __cplusplus
}
#endif
