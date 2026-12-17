// tests/core/t_core_devinfo.c: the device-info table (src/nvn/devinfo.h) is the X1's measured one, index by index,
// and tests/data/nvn_queries.tsv says the same: a change to either fails here until both and this list agree.
// 0x00 / 0x01 (the API version, objects.c) are not in the table. No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "devinfo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The measured values (totk-pc-recomp / nx2android / DKRecomp, MIT; 0x00 / 0x01 unused here)
static const uint32_t want[0x5F] = {
    0, 0, 14, 65536, 256, 8, 16, 4, 16, 32, 16, 4, 4, 4, 16, 32, 32, 256, 256, 4, 8, 512, 256, 2, 256, 4096, 131072,
    16, 1536, 1024, 64, 1536, 65535, 65535, 65535, 8, 1048576, 4096, 16, 4096, 1, 1, 1, 262144, 15, 2048, 1, 1, 14,
    5, 1, 8, 8, 4, 32, 128, 32, 128, 65536, 1, 4, 16384, 134217728, 2048, 16384, 16384, 1, 1, 1, 1, 5, 1, 1, 1, 1,
    1, 1, 16, 1024, 32, 4096, 65536, 65536, 256, 16384, 262144, 4096, 1, 4, 2, 0, 4096, 16384, 4096, 128,
};

static void t_devinfo_pinned(void) {
    CHECK(GFXHOST_DEVINFO_X1_FIRST == 2 && GFXHOST_DEVINFO_X1_END == 0x5F);
    CHECK(sizeof nvn_devinfo_x1 / sizeof *nvn_devinfo_x1 == 0x5F);
    for (unsigned i = GFXHOST_DEVINFO_X1_FIRST; i < GFXHOST_DEVINFO_X1_END; i++) {
        if (nvn_devinfo_x1[i] != want[i]) fprintf(stderr, "devinfo[%#x] = %u, measured %u\n", i, nvn_devinfo_x1[i], want[i]);
        CHECK(nvn_devinfo_x1[i] == want[i]);
    }
    CHECK(nvn_devinfo_x1[0x36] == 32);  // (the ZCull save-area alignment a game spun on with 0)
}

static void t_devinfo_matches_queries_tsv(void) {
    FILE *f = fopen("tests/data/nvn_queries.tsv", "r");
    CHECK(f != NULL);
    if (!f) return;
    char ln[1024];
    unsigned seen = 0;
    while (fgets(ln, sizeof ln, f)) {
        unsigned i;
        char *v;
        if (sscanf(ln, "nvnDeviceGetInteger[%u]", &i) != 1 || i < GFXHOST_DEVINFO_X1_FIRST) continue;
        v = strchr(ln, '\t');
        v = v ? strchr(v + 1, '\t') : NULL;
        CHECK(v != NULL);
        if (!v) break;
        uint32_t tsv = (uint32_t)strtoul(v + 1, NULL, 0);
        uint32_t lib = i < GFXHOST_DEVINFO_X1_END ? nvn_devinfo_x1[i] : 0;
        if (tsv != lib) fprintf(stderr, "nvn_queries.tsv [%u] = %u, devinfo.h %u\n", i, tsv, lib);
        CHECK(tsv == lib);
        seen += i < GFXHOST_DEVINFO_X1_END;
    }
    fclose(f);
    CHECK(seen == GFXHOST_DEVINFO_X1_END - GFXHOST_DEVINFO_X1_FIRST);  // (a row for every measured index)
}

static const th_case cases[] = {
    TH_CASE(t_devinfo_pinned, "devinfo.h: the X1 table"),
    TH_CASE(t_devinfo_matches_queries_tsv, "CONTRACTS 5.3 nvn_queries.tsv"),
};
TH_MAIN(cases)
