// core/port: the app's main() and the guest window reservation (ports-in-monorepo U1, CONTRACTS core/port 2.4). In the
// port archive on purpose: the C start-up's reference to main pulls this object into every app link, once, whatever
// number of port units it holds (was each port's nxglue_port_a64.h / _a32.h instantiation). A program with its own
// main() (the core/port tests) never pulls it in. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "port_int.h"

// The guest windows, before anything else maps there (re-exec on a collision): one range per group of overlapping unit
// layouts (nxglue_app__guest_windows). A64 units share the start but may end apart (one reservation per distinct layout
// made the second overlap the first and fail: FATAL "guest address range ... is not free" for any --port); an A32
// unit's window (the low 4 GB) is a range of its own (owner 12-13: one executable holds A64 and A32 units).
__attribute__((constructor(101))) static void nxglue_app__reserve(void) {
    uint64_t lo[8], hi[8];
    const NxgluePort *p;
    int k = nxglue_app__guest_windows(lo, hi, 8, &p);
    if (k < 0) { fprintf(stderr, "FATAL: more than 8 distinct guest windows in this app\n"); exit(1); }
    for (int i = 0; i < k; i++) nxglue_port__reserve_window(p, lo[i], hi[i]);
}

int main(int argc, char **argv) { return nxglue_app_main(argc, argv); }
