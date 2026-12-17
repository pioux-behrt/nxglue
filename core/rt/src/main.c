// nxrt_main: the run loop of a port on the nxglue core. This is the one file of the archive that calls the core
// (nxglue_run, nxglue_idle_pump, nxglue_quit, nxglue_quitting). SPDX-License-Identifier: MIT
#include "kernel/internal.h"
#include "nxglue.h"

int nxrt_main(const NxrtConfig *cfg) {
    NxrtErr e = nxrt_init(cfg);
    if (e) return (int)e;
    for (;;) {
        e = nxrt_boot(nxrt_k.cfg.data_root);
        if (e) FATAL("the game could not be started (error %d)\n", (int)e);
        nxglue_run();   // returns for a reboot; a quit ends the process inside the core
        if (nxglue_quitting()) return 0;
        nxrt_teardown(nxrt_k.cfg.idle ? nxrt_k.cfg.idle : nxglue_idle_pump);   // (the bounded pump, never an unbounded drain)
        if (nxglue_quitting()) return 0;
    }
}
