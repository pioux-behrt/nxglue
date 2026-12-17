// Emit: ir::Inst -> C (the only layer that prints C, design 1.1). SPDX-License-Identifier: MIT. guest-lifter's own code.
#pragma once

#include "../glgen_internal.hpp"
#include "../ir/inst.hpp"

namespace glgen {

// The integer instruction as the lifter's Insn, its registers in cw's form. pc: its address (pc-relative text: svc /
// brk / udf sites). simd_c: --simd c (the FPCR / FPSR system registers live in the Cpu struct) or asm (they are the
// host's). Op::Simd and the Op::Trap reasons other than NoGroup are the caller's.
Insn emit_int(const ir::Inst &i, uint64_t pc, bool simd_c, const CWriter &cw);

}  // namespace glgen
