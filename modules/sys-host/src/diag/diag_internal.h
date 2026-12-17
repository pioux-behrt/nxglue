// src/diag: the SDK diagnostics (include/syshost_diag.h, CONTRACTS 4.19). Internal declarations. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "syshost_diag.h"

extern SyshostDiagHost syshost__diag_h;   // the host table (zeroed = none)

void syshost__diag_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// a profile value X (UNIT_HEAP_SCALE ...): the port's lookup, SYSHOST_<X>, <profile prefix>_<X>, [hos] X, the port's
// defaults; NULL = not set (the library default applies)
const char *syshost__diag_setting(const char *x);
// guest memory (NULL = not mapped)
static inline void *syshost__diag_g2h(uint64_t a, uint64_t n) {
    return a && syshost__diag_h.g2h ? syshost__diag_h.g2h(syshost__diag_h.ctx, a, n) : (void *)0;
}
void syshost__heaps_reload(void);
