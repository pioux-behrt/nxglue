// tools/sdkbind/tests/harness_jpeg.c: the image.jpegdec mode-F generator and the recorded-stream replay end to end:
// a dual build of nn::util::ReferSymbol + nn::image::JpegDecoder::Decode (L2, on its verified build list) against
// sys-host's real rows. The lifted twin of Decode is the row itself on real memory, so every input must agree and be
// comparable, and a row abort (an input the generator must never make) kills the test. The twin also counts the
// statuses, so the test sees that the inputs reach the success, damaged-stream and out-of-memory paths.
//   harness_jpeg <corpus file to write>   (then X_SDKDIFF_JPEG names it)
// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "nxglue_rt.h"
#include "syshost_sdk.h"
#include "sdkbind.h"
#include "sb_jpegw.h"

extern NxrtSdkPlan nxglue_sdk_plan;
void hle__ZN2nn4util11ReferSymbolEPKv(Cpu *c);
static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx, (void)n, (void)w; return (void *)(uintptr_t)a; }
static NxSdkEnv env = {sizeof env, NULL, g2h, NULL, NULL};
static NxSdkFn dec_row;
static unsigned long st_n[6];   // 0, -32, -33, -64, -65, other
void hle__ZN2nn4util11ReferSymbolEPKv__lifted(Cpu *c) { (void)c; }
void hle__ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m__lifted(Cpu *c) {
    int32_t s = ((int32_t (*)(const NxSdkEnv *, uint64_t, uint64_t, uint64_t, int32_t, uint64_t, uint64_t))dec_row)(
        &env, c->x[0], c->x[1], c->x[2], (int32_t)c->x[3], c->x[4], c->x[5]);
    st_n[s == 0 ? 0 : s == -32 ? 1 : s == -33 ? 2 : s == -64 ? 3 : s == -65 ? 4 : 5]++;
    c->x[0] = (uint32_t)s;
}

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: harness_jpeg <corpus file>\n"); return 2; }
    FILE *f = fopen(argv[1], "wb");   // 20 streams of our own writer, one with no SOFn, one too large at 1/8
    static uint8_t b[0x10000];
    for (int i = 0; f && i < 20; i++) {
        uint32_t W, H, n = (uint32_t)sbj_write(b, sizeof b, 0xC0FFEEull + (uint64_t)i * 0x9E3779B97F4A7C15ull, 200, 160, &W, &H);
        fwrite(&n, 4, 1, f), fwrite(b, 1, n, f);
    }
    static const uint8_t nosof[] = {0xFF, 0xD8, 0xFF, 0xFE, 0x00, 0x04, 'h', 'i', 0xFF, 0xD9};
    static const uint8_t huge[] = {0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x0B, 8, 0x23, 0x28, 0x23, 0x28, 1, 1, 0x11, 0, 0xFF, 0xD9};   // 9000 x 9000
    uint32_t n1 = sizeof nosof, n2 = sizeof huge;
    if (!f || fwrite(&n1, 4, 1, f) != 1 || fwrite(nosof, 1, n1, f) != n1 || fwrite(&n2, 4, 1, f) != 1 || fwrite(huge, 1, n2, f) != n2 || fclose(f)) {
        fprintf(stderr, "harness_jpeg: cannot write %s\n", argv[1]);
        return 2;
    }
    setenv("X_SDKDIFF_JPEG", argv[1], 1);
    int bad = 0;
    uint32_t n;
    const NxSdkRow *rows = syshost_sdk_table(&n);
    if (nxglue_sdk_plan.abi != NXRT_SDK_PLAN_ABI || nxglue_sdk_plan.n != 2) { printf("harness_jpeg: plan abi %u n %u\n", nxglue_sdk_plan.abi, nxglue_sdk_plan.n); return 1; }
    for (uint32_t i = 0; i < nxglue_sdk_plan.n; i++) {
        const NxrtSdkPlanEntry *e = &nxglue_sdk_plan.entries[i];
        for (uint32_t k = 0; k < n; k++)
            if (sb_hash(rows[k].mangled) == e->name_hash && sb_hash(rows[k].sig) == e->sig_hash && rows[k].tier == e->tier)
                nxglue_sdk_plan.slots[i].fn = (NxrtSdkFn)rows[k].fn, nxglue_sdk_plan.slots[i].env = &env;
        if (!nxglue_sdk_plan.slots[i].fn) { printf("harness_jpeg: plan entry %u has no row\n", i); bad++; }
        nxglue_sdk_plan.slots[i].skip = (int32_t)(NXRT_SDK_DIFF | 2000u << 16 | 1u);
    }
    for (uint32_t k = 0; k < n; k++) if (!strcmp(rows[k].mangled, "_ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m")) dec_row = rows[k].fn;
    if (!dec_row) { printf("harness_jpeg: no Decode row\n"); return 1; }
    static Cpu c;
    c.x[0] = 0x1234;
    hle__ZN2nn4util11ReferSymbolEPKv(&c);   // (the first mode-F call: the replay, then every row's synthetic inputs)
    printf("harness_jpeg: statuses 0:%lu -32:%lu -33:%lu -64:%lu -65:%lu other:%lu\n", st_n[0], st_n[1], st_n[2], st_n[3], st_n[4], st_n[5]);
    if (!st_n[0] || !st_n[1] || !st_n[3] || st_n[5]) { printf("harness_jpeg: the inputs miss a path (want 0, -32 and -64; no other)\n"); bad++; }
    printf("harness_jpeg: %s\n", bad ? "FAIL" : "ok");
    return bad != 0;
}
