// gfx-host: print what VRR detection reads (src/nvn/vrr.c): every lit output, then the pick for a refresh rate.
// Usage: vrr_probe [refresh_hz] [repeat]. Read-only (DRM GET ioctls). Builds alone: cc -O2 -Isrc/nvn tools/vrr_probe.c src/nvn/vrr.c -lm
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "vrr.h"

static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
int main(int argc, char **argv) {
    double hz = argc > 1 ? atof(argv[1]) : 0;
    int rep = argc > 2 ? atoi(argv[2]) : 1;
    GfxhostVrrOutput o[8];
    double t0 = now_us();
    int n = gfxhost__vrr_scan(o, 8);
    double t1 = now_us();
    if (n < 0) { printf("vrr_probe: no DRM card node could be opened\n"); }
    for (int i = 0; i < n; i++)
        printf("output %s: mode %.3f Hz, vrr_capable %d, VRR_ENABLED %d, EDID range %.0f-%.0f Hz\n", o[i].name, o[i].mode_hz,
               o[i].capable, o[i].active, o[i].min_hz, o[i].max_hz);
    printf("first scan %.0f us\n", t1 - t0);
    if (rep > 1) {
        double a = now_us();
        for (int i = 0; i < rep; i++) gfxhost__vrr_scan(o, 8);
        printf("scan (cached property names): %.1f us each over %d\n", (now_us() - a) / rep, rep);
    }
    GfxhostVrr s;
    gfxhost__vrr_probe(hz, &s);
    char line[96];
    gfxhost__vrr_text(GFXHOST_VRR_AUTO, &s, line, sizeof line);
    printf("pick for %.1f Hz: known %d, %s (outputs %d); auto -> %s; %s\n", hz, s.known, s.output, s.outputs,
           gfxhost__vrr_use(GFXHOST_VRR_AUTO, &s) ? "VRR ladder" : "divisor ladder", line);
    return 0;
}
