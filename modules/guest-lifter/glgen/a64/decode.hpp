// AArch64 decode: uint32_t word, pc -> ir::Inst. SPDX-License-Identifier: MIT.
// Derived from LASRecomp runtime/gen/lifter.cpp at 3dcde482 (PR #861), Copyright (c) 2026 Peiikai, MIT License (see
// tools/guest-lifter/LICENSE and cpp/NOTICE): the decode half of its Lifter, restructured (glgen rewrite step 3).
// Pure and total: every word decodes to something (unknown encodings are Op::Trap with a reason), no allocation.
#pragma once

#include "../expected.hpp"
#include "../ir/inst.hpp"

#include <string>

namespace glgen::a64 {

ir::Inst decode(uint32_t w, uint64_t pc) noexcept;

// The decode boundary as a value (series G): the Inst, or why it is an encoding the lifter does not translate.
// Op::Trap with Why::NoGroup (padding, data words) is a value: it lifts to rt_udf, it is not an error.
Expected<ir::Inst, ir::Why> try_decode(uint32_t w, uint64_t pc) noexcept;

namespace detail {
constexpr uint64_t ones(int n) { return n >= 64 ? ~0ull : ((1ull << n) - 1); }
constexpr uint64_t ror(uint64_t v, int r, int size) {
    r %= size;
    return r ? (((v >> r) | (v << (size - r))) & ones(size)) : v;
}
constexpr uint64_t replicate(uint64_t v, int esize, int size) {
    uint64_t out = 0;
    for (int i = 0; i < size; i += esize) out |= v << i;
    return out;
}
constexpr int bit_length(uint64_t x) {
    int n = 0;
    while (x) n++, x >>= 1;
    return n;
}
}  // namespace detail

// DecodeBitMasks (ARM ARM): false for a reserved encoding. constexpr: decode.cpp checks known masks at compile time.
constexpr bool bit_masks(int N, int imms, int immr, int size, bool immediate, uint64_t &wmask, uint64_t &tmask) noexcept {
    using namespace detail;
    int x = (N << 6) | (~imms & 0x3F);
    if (x == 0) return false;
    int length = bit_length((uint64_t)x) - 1;
    if (length < 1) return false;
    int levels = (int)ones(length);
    if (immediate && (imms & levels) == levels) return false;
    int S = imms & levels, Rr = immr & levels;
    int d = ((S - Rr) & 0x3F) & levels;
    int esize = 1 << length;
    wmask = replicate(ror(ones(S + 1), Rr, esize), esize, size);
    tmask = replicate(ones(d + 1), esize, size);
    return true;
}

// The reason text of a trap (what the generated C names in its comment, and --lift-words prints).
std::string why_text(ir::Why why, uint32_t w);

}  // namespace glgen::a64
