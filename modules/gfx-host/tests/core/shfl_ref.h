// tests/core/shfl_ref.h: a reference model of Maxwell SHFL (IDX / UP / DOWN / BFLY) for t_core_shfl.c and shfl_gpu.c,
// written from the PTX ISA's shfl pseudo-code (NVIDIA's public documentation): lane, bval = b[4:0], cval = c[4:0],
// segmask = c[12:8], maxLane = (lane & segmask) | (cval & ~segmask), minLane = lane & segmask; UP j = lane - bval,
// pval = j >= maxLane; DOWN j = lane + bval, pval = j <= maxLane; BFLY j = lane ^ bval, pval = j <= maxLane; IDX
// j = minLane | (bval & ~segmask), pval = j <= maxLane; out of bounds the lane reads itself. Signed arithmetic, kept
// apart from the translator's helper on purpose. Then the host: the warp is the 32-lane slice of a subgroup of n lanes;
// a source lane past n (inactive on Maxwell: undefined) reads the invocation's own value, the predicate unchanged.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Maxwell: the source lane (0-31) of `lane` in its warp, and pval
static inline bool shfl_ref_lane(uint32_t mode, uint32_t lane, uint32_t b, uint32_t c, uint32_t *src_out) {
    int l = (int)(lane & 31), bval = (int)(b & 31), cval = (int)(c & 31), seg = (int)((c >> 8) & 31);
    int max_lane = (l & seg) | (cval & ~seg), min_lane = l & seg;
    int j;
    bool p;
    switch (mode & 3) {
    case 1: j = l - bval; p = j >= max_lane; break;          // UP
    case 2: j = l + bval; p = j <= max_lane; break;          // DOWN
    case 3: j = l ^ bval; p = j <= max_lane; break;          // BFLY
    default: j = min_lane | (bval & ~seg); p = j <= max_lane; // IDX
    }
    if (!p) j = l;
    if (src_out) *src_out = (uint32_t)j;
    return p;
}

// the host subgroup of n lanes (a power of two): host lane h's source lane, and Maxwell's pval
static inline bool shfl_ref_host(uint32_t mode, uint32_t h, uint32_t b, uint32_t c, uint32_t n, uint32_t *src_out) {
    uint32_t j;
    bool p = shfl_ref_lane(mode, h % 32, b, c, &j);
    uint32_t warp0 = h - h % 32, src = warp0 + j;
    *src_out = src < n ? src : h;
    return p;
}
