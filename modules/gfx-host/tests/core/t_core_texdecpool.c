// SPDX-License-Identifier: MIT
// make test-core: the decode pool (src/nvn/texdec_pool.c, NXGLUE_DEBUG_TUNE=texdec_async): a level decoded in strips on worker
// threads is bit-identical to one inline texdec_decode call (ASTC 4x4 / 6x6 / 8x8 / 10x5, BC1 / BC4 / BC5 / BC7,
// sizes that are not a multiple of the block or of the strip, 3D slices), with several jobs queued at once, the waiting
// thread helping, and a timed wait that gives up.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "texdec.h"
#include "texdec_pool.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rng(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }

typedef struct { TexDec d; uint32_t w, h, nd; } Case;

int main(void) {
    TexDec bc1, bc4, bc5, bc7;
    if (!texdec_bc_for(0x42, false, &bc1) || !texdec_bc_for(0x4A, false, &bc4) || !texdec_bc_for(0x4C, true, &bc5) ||
        !texdec_bc_for(0x4D, false, &bc7)) {
        printf("FAIL: BC formats\n");
        return 1;
    }
    Case cs[] = {{texdec_astc(4, 4, false), 1024, 1024, 1}, {texdec_astc(6, 6, true), 1001, 703, 1},
                 {texdec_astc(8, 8, false), 2048, 517, 1}, {texdec_astc(10, 5, false), 37, 2900, 1},
                 {texdec_astc(8, 8, true), 3, 3, 1},       {bc1, 1027, 999, 3},
                 {bc4, 513, 2049, 1},                      {bc5, 64, 64, 2},
                 {bc7, 1500, 1100, 1}};
    enum { N = sizeof cs / sizeof cs[0] };
    CHECK(tdp_start(4) == 4, "4 threads");
    CHECK(tdp_start(9) == 4, "started once");
    uint8_t *ref[N];
    TdpJob *jobs[N];
    uint64_t s = 12345;
    for (int i = 0; i < N; i++) {
        const Case *c = &cs[i];
        uint64_t wb = (c->w + c->d.bw - 1) / c->d.bw, hb = (c->h + c->d.bh - 1) / c->d.bh, bslice = wb * hb * c->d.bpb;
        uint8_t *blk = malloc(bslice * c->nd);
        for (uint64_t k = 0; k < bslice * c->nd; k += 8) { uint64_t v = rng(&s); memcpy(blk + k, &v, 8); }
        uint64_t slice = (uint64_t)c->w * c->h * c->d.out_bpp;
        ref[i] = malloc(slice * c->nd);
        for (uint32_t z = 0; z < c->nd; z++) texdec_decode(&c->d, blk + z * bslice, c->w, c->h, ref[i] + z * slice);
        jobs[i] = tdp_job_new(&c->d, blk, c->w, c->h, c->nd, bslice);  // (the job owns blk now)
    }
    for (int i = 0; i < N; i++) tdp_submit(jobs[i]);
    // the last job first: the waiting thread decodes older strips meanwhile
    tdp_wait(jobs[N - 1]);
    CHECK(tdp_done(jobs[N - 1]), "wait");
    for (int i = 0; i < N; i++) {
        tdp_wait(jobs[i]);
        const Case *c = &cs[i];
        uint64_t bytes = (uint64_t)c->w * c->h * c->d.out_bpp * c->nd;
        CHECK(!memcmp(jobs[i]->out, ref[i], bytes), "case %d (%s %ux%ux%u, %u strips): pool decode differs", i,
              texdec_name(&c->d), c->w, c->h, c->nd, jobs[i]->nparts);
        CHECK(jobs[i]->nparts >= c->nd, "case %d strips", i);
        tdp_job_free(jobs[i]);
        free(ref[i]);
    }
    {   // a deadline in the past: gives up at once unless done; then a real wait finishes it
        uint64_t bs = 256 * 256 * 16;
        uint8_t *blk = malloc(bs);
        for (uint64_t k = 0; k < bs; k += 8) { uint64_t v = rng(&s); memcpy(blk + k, &v, 8); }
        TexDec a = texdec_astc(4, 4, false);
        TdpJob *j = tdp_job_new(&a, blk, 1024, 1024, 1, bs);
        tdp_submit(j);
        bool r = tdp_wait_until(j, texdec_now_ns() - 1);
        CHECK(r == tdp_done(j) || r == false, "timed wait");
        CHECK(tdp_wait_until(j, texdec_now_ns() + 10000000000ull), "timed wait completes");
        tdp_job_free(j);
    }
    TdpStats st = tdp_stats();
    CHECK(st.jobs == N + 1 && st.parts > N, "statistics %llu jobs %llu strips", (unsigned long long)st.jobs, (unsigned long long)st.parts);
    if (fails) { printf("t_core_texdecpool: %d FAILED\n", fails); return 1; }
    printf("PASS t_core_texdecpool (%d levels in %llu strips on 4 threads + the waiter (%llu strips), bit-identical)\n", N,
           (unsigned long long)st.parts, (unsigned long long)st.helped);
    return 0;
}
