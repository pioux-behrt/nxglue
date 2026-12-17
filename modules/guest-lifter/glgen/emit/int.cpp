// Emit: the integer ir::Inst as C, its registers in a CWriter's form (memory or local). SPDX-License-Identifier: MIT.
// Derived from LASRecomp runtime/gen/lifter.cpp at 3dcde482 (PR #861), Copyright (c) 2026 Peiikai, MIT License (see
// tools/guest-lifter/LICENSE and cpp/NOTICE), with guest-lifter's deltas (exclusive pairs, the CAS family): the
// printing half of its Lifter, now driven by the decoded operands instead of the word (glgen rewrite step 3).
// The text is byte for byte what the lifter printed (tools/glgen-corpus.sh, --lift-words), and in the local form what
// reglocal printed by rewriting it (glgen rewrite step 5).
#include "emit.hpp"

#include "../a64/decode.hpp"

namespace glgen {

namespace {

using namespace ir;

Insn op(std::string s) { return Insn::op(std::move(s)); }

// The printing functions, with the register text of one writer (the memory or the local form).
struct E {
    const CWriter &cw;
    std::string X(int r) const { return cw.X(r); }
    std::string XS(int r) const { return cw.XS(r); }
    std::string W(int r) const { return cw.W(r); }
    std::string R(int sf, int r, bool sp = false) const { return cw.R(sf, r, sp); }
    std::string xreg_dst(int r) const { return cw.xd(r); }
    std::string set_reg(int sf, int r, const std::string &e, bool sp = false) const { return cw.set_reg(sf, r, e, sp); }
    std::string extend_expr(int r, int option, int shift) const { return cw.extend_expr(r, option, shift); }
    std::string cond_expr(int c) const { return cw.cond_expr(c); }
    std::string flag(const std::string &fn) const { return cw.flagfn(fn); }

    std::string bitfield(const Inst &i) const;
    std::string excl(const Inst &i) const;
    std::string pair(const Inst &i) const;
    std::string ldst(const Inst &i) const;
    std::string sysreg(const Inst &i, bool simd_c) const;
    std::string dp_reg(const Inst &i) const;
    Insn emit(const Inst &i, uint64_t pc, bool simd_c) const;
};

std::string E::bitfield(const Inst &i) const {
    int sf = i.sf, size = sf ? 64 : 32, rd = i.rd.n, immr = i.shift_amt, imms = i.bit;
    uint64_t wmask = 0, tmask = 0;
    a64::bit_masks(sf, imms, immr, size, false, wmask, tmask);  // (decode checked it is not reserved)
    std::string src = R(sf, i.rn.n);
    std::string rot = immr ? cat("ROR", size, "(", src, ", ", immr, ")") : src;
    if (i.sub == 2)  // UBFM
        return set_reg(sf, rd, rot + " & " + hx(wmask & tmask));
    if (i.sub == 0) {  // SBFM
        std::string top = cat("(uint", size, "_t)(-(int", size, "_t)((", src, " >> ", imms, ") & 1))");
        return set_reg(sf, rd, "(" + top + " & " + hx(~tmask & ones(size)) + ") | (" + rot + " & " + hx(wmask & tmask) + ")");
    }
    std::string dst = R(sf, rd);  // BFM
    std::string bot = "((" + dst + " & " + hx(~wmask & ones(size)) + ") | (" + rot + " & " + hx(wmask) + "))";
    return set_reg(sf, rd, "(" + dst + " & " + hx(~tmask & ones(size)) + ") | (" + bot + " & " + hx(tmask) + ")");
}

std::string E::excl(const Inst &i) const {
    int size = i.size, rs = i.rm.n, rt = i.rd.n, rt2 = i.ra.n, nbits = 8 << size;
    std::string addr = XS(i.rn.n);
    switch (i.sub) {
        case Ldx: return set_reg(1, rt, cat("ldx", nbits, "(c, ", addr, ")"));
        case Stx: return cat("{ uint32_t st = stx", nbits, "(c, ", addr, ", ", X(rt), "); ", set_reg(0, rs, "st"), " }");
        case Lda: return set_reg(1, rt, cat("lda", nbits, "(", addr, ")"));
        case Stl: return cat("stl", nbits, "(", addr, ", ", X(rt), ");");
        // An X pair is one 128-bit exclusive (ldx128/stx128: the store is a 16-byte compare-and-swap against the value
        // the load saw, as the one-register forms do); a W pair is one 64-bit exclusive.
        case Ldxp:
            if (size == 3)
                return cat("{ __uint128_t pv = ldx128(c, ", addr, "); ", set_reg(1, rt, "(uint64_t)pv"), " ",
                           set_reg(1, rt2, "(uint64_t)(pv >> 64)"), " }");
            return cat("{ uint64_t pv = ldx64(c, ", addr, "); ", set_reg(0, rt, "pv"), " ", set_reg(0, rt2, "pv >> 32"), " }");
        case Stxp:
            if (size == 3)
                return cat("{ uint32_t st = stx128(c, ", addr, ", ", cat("(((__uint128_t)", X(rt2), " << 64) | ", X(rt), ")"),
                           "); ", set_reg(0, rs, "st"), " }");
            return cat("{ uint32_t st = stx64(c, ", addr, ", ", cat("(((uint64_t)", W(rt2), " << 32) | ", W(rt), ")"), "); ",
                       set_reg(0, rs, "st"), " }");
        case Casp:  // Rs/Rs+1 compare (and get the old value), Rt/Rt+1 the new one (Rs, Rt even)
            if (size == 1)
                return cat("{ __uint128_t ov = cas128(", addr, ", (((__uint128_t)", X(rs + 1), " << 64) | ", X(rs),
                           "), (((__uint128_t)", X(rt + 1), " << 64) | ", X(rt), ")); ", set_reg(1, rs, "(uint64_t)ov"), " ",
                           set_reg(1, rs + 1, "(uint64_t)(ov >> 64)"), " }");
            return cat("{ uint64_t ov = cas64(", addr, ", (((uint64_t)", W(rs + 1), " << 32) | ", W(rs), "), (((uint64_t)",
                       W(rt + 1), " << 32) | ", W(rt), ")); ", set_reg(0, rs, "ov"), " ", set_reg(0, rs + 1, "ov >> 32"), " }");
        default:  // CAS/CASA/CASL/CASAL Rs, Rt, [Xn]: Rs = the old value
            return set_reg(size == 3 ? 1 : 0, rs, cat("cas", nbits, "(", addr, ", ", X(rs), ", ", X(rt), ")"));
    }
}

std::string E::pair(const Inst &i) const {
    int opc = i.sub, mode = i.wback, rt = i.rd.n, rt2 = i.ra.n, rn = i.rn.n;
    bool L = i.ext;
    int64_t off = (int64_t)i.imm;
    std::string base = XS(rn);
    bool post = mode == 1, wb = mode == 1 || mode == 3;
    std::string ea = post ? base : (off >= 0 ? cat(base, " + ", off) : cat(base, " - ", -off));
    std::string s = "{ uint64_t ea = " + ea + ";";
    if (L) {
        if (opc == 2) s += " uint64_t a = LD64(ea), b = LD64(ea + 8);";
        else if (opc == 1) s += " uint64_t a = (int64_t)(int32_t)LD32(ea), b = (int64_t)(int32_t)LD32(ea + 4);";  // LDPSW
        else s += " uint64_t a = LD32(ea), b = LD32(ea + 4);";
    } else {
        if (opc == 2) s += " ST64(ea, " + X(rt) + "); ST64(ea + 8, " + X(rt2) + ");";
        else s += " ST32(ea, " + W(rt) + "); ST32(ea + 4, " + W(rt2) + ");";
    }
    if (wb) {
        if (!post) s += " " + xreg_dst(rn) + " = ea;";
        else s += off >= 0 ? cat(" ", xreg_dst(rn), " = ea + ", off, ";") : cat(" ", xreg_dst(rn), " = ea - ", -off, ";");
    }
    if (L) s += " " + set_reg(1, rt, "a") + " " + set_reg(1, rt2, "b");
    return s + " }";
}

std::string E::ldst(const Inst &i) const {
    int size = i.size, opc = i.sub, rn = i.rn.n, rt = i.rd.n, nbits = 8 << size;
    std::string base = XS(rn), ea, wb;
    int64_t imm9 = (int64_t)i.imm;
    std::string sign_imm = i.shift_kind >= Unscaled ? (imm9 >= 0 ? cat("+ ", imm9) : cat("- ", -imm9)) : std::string();
    switch (i.shift_kind) {
        case UImm: ea = base + " + " + hx(i.imm); break;
        case RegExt: ea = base + " + " + extend_expr(i.rm.n, i.ext, i.shift_amt); break;
        case Unscaled: ea = base + " " + sign_imm; break;  // (unscaled, unprivileged)
        case Post: ea = base, wb = base + " " + sign_imm; break;
        default: ea = base + " " + sign_imm, wb = "ea"; break;  // pre
    }
    std::string s = "{ uint64_t ea = " + ea + ";", load;
    if (opc == 0) {
        s += cat(" ST", nbits, "(ea, ", size == 3 ? X(rt) : W(rt), ");");
    } else if (opc == 1) {
        s += cat(" uint64_t v = LD", nbits, "(ea);");
        load = set_reg(1, rt, "v");
    } else {
        s += cat(" uint64_t v = (uint64_t)(int64_t)(int", nbits, "_t)LD", nbits, "(ea);");
        load = set_reg(opc == 2 ? 1 : 0, rt, "v");
    }
    if (!wb.empty()) s += " " + xreg_dst(rn) + " = " + wb + ";";  // writeback before the register load: a load into rn wins
    if (!load.empty()) s += " " + load;
    return s + " }";
}

std::string E::sysreg(const Inst &i, bool simd_c) const {
    int rt = i.rd.n;
    if (i.op == Op::Mrs) {
        static const char *const src[] = {"c->tpidrro", "c->tpidr", "19200000ull", "rt_ticks()", "rt_ticks()", nullptr,
                                          nullptr, nullptr, "4ull", "0x8444c004ull"};
        const char *s = i.sub == Fpcr ? (simd_c ? "c->fpcr" : "rt_get_fpcr()")
                        : i.sub == Fpsr ? (simd_c ? "c->fpsr" : "rt_get_fpsr()")
                        : i.sub == Nzcv ? cw.nzcv() : src[i.sub];
        return set_reg(1, rt, s);
    }
    std::string v = X(rt);
    switch (i.sub) {
        case Tpidr: return "c->tpidr = " + v + ";";
        case Nzcv: return std::string(cw.nzcv()) + " = " + v + " & 0xf0000000ull;";
        case Fpcr: return simd_c ? "c->fpcr = " + v + " & 0x7c00000ull;" : "rt_set_fpcr(" + v + ");";
        default: return simd_c ? "c->fpsr = " + v + " & 0xf800009full;" : "rt_set_fpsr(" + v + ");";
    }
}

std::string E::dp_reg(const Inst &i) const {
    int sf = i.sf, size = sf ? 64 : 32, rd = i.rd.n, rn = i.rn.n, rm = i.rm.n;
    switch (i.op) {
        case Op::Logic: {
            std::string b = shift_expr(sf, R(sf, rm), i.shift_kind, i.shift_amt);
            if (i.ext) b = cat("(uint", size, "_t)~", b);
            std::string a = R(sf, rn);
            std::string expr = i.sub == 1 ? a + " | " + b : i.sub == 2 ? a + " ^ " + b : a + " & " + b;
            if (i.sub == 3) return set_reg(sf, rd, cat(flag(cat("logic", size)), "(uint", size, "_t)(", expr, "))"));
            return set_reg(sf, rd, expr);
        }
        case Op::AddReg:
        case Op::AddExt: {
            std::string a, b;
            bool sp_ok;
            if (i.op == Op::AddReg) {
                a = R(sf, rn);
                b = shift_expr(sf, R(sf, rm), i.shift_kind, i.shift_amt);
                sp_ok = false;
            } else {
                a = R(sf, rn, true);
                b = extend_expr(rm, i.ext, i.shift_amt);
                if (!sf) b = "(uint32_t)(" + b + ")";
                sp_ok = !i.setflags;
            }
            if (i.setflags)
                return set_reg(sf, rd, cat(flag(cat(i.sub ? "subs" : "adds", size)), a, ", (uint", size, "_t)(", b, "))"));
            return set_reg(sf, rd, a + (i.sub ? " - " : " + ") + b, sp_ok);
        }
        case Op::MulAdd: {
            const char *sgn = i.ext ? "-" : "+";
            int ra = i.ra.n;
            if (i.sub == 0) return set_reg(sf, rd, cat(R(sf, ra), " ", sgn, " ", R(sf, rn), " * ", R(sf, rm)));
            if (i.sub == 1)
                return set_reg(1, rd, cat(X(ra), " ", sgn, " (uint64_t)((int64_t)(int32_t)", W(rn), " * (int64_t)(int32_t)", W(rm), ")"));
            return set_reg(1, rd, cat(X(ra), " ", sgn, " (uint64_t)", W(rn), " * (uint64_t)", W(rm)));
        }
        case Op::MulHigh:
            if (i.sub == 2)
                return set_reg(1, rd, "(uint64_t)(((__int128)(int64_t)" + X(rn) + " * (__int128)(int64_t)" + X(rm) + ") >> 64)");
            return set_reg(1, rd, "(uint64_t)(((unsigned __int128)" + X(rn) + " * " + X(rm) + ") >> 64)");
        case Op::Adc:
            return set_reg(sf, rd, flag(cat(i.sub ? "sbc" : "adc", i.setflags ? "s" : "", size)) + R(sf, rn) + ", " + R(sf, rm) + ")");
        case Op::CondCmp: {
            std::string b = i.ext ? hx((uint64_t)rm) : R(sf, rm);
            std::string fn = cat(i.sub ? "subs" : "adds", size);
            return "if (" + cond_expr((int)i.cond) + ") (void)" + flag(fn) + R(sf, rn) + ", " + b + "); " +
                   "else " + cw.nzcv() + " = " + hx(i.imm << 28) + ";";
        }
        case Op::CondSel: {
            std::string b = R(sf, rm);
            std::string alt = i.sub == 0 ? b : i.sub == 1 ? b + " + 1" : i.sub == 2 ? "~" + b : "-" + b;
            return set_reg(sf, rd, cat("(", cond_expr((int)i.cond), ") ? ", R(sf, rn), " : (uint", size, "_t)(", alt, ")"));
        }
        case Op::Dp1: {
            std::string a = R(sf, rn), expr;
            switch (i.sub) {
                case 0: expr = cat("rbit", size, "(", a, ")"); break;
                case 1: expr = cat("rev16_", size, "(", a, ")"); break;
                case 2: expr = !sf ? "__builtin_bswap32(" + a + ")" : "rev32_64(" + a + ")"; break;
                case 3: expr = "__builtin_bswap64(" + a + ")"; break;
                case 4: expr = cat("clz", size, "(", a, ")"); break;
                default: expr = cat("cls", size, "(", a, ")"); break;
            }
            return set_reg(sf, rd, expr);
        }
        default: {  // Dp2
            std::string a = R(sf, rn), b = R(sf, rm), expr;
            switch (i.sub) {
                case 2: expr = cat("udiv", size, "(", a, ", ", b, ")"); break;
                case 3: expr = cat("sdiv", size, "(", a, ", ", b, ")"); break;
                case 8: expr = cat(a, " << (", b, " & ", size - 1, ")"); break;
                case 9: expr = cat(a, " >> (", b, " & ", size - 1, ")"); break;
                case 10: expr = cat("(uint", size, "_t)((int", size, "_t)", a, " >> (", b, " & ", size - 1, "))"); break;
                default: expr = cat("ROR", size, "(", a, ", ", b, " & ", size - 1, ")"); break;
            }
            return set_reg(sf, rd, expr);
        }
    }
}

Insn E::emit(const Inst &i, uint64_t pc, bool simd_c) const {
    int sf = i.sf, rd = i.rd.n;
    switch (i.op) {
        case Op::Adr: return op(set_reg(1, rd, gaddr(i.imm)));
        case Op::AddImm: {
            std::string a = R(sf, i.rn.n, true);
            if (i.setflags)
                return op(set_reg(sf, rd, flag(std::string(i.sub ? "subs" : "adds") + (sf ? "64" : "32")) + a + ", " + hx(i.imm) + ")"));
            return op(set_reg(sf, rd, a + (i.sub ? " - " : " + ") + hx(i.imm), true));
        }
        case Op::LogicImm: {
            std::string a = R(sf, i.rn.n);
            if (i.sub == 0) return op(set_reg(sf, rd, a + " & " + hx(i.imm), true));
            if (i.sub == 1) return op(set_reg(sf, rd, a + " | " + hx(i.imm), true));
            if (i.sub == 2) return op(set_reg(sf, rd, a + " ^ " + hx(i.imm), true));
            return op(set_reg(sf, rd, cat(flag(cat("logic", sf ? 64 : 32)), a, " & ", hx(i.imm), ")")));
        }
        case Op::MovWide:
            if (i.sub == 0) return op(set_reg(sf, rd, hx(~i.imm & ones(sf ? 64 : 32))));
            if (i.sub == 2) return op(set_reg(sf, rd, hx(i.imm)));
            return op(set_reg(sf, rd, "(" + X(rd) + " & " + hx(~(0xFFFFull << (i.shift_amt * 16))) + ") | " + hx(i.imm)));
        case Op::Bitfield: return op(bitfield(i));
        case Op::Extract: {
            int size = sf ? 64 : 32, lsb = i.shift_amt;
            if (lsb == 0) return op(set_reg(sf, rd, R(sf, i.rm.n)));
            return op(set_reg(sf, rd, cat("(", R(sf, i.rm.n), " >> ", lsb, ") | ((uint", size, "_t)", R(sf, i.rn.n), " << ", size - lsb, ")")));
        }
        case Op::B: return Insn::jump(Kind::b, i.imm);
        case Op::Bl: return Insn::jump(Kind::bl, i.imm);
        case Op::BCond: return Insn::jump(Kind::bcond, i.imm, cond_expr((int)i.cond));
        case Op::Cbz: return Insn::jump(Kind::bcond, i.imm, R(sf, rd) + (i.ext ? " != " : " == ") + "0");
        case Op::Tbz: return Insn::jump(Kind::bcond, i.imm, cat("((", X(rd), " >> ", (int)i.bit, ") & 1) ", i.ext ? "!=" : "==", " 0"));
        case Op::Br: return Insn::reg(Kind::br, X(i.rn.n));
        case Op::Blr: return Insn::reg(Kind::blr, X(i.rn.n));
        case Op::Ret: {
            Insn r;
            r.kind = Kind::ret;
            return r;
        }
        case Op::Svc: return op(cat("rt_svc(c, ", (int)i.imm, ", ", gaddr(pc), ");"));
        case Op::Brk: return Insn::trap(cat("rt_brk(c, ", (int)i.imm, ", ", gaddr(pc), ");"));
        case Op::Barrier: return op(i.sub ? "c->excl_addr = ~0ull;" : "__atomic_thread_fence(__ATOMIC_SEQ_CST);");
        case Op::DcZva: return op("memset((void*)(uintptr_t)(" + X(rd) + " & ~63ull), 0, 64);");
        case Op::Mrs:
        case Op::Msr: return op(sysreg(i, simd_c));
        case Op::Nop: return op(i.sub == ir::Hint ? "/* hint */" : i.sub == ir::CacheMaint ? "/* cache maintenance */" : "/* prfm */");
        case Op::LoadLiteral: {
            std::string a = gaddr(i.imm);
            if (i.sub == 0) return op(set_reg(0, rd, "LD32(" + a + ")"));
            if (i.sub == 1) return op(set_reg(1, rd, "LD64(" + a + ")"));
            return op(set_reg(1, rd, "(int64_t)(int32_t)LD32(" + a + ")"));
        }
        case Op::Excl: return op(excl(i));
        case Op::Pair: return op(pair(i));
        case Op::LdSt: return op(ldst(i));
        case Op::Trap: return Insn::trap("rt_udf(c, " + gaddr(pc) + ");");  // (Why::NoGroup; the caller handles the rest)
        case Op::Simd: break;                                                // (the caller prints FP/SIMD)
        default: return op(dp_reg(i));
    }
    return Insn::trap("rt_udf(c, " + gaddr(pc) + ");");
}

}  // namespace

Insn emit_int(const ir::Inst &i, uint64_t pc, bool simd_c, const CWriter &cw) { return E{cw}.emit(i, pc, simd_c); }

}  // namespace glgen
