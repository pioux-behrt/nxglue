// glgen IR: effects(inst), what an integer instruction reads and writes (glgen rewrite step 4, design 1.2).
// SPDX-License-Identifier: MIT. guest-lifter's own code.
//
// reglocal's analyses used to find these by scanning the instruction's C text (register tokens, `= ` after a name,
// NZCV in the flag helpers, the callee-saved spill pattern, `if (`). This table gives the same answers from the
// decoded operands, so it follows the text's rules where they differ from the architecture (each such place says so;
// they are listed for the output epoch, step 12, in proposals/guest-lifter/glgen-output-epoch.md):
// - register 31 reads nothing where the text prints a constant (X / W of 31) and is sp where it prints c->sp;
// - ADC / SBC (and ADCS / SBCS) read no flags and always may write them: the text passes &nzcv, which the scanners
//   counted as a write only;
// - only a 64-bit store of non-zero x registers with base sp counts as a save (STR without post-index, STP).
#include "inst.hpp"

namespace glgen::ir {

namespace {

constexpr int SPB = 31;
// X(r) / W(r) in the text: register 31 is a constant (0ull / 0u)
inline uint64_t xr(int r) { return r < 31 ? 1ull << r : 0; }
// XS(r): register 31 is sp
inline uint64_t xs(int r) { return 1ull << (r < 31 ? r : SPB); }
// set_reg(sf, r, expr, sp): register 31 is sp when sp, else the result is dropped
inline uint64_t dst(int r, bool sp = false) { return r < 31 ? 1ull << r : sp ? 1ull << SPB : 0; }

struct B {
    Effects e{};
    B &use(uint64_t m) { return e.use.bits |= m, *this; }
    B &def(uint64_t m) { return e.def.bits |= m, *this; }
};

}  // namespace

Effects effects(const Inst &i) noexcept {
    B b;
    Effects &e = b.e;
    const int rd = i.rd.n, rn = i.rn.n, rm = i.rm.n, ra = i.ra.n;
    const bool cond = (int)i.cond < 14;  // (AL / NV print "1": no condition is read)
    switch (i.op) {
        case Op::Adr:
        case Op::LoadLiteral: b.def(dst(rd)); e.mem = i.op == Op::LoadLiteral; break;
        case Op::AddImm: b.use(xs(rn)).def(dst(rd, !i.setflags)); e.flags_def = i.setflags; break;
        case Op::LogicImm: b.use(xr(rn)).def(dst(rd, i.sub != 3)); e.flags_def = i.sub == 3; break;
        case Op::MovWide: b.def(dst(rd)); if (i.sub == 3) b.use(xr(rd)); break;  // (MOVK keeps the other halves)
        case Op::Bitfield: b.use(xr(rn)).def(dst(rd)); if (i.sub == 1) b.use(xr(rd)); break;  // (BFM keeps bits of Rd)
        case Op::Extract: b.use(xr(rm)).def(dst(rd)); if (i.shift_amt) b.use(xr(rn)); break;
        case Op::Logic: b.use(xr(rn) | xr(rm)).def(dst(rd)); e.flags_def = i.sub == 3; break;
        case Op::AddReg: b.use(xr(rn) | xr(rm)).def(dst(rd)); e.flags_def = i.setflags; break;
        case Op::AddExt: b.use(xs(rn) | xr(rm)).def(dst(rd, !i.setflags)); e.flags_def = i.setflags; break;
        case Op::Adc: b.use(xr(rn) | xr(rm)).def(dst(rd)); e.flags_def = 1; break;  // (text rule: see the header)
        case Op::CondCmp: b.use(xr(rn) | (i.ext ? 0 : xr(rm))); e.flags_use = cond, e.flags_def = 1, e.ctl = 1; break;
        case Op::CondSel: b.use(xr(rn) | xr(rm)).def(dst(rd)); e.flags_use = cond; break;
        case Op::MulAdd: b.use(xr(ra) | xr(rn) | xr(rm)).def(dst(rd)); break;
        case Op::MulHigh:
        case Op::Dp2: b.use(xr(rn) | xr(rm)).def(dst(rd)); break;
        case Op::Dp1: b.use(xr(rn)).def(dst(rd)); break;
        case Op::Excl: {
            e.mem = 1;
            b.use(xs(rn));
            const int rs = rm, rt = rd, rt2 = ra;
            switch (i.sub) {
                case Ldx: case Lda: b.def(dst(rt)); break;
                case Stl: b.use(xr(rt)); break;
                case Stx: b.use(xr(rt)).def(dst(rs)); break;
                case Ldxp: b.def(dst(rt) | dst(rt2)); break;
                case Stxp: b.use(xr(rt) | xr(rt2)).def(dst(rs)); break;
                case Casp: b.use(xr(rs) | xr(rs + 1) | xr(rt) | xr(rt + 1)).def(dst(rs) | dst(rs + 1)); break;
                default: b.use(xr(rs) | xr(rt)).def(dst(rs)); break;  // CAS
            }
            break;
        }
        case Op::Pair: {
            e.mem = 1;
            const bool L = i.ext, wb = i.wback == 1 || i.wback == 3;
            b.use(xs(rn));
            if (wb) b.def(xs(rn));
            if (L) b.def(dst(rd) | dst(ra));
            else b.use(xr(rd) | xr(ra));
            e.save = !L && i.sub == 2 && rn == 31 && rd < 31 && ra < 31;
            break;
        }
        case Op::LdSt: {
            e.mem = 1;
            b.use(xs(rn));
            if (i.shift_kind == RegExt) b.use(xr(rm));
            if (i.shift_kind == Post || i.shift_kind == Pre) b.def(xs(rn));
            if (i.sub == 0) b.use(xr(rd));
            else b.def(dst(rd));
            // (the post-index store prints `sp = sp + imm` after the store, which the spill pattern does not take)
            e.save = i.sub == 0 && i.size == 3 && rn == 31 && rd < 31 && i.shift_kind != Post;
            break;
        }
        case Op::BCond: e.flags_use = cond; break;
        case Op::Cbz:
        case Op::Tbz: b.use(xr(rd)); break;
        case Op::Br: b.use(xr(rn)); break;
        case Op::Blr: b.use(xr(rn)).def(1ull << 30); e.call = 1; break;
        case Op::Bl: b.def(1ull << 30); e.call = 1; break;
        case Op::Ret: b.use(xr(rn)); break;
        case Op::Svc: e.svc = 1; break;
        case Op::DcZva: b.use(xr(rd)); e.mem = 1; break;
        case Op::Mrs:
            b.def(dst(rd));
            e.flags_use = i.sub == Nzcv, e.fpcr = i.sub == Fpcr || i.sub == Fpsr;
            break;
        case Op::Msr:
            b.use(xr(rd));
            e.flags_def = i.sub == Nzcv, e.fpcr = i.sub == Fpcr || i.sub == Fpsr;
            break;
        default: break;  // B, Brk, Barrier, Nop, Trap; Simd (its C text, until step 6)
    }
    return e;
}

}  // namespace glgen::ir
