// AArch64 decode (integer groups): word, pc -> ir::Inst. SPDX-License-Identifier: MIT.
// Derived from LASRecomp runtime/gen/lifter.cpp at 3dcde482 (PR #861), Copyright (c) 2026 Peiikai, MIT License (see
// tools/guest-lifter/LICENSE and cpp/NOTICE), with guest-lifter's deltas (the exclusive pairs and the CAS family).
// The group tests run in the same order as the lifter's, so a word lands in the same case and an unhandled one gives
// the same reason. FP/SIMD loads, stores and data processing and CRC32 are Op::Simd: printed from the word.
#include "decode.hpp"

#include "../glgen_internal.hpp"

#include <iterator>
#include <string_view>

namespace glgen::a64 {

using namespace ir;

namespace {

constexpr uint32_t f(uint32_t w, int lo, int n) { return (w >> lo) & ((1u << n) - 1); }
constexpr int64_t sx(uint64_t v, int n) { return (v & (1ull << (n - 1))) ? (int64_t)v - (int64_t)(1ull << n) : (int64_t)v; }

Inst mk(Op op) {
    Inst i{};
    i.op = op;
    return i;
}
Inst trap(Why why) {
    Inst i = mk(Op::Trap);
    i.why = why;
    return i;
}
Reg r5(uint32_t w, int lo) { return Reg{(uint8_t)f(w, lo, 5)}; }


Inst dp_imm(uint32_t w, uint64_t pc) {
    int op = (int)f(w, 23, 3), sf = (int)f(w, 31, 1);
    Inst i{};
    i.sf = sf;
    i.rd = r5(w, 0), i.rn = r5(w, 5);
    if (op == 0 || op == 1) {  // PC-relative
        int64_t imm = sx(((uint64_t)f(w, 5, 19) << 2) | f(w, 29, 2), 21);
        i.op = Op::Adr;
        i.imm = f(w, 31, 1) ? (pc & ~0xFFFull) + ((uint64_t)imm << 12) : pc + (uint64_t)imm;
        return i;
    }
    if (op == 2) {  // add/sub imm
        i.op = Op::AddImm;
        i.sub = (uint8_t)f(w, 30, 1), i.setflags = f(w, 29, 1);
        i.imm = (uint64_t)f(w, 10, 12) << (f(w, 22, 1) ? 12 : 0);
        return i;
    }
    if (op == 4) {  // logical imm
        int N = (int)f(w, 22, 1);
        if (!sf && N) return trap(Why::LogicImmN32);
        uint64_t wm, tm;
        if (!bit_masks(N, (int)f(w, 10, 6), (int)f(w, 16, 6), sf ? 64 : 32, true, wm, tm)) return trap(Why::ReservedBitmask);
        i.op = Op::LogicImm;
        i.sub = (uint8_t)f(w, 29, 2), i.imm = wm;
        return i;
    }
    if (op == 5) {  // move wide
        int opc = (int)f(w, 29, 2), hw = (int)f(w, 21, 2);
        if (!sf && hw > 1) return trap(Why::MovwHw);
        if (opc == 1) return trap(Why::MovwOpc);
        i.op = Op::MovWide;
        i.sub = (uint8_t)opc, i.shift_amt = (uint8_t)hw, i.imm = (uint64_t)f(w, 5, 16) << (hw * 16);
        return i;
    }
    if (op == 6) {  // bitfield
        int opc = (int)f(w, 29, 2), N = (int)f(w, 22, 1), immr = (int)f(w, 16, 6), imms = (int)f(w, 10, 6);
        if (N != sf) return trap(Why::BitfieldN);
        uint64_t wm, tm;
        if (!bit_masks(N, imms, immr, sf ? 64 : 32, false, wm, tm)) return trap(Why::ReservedBitmask);
        if (opc == 3) return trap(Why::BitfieldOpc);
        i.op = Op::Bitfield;
        i.sub = (uint8_t)opc, i.shift_amt = (uint8_t)immr, i.bit = (uint8_t)imms;
        return i;
    }
    if (op == 7) {  // EXTR
        i.op = Op::Extract;
        i.rm = r5(w, 16), i.shift_amt = (uint8_t)f(w, 10, 6);
        return i;
    }
    return trap(Why::DpImm);
}

Inst sysreg(uint32_t w, bool L) {
    int op0 = (int)f(w, 19, 2), op1 = (int)f(w, 16, 3), crn = (int)f(w, 12, 4), crm = (int)f(w, 8, 4), op2 = (int)f(w, 5, 3);
    auto is = [&](int a, int b, int c, int d, int e) { return op0 == a && op1 == b && crn == c && crm == d && op2 == e; };
    int s = -1;
    if (L) {
        if (is(3, 3, 13, 0, 3)) s = Tpidrro;
        else if (is(3, 3, 13, 0, 2)) s = Tpidr;
        else if (is(3, 3, 14, 0, 0)) s = Cntfrq;
        else if (is(3, 3, 14, 0, 1)) s = Cntpct;
        else if (is(3, 3, 14, 0, 2)) s = Cntvct;
        else if (is(3, 3, 4, 2, 0)) s = Nzcv;
        else if (is(3, 3, 4, 4, 0)) s = Fpcr;
        else if (is(3, 3, 4, 4, 1)) s = Fpsr;
        else if (is(3, 3, 0, 0, 7)) s = Dczid;
        else if (is(3, 3, 0, 0, 1)) s = Ctr;
        if (s < 0) return trap(Why::MrsKey);
    } else {
        if (is(3, 3, 13, 0, 2)) s = Tpidr;
        else if (is(3, 3, 4, 2, 0)) s = Nzcv;
        else if (is(3, 3, 4, 4, 0)) s = Fpcr;
        else if (is(3, 3, 4, 4, 1)) s = Fpsr;
        if (s < 0) return trap(Why::MsrKey);
    }
    Inst i = mk(L ? Op::Mrs : Op::Msr);
    i.sub = (uint8_t)s, i.rd = r5(w, 0);
    return i;
}

Inst system(uint32_t w) {
    int L = (int)f(w, 21, 1), op0 = (int)f(w, 19, 2), op1 = (int)f(w, 16, 3), crn = (int)f(w, 12, 4),
        crm = (int)f(w, 8, 4), op2 = (int)f(w, 5, 3), rt = (int)f(w, 0, 5);
    if (op0 == 0 && !L) {
        if (crn == 2 && op1 == 3 && rt == 31) {
            Inst i = mk(Op::Nop);
            i.sub = Hint;
            return i;
        }
        if (crn == 3 && op1 == 3 && rt == 31) {
            Inst i = mk(Op::Barrier);
            i.sub = op2 == 2 ? 1 : 0;
            return i;
        }
        return trap(Why::PstateSystem);
    }
    if (op0 == 1) {  // SYS
        if (!L && op1 == 3 && crn == 7 && crm == 4 && op2 == 1) {
            Inst i = mk(Op::DcZva);
            i.rd = Reg{(uint8_t)rt};
            return i;
        }
        Inst i = mk(Op::Nop);
        i.sub = CacheMaint;
        return i;
    }
    return sysreg(w, L);
}

Inst branch_sys(uint32_t w, uint64_t pc) {
    if (f(w, 26, 5) == 0b00101) {  // B / BL
        Inst i = mk(f(w, 31, 1) ? Op::Bl : Op::B);
        i.imm = pc + (uint64_t)(sx(f(w, 0, 26), 26) * 4);
        return i;
    }
    if (f(w, 25, 7) == 0b0101010 && !f(w, 4, 1)) {  // B.cond
        int cond = (int)f(w, 0, 4);
        Inst i = mk(cond >= 14 ? Op::B : Op::BCond);
        i.cond = (Cond)cond, i.imm = pc + (uint64_t)(sx(f(w, 5, 19), 19) * 4);
        return i;
    }
    if (f(w, 25, 6) == 0b011010) {  // CBZ / CBNZ
        Inst i = mk(Op::Cbz);
        i.sf = f(w, 31, 1), i.ext = f(w, 24, 1), i.rd = r5(w, 0);
        i.imm = pc + (uint64_t)(sx(f(w, 5, 19), 19) * 4);
        return i;
    }
    if (f(w, 25, 6) == 0b011011) {  // TBZ / TBNZ
        Inst i = mk(Op::Tbz);
        i.bit = (uint8_t)((f(w, 31, 1) << 5) | f(w, 19, 5)), i.ext = f(w, 24, 1), i.rd = r5(w, 0);
        i.imm = pc + (uint64_t)(sx(f(w, 5, 14), 14) * 4);
        return i;
    }
    if (f(w, 25, 7) == 0b1101011) {  // branch register
        int opc = (int)f(w, 21, 4);
        if (f(w, 16, 5) != 31 || f(w, 10, 6) || f(w, 0, 5)) return trap(Why::BranchRegVariant);
        if (opc > 2) return trap(Why::BranchRegOpc);
        Inst i = mk(opc == 0 ? Op::Br : opc == 1 ? Op::Blr : Op::Ret);
        i.rn = r5(w, 5);
        return i;
    }
    if (f(w, 24, 8) == 0b11010100) {  // exception generation
        int opc = (int)f(w, 21, 3), ll = (int)f(w, 0, 5);
        if (!((opc == 0 && ll == 1) || (opc == 1 && ll == 0))) return trap(Why::Exception);
        Inst i = mk(opc == 0 ? Op::Svc : Op::Brk);
        i.imm = f(w, 5, 16);
        return i;
    }
    if (f(w, 22, 10) == 0b1101010100) return system(w);
    return trap(Why::BranchSys);
}

Inst ldst_excl(uint32_t w) {
    int size = (int)f(w, 30, 2), o2 = (int)f(w, 23, 1), L = (int)f(w, 22, 1), o1 = (int)f(w, 21, 1);
    Inst i = mk(Op::Excl);
    i.size = (uint8_t)size, i.rm = r5(w, 16), i.rn = r5(w, 5), i.rd = r5(w, 0), i.ra = r5(w, 10);
    if (o1) {
        if (o2 == 0 && size >= 2) i.sub = L ? Ldxp : Stxp;
        else if (i.ra.n != 31) return trap(Why::CasRt2);
        else i.sub = o2 == 0 ? Casp : Cas;
    } else if (o2 == 0) {
        i.sub = L ? Ldx : Stx;
    } else {
        i.sub = L ? Lda : Stl;
    }
    return i;
}

Inst ldst_pair(uint32_t w) {
    int opc = (int)f(w, 30, 2);
    if (opc == 3) return trap(Why::PairOpc3);
    Inst i = mk(Op::Pair);
    i.sub = (uint8_t)opc, i.wback = f(w, 23, 2), i.ext = f(w, 22, 1);
    i.ra = r5(w, 10), i.rn = r5(w, 5), i.rd = r5(w, 0);
    i.imm = (uint64_t)(sx(f(w, 15, 7), 7) * (1 << (opc == 2 ? 3 : 2)));
    return i;
}

Inst ldst_reg(uint32_t w) {
    int size = (int)f(w, 30, 2), opc = (int)f(w, 22, 2);
    Inst i = mk(Op::LdSt);
    i.size = (uint8_t)size, i.sub = (uint8_t)opc, i.rn = r5(w, 5), i.rd = r5(w, 0);
    if (f(w, 24, 2) == 1) {
        i.shift_kind = UImm, i.imm = (uint64_t)f(w, 10, 12) << size;
    } else {
        int kind = (int)f(w, 10, 2);
        if (f(w, 21, 1)) {
            if (kind != 2) return trap(Why::LdStRegAtomic);
            int option = (int)f(w, 13, 3);
            if (option != 2 && option != 3 && option != 6 && option != 7) return trap(Why::LdStRegOption);
            i.shift_kind = RegExt, i.rm = r5(w, 16), i.ext = option, i.shift_amt = (uint8_t)(f(w, 12, 1) ? size : 0);
        } else {
            i.imm = (uint64_t)sx(f(w, 12, 9), 9);
            i.shift_kind = kind == 0 || kind == 2 ? Unscaled : kind == 1 ? Post : Pre;
        }
    }
    if (opc >= 2 && size == 3) {
        Inst p = mk(Op::Nop);
        p.sub = Prfm;
        return p;
    }
    if (size == 2 && opc == 3) return trap(Why::LdStSize2Opc3);
    return i;
}

Inst ldst(uint32_t w, uint64_t pc) {
    if (f(w, 26, 1)) {
        Inst i = mk(Op::Simd);
        i.sub = SimdLdSt;
        return i;
    }
    if (f(w, 24, 6) == 0b001000) return ldst_excl(w);
    if (f(w, 27, 3) == 0b011 && f(w, 24, 2) == 0) {  // literal
        int opc = (int)f(w, 30, 2);
        if (opc == 3) {
            Inst p = mk(Op::Nop);
            p.sub = Prfm;
            return p;
        }
        Inst i = mk(Op::LoadLiteral);
        i.sub = (uint8_t)opc, i.rd = r5(w, 0), i.imm = pc + (uint64_t)(sx(f(w, 5, 19), 19) * 4);
        return i;
    }
    if (f(w, 27, 3) == 0b101) return ldst_pair(w);
    if (f(w, 27, 3) == 0b111) return ldst_reg(w);
    return trap(Why::LdSt);
}

Inst dp_reg(uint32_t w) {
    Inst i{};
    i.sf = f(w, 31, 1);
    i.rd = r5(w, 0), i.rn = r5(w, 5), i.rm = r5(w, 16);
    if (!f(w, 28, 1)) {
        if (f(w, 24, 4) == 0b1010) {  // logical shifted
            int amt = (int)f(w, 10, 6);
            if (!i.sf && amt >= 32) return trap(Why::LogicalShiftAmount);
            i.op = Op::Logic;
            i.sub = (uint8_t)f(w, 29, 2), i.shift_kind = (uint8_t)f(w, 22, 2), i.ext = f(w, 21, 1), i.shift_amt = (uint8_t)amt;
            return i;
        }
        if (f(w, 24, 4) == 0b1011) {  // add/sub shifted or extended
            i.sub = (uint8_t)f(w, 30, 1), i.setflags = f(w, 29, 1);
            if (f(w, 21, 1) == 0) {
                if (f(w, 22, 2) == 3) return trap(Why::AddShiftRor);
                i.op = Op::AddReg;
                i.shift_kind = (uint8_t)f(w, 22, 2), i.shift_amt = (uint8_t)f(w, 10, 6);
            } else {
                if (f(w, 22, 2)) return trap(Why::AddExtOpt);
                i.op = Op::AddExt;
                i.ext = f(w, 13, 3), i.shift_amt = (uint8_t)f(w, 10, 3);
            }
            return i;
        }
        return trap(Why::DpReg);
    }
    int op2 = (int)f(w, 21, 4);
    if (f(w, 24, 4) == 0b1011) {  // 3-source
        int op31 = (int)f(w, 21, 3);
        if (f(w, 29, 2)) return trap(Why::Dp3Op54);
        if (op31 != 0 && op31 != 1 && op31 != 5 && op31 != 2 && op31 != 6) return trap(Why::Dp3);
        i.op = op31 == 2 || op31 == 6 ? Op::MulHigh : Op::MulAdd;
        i.sub = (uint8_t)op31, i.ext = f(w, 15, 1), i.ra = r5(w, 10);
        return i;
    }
    if (op2 == 0) {  // add/sub with carry
        i.op = Op::Adc;
        i.sub = (uint8_t)f(w, 30, 1), i.setflags = f(w, 29, 1);
        return i;
    }
    if (op2 == 2) {  // conditional compare
        i.op = Op::CondCmp;
        i.sub = (uint8_t)f(w, 30, 1), i.ext = f(w, 11, 1), i.cond = (Cond)f(w, 12, 4), i.imm = f(w, 0, 4);
        return i;
    }
    if (op2 == 4) {  // conditional select
        int op = (int)f(w, 30, 1), o2 = (int)f(w, 10, 2);
        if (o2 > 1) return trap(Why::CselVariant);
        i.op = Op::CondSel;
        i.sub = (uint8_t)(op * 2 + o2), i.cond = (Cond)f(w, 12, 4);
        return i;
    }
    if (op2 == 6) {
        int opcode = (int)f(w, 10, 6);
        if (f(w, 30, 1)) {  // 1-source
            if (f(w, 16, 5)) return trap(Why::Dp1Opcode2);
            if (opcode > 5 || (opcode == 3 && !i.sf)) return trap(Why::Dp1);
            i.op = Op::Dp1;
            i.sub = (uint8_t)opcode;
            return i;
        }
        if (16 <= opcode && opcode <= 23) {  // CRC32: the host has the same instruction
            Inst c = mk(Op::Simd);
            c.sub = Crc;
            return c;
        }
        if (opcode != 2 && opcode != 3 && (opcode < 8 || opcode > 11)) return trap(Why::Dp2);
        i.op = Op::Dp2;
        i.sub = (uint8_t)opcode;
        return i;
    }
    return trap(Why::DpReg);
}

}  // namespace

// DecodeBitMasks at compile time (series G): masks the ARM ARM lists, and the reserved forms
consteval uint64_t mask_of(int N, int imms, int immr, int size) {
    uint64_t wm = 0, tm = 0;
    return bit_masks(N, imms, immr, size, true, wm, tm) ? wm : 0xdeadull;
}
static_assert(mask_of(1, 0, 0, 64) == 1);                                    // #0x1
static_assert(mask_of(1, 7, 0, 64) == 0xff);                                 // #0xff
static_assert(mask_of(1, 0, 1, 64) == 0x8000000000000000ull);                // #0x8000000000000000
static_assert(mask_of(0, 0b111100, 0, 32) == 0x55555555);                    // #0x55555555 (esize 2)
static_assert(mask_of(0, 0b110000, 0, 64) == 0x0101010101010101ull);         // #0x0101.. (esize 8)
static_assert(mask_of(0, 0b111111, 0, 32) == 0xdead && mask_of(1, 63, 0, 64) == 0xdead);  // reserved: all ones

Inst decode(uint32_t w, uint64_t pc) noexcept {
    int op0 = (int)f(w, 25, 4);
    if ((op0 & 0b1110) == 0b1000) return dp_imm(w, pc);
    if ((op0 & 0b1110) == 0b1010) return branch_sys(w, pc);
    if ((op0 & 0b0101) == 0b0100) return ldst(w, pc);
    if ((op0 & 0b0111) == 0b0101) return dp_reg(w);
    if ((op0 & 0b0111) == 0b0111) {
        Inst i = mk(Op::Simd);
        i.sub = SimdDp;
        return i;
    }
    return trap(Why::NoGroup);  // padding, trap words (e7ffdefe), header data: a trap if ever executed
}

namespace {
enum class WhyForm : uint8_t { Empty, Plain, Hex, Key };  // the text alone, + the word (08x), + the system register key
struct WhyRow {
    Why why;
    WhyForm form;
    std::string_view text;
};
constexpr WhyRow WHY_ROWS[] = {
    {Why::None, WhyForm::Empty, ""},
    {Why::NoGroup, WhyForm::Empty, ""},
    {Why::ReservedBitmask, WhyForm::Plain, "reserved bitmask"},
    {Why::LogicImmN32, WhyForm::Plain, "logical imm N=1 32-bit"},
    {Why::MovwHw, WhyForm::Plain, "movw hw"},
    {Why::MovwOpc, WhyForm::Plain, "movw opc"},
    {Why::BitfieldN, WhyForm::Plain, "bitfield N"},
    {Why::BitfieldOpc, WhyForm::Plain, "bitfield opc"},
    {Why::DpImm, WhyForm::Hex, "dp_imm "},
    {Why::BranchRegVariant, WhyForm::Plain, "branch reg variant"},
    {Why::BranchRegOpc, WhyForm::Plain, "branch reg opc"},
    {Why::Exception, WhyForm::Plain, "exception"},
    {Why::BranchSys, WhyForm::Hex, "branch_sys "},
    {Why::PstateSystem, WhyForm::Hex, "pstate/system "},
    {Why::MrsKey, WhyForm::Key, "mrs "},
    {Why::MsrKey, WhyForm::Key, "msr "},
    {Why::LdSt, WhyForm::Hex, "ldst "},
    {Why::CasRt2, WhyForm::Plain, "cas Rt2"},
    {Why::PairOpc3, WhyForm::Plain, "pair opc 3"},
    {Why::LdStRegAtomic, WhyForm::Plain, "ldst reg atomic/pac"},
    {Why::LdStRegOption, WhyForm::Plain, "ldst reg option"},
    {Why::LdStSize2Opc3, WhyForm::Plain, "ldst size2 opc3"},
    {Why::LogicalShiftAmount, WhyForm::Plain, "logical shift amount"},
    {Why::AddShiftRor, WhyForm::Plain, "add shift ror"},
    {Why::AddExtOpt, WhyForm::Plain, "add ext opt"},
    {Why::DpReg, WhyForm::Hex, "dp_reg "},
    {Why::Dp3Op54, WhyForm::Plain, "dp3 op54"},
    {Why::Dp3, WhyForm::Plain, "dp3"},
    {Why::CselVariant, WhyForm::Plain, "csel variant"},
    {Why::Dp1Opcode2, WhyForm::Plain, "dp1 opcode2"},
    {Why::Dp1, WhyForm::Plain, "dp1"},
    {Why::Dp2, WhyForm::Plain, "dp2"},
};
// one row per Why, in enum order (a new Why without a text, or a moved row, stops the build)
consteval bool why_rows_ok() {
    for (size_t k = 0; k < std::size(WHY_ROWS); k++)
        if (to_underlying(WHY_ROWS[k].why) != k || (WHY_ROWS[k].form != WhyForm::Empty && WHY_ROWS[k].text.empty())) return false;
    return to_underlying(Why::Dp2) + 1u == std::size(WHY_ROWS);
}
static_assert(why_rows_ok(), "WHY_ROWS: one row per ir::Why, in order");
}  // namespace

std::string why_text(Why why, uint32_t w) {
    const WhyRow &r = WHY_ROWS[to_underlying(why) < std::size(WHY_ROWS) ? to_underlying(why) : 0];
    std::string t(r.text);
    switch (r.form) {
        case WhyForm::Empty: case WhyForm::Plain: return t;
        case WhyForm::Hex: return t + hex08(w);
        case WhyForm::Key:  // the system register key as the lifter printed its tuple
            return t + "(" + std::to_string(f(w, 19, 2)) + ", " + std::to_string(f(w, 16, 3)) + ", " + std::to_string(f(w, 12, 4)) +
                   ", " + std::to_string(f(w, 8, 4)) + ", " + std::to_string(f(w, 5, 3)) + ")";
    }
    return t;
}

Expected<Inst, Why> try_decode(uint32_t w, uint64_t pc) noexcept {
    Inst i = decode(w, pc);
    if (i.op == Op::Trap && i.why != Why::NoGroup) return Unexpected(i.why);
    return i;
}

}  // namespace glgen::a64
