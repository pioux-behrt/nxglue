// glgen IR: one fixed-size value per guest instruction (design research/glgen-idiomatic-design-20261121.md 1.2).
// SPDX-License-Identifier: MIT. guest-lifter's own code. No strings and no heap: a64::decode fills it, emit/ prints it.
// Step 3 of the rewrite covers the integer groups; FP/SIMD (and CRC32, which the host runs the same way) is Op::Simd,
// still printed by the vendored FP/SIMD code from the word.
#pragma once

#include <cstdint>

namespace glgen::ir {

enum class Op : uint8_t {
    Adr,          // ADR / ADRP: imm = the address
    AddImm,       // sub: 0 add, 1 sub; setflags
    LogicImm,     // sub: opc (0 and, 1 orr, 2 eor, 3 ands); imm = the decoded mask
    MovWide,      // sub: opc (0 movn, 2 movz, 3 movk); imm = imm16 << shift; shift_amt = hw
    Bitfield,     // sub: opc (0 sbfm, 1 bfm, 2 ubfm); shift_amt = immr, bit = imms (masks: a64::bit_masks)
    Extract,      // EXTR: shift_amt = lsb
    Logic,        // shifted register: sub = opc, ext = N (invert operand 2), shift_kind / shift_amt
    AddReg,       // shifted register: sub = op (0 add, 1 sub), setflags, shift_kind / shift_amt
    AddExt,       // extended register: sub = op, setflags, ext = option, shift_amt = amount
    Adc,          // sub = op (0 adc, 1 sbc), setflags
    CondCmp,      // CCMN / CCMP: sub = op (0 adds, 1 subs), cond, ext = 1 immediate form (imm5 in rm), imm = nzcv
    CondSel,      // sub: 0 csel, 1 csinc, 2 csinv, 3 csneg; cond
    MulAdd,       // sub: op31 (0 madd/msub, 1 smaddl/smsubl, 5 umaddl/umsubl); ext = o0 (subtract)
    MulHigh,      // sub: op31 (2 smulh, 6 umulh)
    Dp1,          // sub: opcode (0 rbit, 1 rev16, 2 rev32 / rev w, 3 rev x, 4 clz, 5 cls)
    Dp2,          // sub: opcode (2 udiv, 3 sdiv, 8 lslv, 9 lsrv, 10 asrv, 11 rorv)
    LoadLiteral,  // sub: opc (0 ldr w, 1 ldr x, 2 ldrsw); rd = Rt; imm = the address
    Excl,         // exclusive / acquire-release / CAS family: sub = ExclKind; size; rd = Rt, rm = Rs, ra = Rt2, rn
    Pair,         // LDP / STP / LDPSW (integer): sub = opc, ext = L, wback = mode; rd = Rt, ra = Rt2, rn; imm = offset
    LdSt,         // integer load / store (single register): sub = opc, size, shift_kind = AddrMode; rd = Rt, rn;
                  // imm = offset (UImm: scaled unsigned, the others: signed imm9); RegExt: rm, ext = option,
                  // shift_amt = shift
    B, Bl,        // imm = target
    BCond,        // cond (EQ..LE), imm = target
    Cbz,          // sf, ext = 1 nonzero; rd = Rt; imm = target
    Tbz,          // bit, ext = 1 nonzero; rd = Rt; imm = target
    Br, Blr,      // rn
    Ret,
    Svc, Brk,     // imm = imm16
    Barrier,      // sub: 0 fence (dmb / dsb / isb), 1 clrex
    DcZva,        // rd = Rt
    Mrs, Msr,     // sub = SysReg; rd = Rt
    Nop,          // sub = NopKind
    Simd,         // FP/SIMD data processing or load / store, or CRC32 (sub = SimdGroup): printed from the word
    Trap,         // why = Why: nothing decodes here (Why::NoGroup: rt_udf) or an encoding the lifter does not handle
};

enum class Cond : uint8_t { EQ, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL, NV };

// LdSt addressing (shift_kind)
enum AddrMode : uint8_t { UImm, RegExt, Unscaled, Post, Pre };
// Excl kinds (sub)
enum ExclKind : uint8_t { Ldx, Stx, Lda, Stl, Ldxp, Stxp, Casp, Cas };
// Nop kinds (sub)
enum NopKind : uint8_t { Hint, CacheMaint, Prfm };
// Simd groups (sub)
enum SimdGroup : uint8_t { SimdDp, SimdLdSt, Crc };
// System registers MRS / MSR know (sub)
enum SysReg : uint8_t { Tpidrro, Tpidr, Cntfrq, Cntpct, Cntvct, Nzcv, Fpcr, Fpsr, Dczid, Ctr };

// Why an encoding is a trap. NoGroup is not an error (padding, data words in text); the others are encodings the
// lifter does not translate, and their text is the reason the generated C names (a64::why_text).
enum class Why : uint8_t {
    None, NoGroup, ReservedBitmask, LogicImmN32, MovwHw, MovwOpc, BitfieldN, BitfieldOpc, DpImm, BranchRegVariant,
    BranchRegOpc, Exception, BranchSys, PstateSystem, MrsKey, MsrKey, LdSt, CasRt2, PairOpc3, LdStRegAtomic,
    LdStRegOption, LdStSize2Opc3, LogicalShiftAmount, AddShiftRor, AddExtOpt, DpReg, Dp3Op54, Dp3, CselVariant,
    Dp1Opcode2, Dp1, Dp2,
};

// A register number as the encoding names it: 0-30, 31 = sp or zr by the Op's operand role.
struct Reg {
    uint8_t n;
};

struct Inst {  // 24 bytes
    Op op;
    uint8_t sub;
    uint8_t sf : 1, setflags : 1, ext : 3, wback : 2;
    Cond cond;
    Reg rd, rn, rm, ra;
    uint8_t shift_kind, shift_amt, bit, size;
    Why why;
    uint8_t pad[3];
    uint64_t imm;
};
static_assert(sizeof(Inst) == 24, "Inst stays one 24-byte value");

// Register sets and effects (design 1.2): the 64-bit layout reglocal's MREGS uses (x0-x30 = bits 0-30, sp = bit 31,
// v0-v31 = bits 32-63). effects() fills them for the integer ops (glgen rewrite step 4: reglocal's analyses read it
// instead of scanning the C text). Op::Simd has no effects here yet: reglocal still reads its C text (step 6).
struct RegSet {
    uint64_t bits;
};
struct Effects {
    RegSet use, def;
    uint8_t flags_use : 1,  // reads NZCV (a condition, or MRS NZCV)
        flags_def : 1,      // may write NZCV
        mem : 1, call : 1, svc : 1, fpcr : 1,
        save : 1,           // a 64-bit store of x registers to [sp] (STR / STP: reglocal's callee-saved spill)
        ctl : 1;            // writes under a condition (CCMP / CCMN): reglocal's IPA keeps it out of the must-defs
};

// What one integer instruction reads and writes, as reglocal's analyses ask it (pure: no allocation).
Effects effects(const Inst &i) noexcept;

}  // namespace glgen::ir
