// glgen/a32/lift32.cpp: guestlifter/a32/lift32.py line by line (A32 integer instructions, decoded by hand; VFP / NEON
// go to vfp32.cpp). One 32-bit word -> C statements on `Cpu32 *c`; the text is byte-identical to lift32.py's.
// SPDX-License-Identifier: MIT
#include "a32.hpp"

namespace glgen32 {

namespace {
const char *const CONDS[] = {"EQ", "NE", "CS", "CC", "MI", "PL", "VS", "VC", "HI", "LS", "GE", "LT", "GT", "LE"};
constexpr int SP = 13, LR = 14, PC = 15;

int64_t sext(uint32_t v, int n) { return (v & (1u << (n - 1))) ? (int64_t)v - ((int64_t)1 << n) : (int64_t)v; }

std::string cond_expr(uint32_t cc) { return cc >= 14 ? std::string() : cat("COND_", CONDS[cc], "(c)"); }

std::string R(uint32_t n, uint32_t a) { return n == (uint32_t)PC ? hx((int64_t)a + 8) : cat("c->r[", n, "]"); }

Insn mk(Kind k, std::string code = std::string(), std::string cond = std::string(), std::string name = std::string()) {
    Insn i;
    i.kind = k;
    i.code = std::move(code);
    i.cond = std::move(cond);
    i.name = std::move(name);
    return i;
}
Insn op(const std::string &code, const std::string &name) { return mk(K_OP, code, std::string(), name); }

// (value expr, carry expr or '' = None)
std::pair<std::string, std::string> shift_imm(uint32_t w, uint32_t a, bool want_carry) {
    uint32_t rm = bits(w, 0, 4), typ = bits(w, 5, 2), amt = bits(w, 7, 5);
    std::string v = R(rm, a);
    if (typ == 0) {
        if (amt == 0) return {v, ""};
        return {cat("(", v, " << ", amt, ")"), want_carry ? cat("((", v, " >> ", 32 - amt, ") & 1)") : ""};
    }
    if (typ == 1) {
        if (amt == 0) return {"0u", want_carry ? cat("(", v, " >> 31)") : ""};
        return {cat("(", v, " >> ", amt, ")"), want_carry ? cat("((", v, " >> ", amt - 1, ") & 1)") : ""};
    }
    if (typ == 2) {
        if (amt == 0) return {cat("(uint32_t)((int32_t)", v, " >> 31)"), want_carry ? cat("(", v, " >> 31)") : ""};
        return {cat("(uint32_t)((int32_t)", v, " >> ", amt, ")"), want_carry ? cat("((", v, " >> ", amt - 1, ") & 1)") : ""};
    }
    if (amt == 0) return {cat("((FLAG_C(c) << 31) | (", v, " >> 1))"), want_carry ? cat("(", v, " & 1)") : ""};
    return {cat("ROR32(", v, ", ", amt, ")"), want_carry ? cat("((", v, " >> ", amt - 1, ") & 1)") : ""};
}

struct Sh3 {
    std::string pre, val, carry;
};
Sh3 shift_reg(uint32_t w, uint32_t a, bool want_carry) {
    uint32_t rm = bits(w, 0, 4), typ = bits(w, 5, 2), rs = bits(w, 8, 4);
    std::string v = R(rm, a), s = R(rs, a);
    static const char *const FN[] = {"lsl", "lsr", "asr", "ror"};
    const char *fn = FN[typ];
    if (want_carry) return {cat("uint32_t sc_, sv_ = sh_", fn, "_c(", v, ", ", s, ", FLAG_C(c), &sc_);"), "sv_", "sc_"};
    return {"", cat("sh_", fn, "(", v, ", ", s, ")"), ""};
}

// (value, carry: -1 = None)
std::pair<uint32_t, int> imm_rot(uint32_t w) {
    uint32_t rot = bits(w, 8, 4) * 2, imm = bits(w, 0, 8);
    uint32_t v = rot ? ((imm >> rot) | (imm << (32 - rot))) : imm;
    return {v, rot ? (int)(v >> 31) : -1};
}

// addressing(): the offset is an int or a C expression (Python: isinstance(off, int))
struct Off {
    bool is_int;
    int64_t i;
    std::string s;
    std::string str() const { return is_int ? std::to_string(i) : s; }
};
struct Addr {
    std::string ea, wb;
    bool has_lit;
    int64_t lit;
};
Addr addressing(uint32_t a, uint32_t rn, const Off &off, uint32_t P, uint32_t U, bool W) {
    std::string base = R(rn, a);
    if (rn == (uint32_t)PC && off.is_int) {
        int64_t ea = ((int64_t)a + 8 + (U ? off.i : -off.i)) & 0xFFFFFFFF;
        return {hx(ea), "", true, ea};
    }
    const char *sign = U ? "+" : "-";
    bool zero = off.is_int ? off.i == 0 : off.s == "0u";
    std::string ea = !zero ? cat("(", base, " ", sign, " ", off.str(), ")") : base;
    if (!P) return {base, cat("c->r[", rn, "] = ", ea, ";"), false, 0};
    if (W) return {cat("c->r[", rn, "]"), cat("PRE:c->r[", rn, "] = ", ea, ";"), false, 0};
    return {ea, "", false, 0};
}

Insn ldst_common(uint32_t a, const std::string &cond, uint32_t rt, uint32_t rn, const std::string &ea, const std::string &wb,
                 bool load, const char *ld, const char *st, const std::string &name, bool has_lit, int64_t lit,
                 bool pair = false) {
    std::vector<int64_t> lits;
    if (has_lit) lits.push_back(lit);
    if (has_lit && pair) lits.push_back(lit + 4);
    std::string pre, post;
    if (wb.compare(0, 4, "PRE:") == 0) pre = wb.substr(4);
    else post = wb;
    std::string body;
    if (load) {
        if (pair) {
            body = cat("{ uint32_t a_ = ", ea, "; uint32_t v0_ = LD32(a_), v1_ = LD32(a_ + 4); ", post, " c->r[", rt,
                       "] = v0_; c->r[", rt + 1, "] = v1_; }");
        } else if (rt == (uint32_t)PC) {
            if (rn == (uint32_t)SP && !post.empty() && pre.empty()) return mk(K_RET, post, cond, "ldr pc, [sp], #4");
            Insn i = mk(K_BX, cat("uint32_t t_; { ", pre, " t_ = ", ld, "(", ea, "); ", post, " }"), cond, "ldr pc");
            i.ts = "t_";
            i.lits = lits;
            return i;
        } else {
            body = !post.empty() ? cat("{ uint32_t v_ = ", ld, "(", ea, "); ", post, " c->r[", rt, "] = v_; }")
                                 : cat("c->r[", rt, "] = ", ld, "(", ea, ");");
        }
    } else {
        std::string v = R(rt, a);
        if (pair) body = cat("{ uint32_t a_ = ", ea, "; ST32(a_, ", v, "); ST32(a_ + 4, c->r[", rt + 1, "]); ", post, " }");
        else body = !post.empty() ? cat(st, "(", ea, ", ", v, "); ", post) : cat(st, "(", ea, ", ", v, ");");
    }
    if (!pre.empty()) body = cat("{ ", pre, " ", body, " }");
    Insn i = mk(K_OP, wrap(cond, body), "", name);
    i.lits = lits;
    return i;
}
}  // namespace

Insn Lifter::lift(uint32_t w, uint32_t a) {
    uint32_t cc = bits(w, 28, 4);
    if (cc == 0xF) return uncond(w, a);
    std::string cond = cond_expr(cc);
    uint32_t o = bits(w, 25, 3);
    if (o == 0 || o == 1) return dp_misc(w, a, cond);
    if (o == 2 || (o == 3 && !bits(w, 4, 1))) return ldst(w, a, cond);
    if (o == 3) return media(w, a, cond);
    if (o == 4) return ldm(w, a, cond);
    if (o == 5) {
        Insn i = mk(bits(w, 24, 1) ? K_BL : K_B, "", cond);
        i.tint = true;
        i.ti = (uint32_t)(((int64_t)a + 8 + sext(bits(w, 0, 24), 24) * 4) & 0xFFFFFFFF);
        return i;
    }
    if (bits(w, 24, 4) == 0xF) return op(wrap(cond, cat("rt32_svc(c, ", bits(w, 0, 24), ", ", hx(a), ");")), "svc");
    uint32_t cp = bits(w, 8, 4);
    if (cp == 10 || cp == 11) return vfp.lift(w, a, cond);
    if (cp == 15) return cp15(w, a, cond);
    throw Unsupported{cat("coprocessor p", cp)};
}

Insn Lifter::uncond(uint32_t w, uint32_t a) {
    if ((w & 0xFE000000) == 0xF2000000 || (w & 0xFF100000) == 0xF4000000) return vfp.lift(w, a, "");
    if ((w & 0xFE000000) == 0xFA000000) throw Unsupported{"blx imm (Thumb interworking)"};
    uint32_t m = w & 0xFFFFFFF0;
    if (m == 0xF57FF050 || m == 0xF57FF040 || m == 0xF57FF060) return op("__atomic_thread_fence(__ATOMIC_SEQ_CST);", "barrier");
    if (w == 0xF57FF01F) return op("c->excl_addr = ~0u;", "clrex");
    if ((w & 0xFD70F000) == 0xF550F000 || (w & 0xFD70F000) == 0xF450F000 || (w & 0xFD30F000) == 0xF510F000)
        return op("", "pld");
    if (bits(w, 24, 4) == 0xE) return vfp.lift(w, a, "");
    char b[16];
    snprintf(b, sizeof b, "%08x", w);
    throw Unsupported{cat("unconditional ", b)};
}

Insn Lifter::dp_misc(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t I = bits(w, 25, 1), op1 = bits(w, 20, 5);
    if (!I) {
        if (bits(w, 4, 1) && bits(w, 7, 1)) return mul_extra(w, a, cond);
        if ((op1 & 0x19) == 0x10) return misc(w, a, cond);
        return dp(w, a, cond);
    }
    if (op1 == 0x10) {
        uint32_t imm = bits(w, 16, 4) << 12 | bits(w, 0, 12);
        return op(wrap(cond, cat("c->r[", bits(w, 12, 4), "] = ", hx(imm), ";")), "movw");
    }
    if (op1 == 0x14) {
        uint32_t imm = bits(w, 16, 4) << 12 | bits(w, 0, 12);
        uint32_t rd = bits(w, 12, 4);
        return op(wrap(cond, cat("c->r[", rd, "] = (c->r[", rd, "] & 0xFFFFu) | ", hx((int64_t)imm << 16), ";")), "movt");
    }
    if ((op1 & 0x1B) == 0x12) {
        if (op1 == 0x12 && bits(w, 16, 4) == 0) {
            uint32_t hint = bits(w, 0, 8);
            return op((hint == 1 || hint == 2) ? "rt_yield_hint();" : "", "hint");
        }
        uint32_t mask = bits(w, 18, 2) << 2;
        uint32_t v = imm_rot(w).first;
        return op(wrap(cond, cat("wr_apsr(c, ", hx(v), ", ", mask, ");")), "msr");
    }
    return dp(w, a, cond);
}

Insn Lifter::dp(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t I = bits(w, 25, 1), opc = bits(w, 21, 4), S = bits(w, 20, 1);
    uint32_t rn = bits(w, 16, 4), rd = bits(w, 12, 4);
    bool logical = opc == 0 || opc == 1 || opc == 8 || opc == 9 || opc >= 12;
    bool want_c = S && logical;
    std::string pre, carry, op2;
    if (I) {
        auto [v, ic] = imm_rot(w);
        op2 = hx(v);
        if (want_c && ic >= 0) carry = std::to_string(ic);
    } else if (bits(w, 4, 1)) {
        Sh3 s = shift_reg(w, a, want_c);
        pre = s.pre, op2 = s.val, carry = s.carry;
        if (rd == (uint32_t)PC || rn == (uint32_t)PC || bits(w, 0, 4) == (uint32_t)PC)
            throw Unsupported{"register-shifted register with pc"};
    } else {
        auto r = shift_imm(w, a, want_c);
        op2 = r.first, carry = r.second;
    }
    std::string n = R(rn, a);
    static const char *const names[] = {"and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc",
                                        "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn"};
    bool test = opc >= 8 && opc <= 11;
    std::string name = cat(names[opc], (S && !test) ? "s" : "");
    std::string e;
    if (S) {
        switch (opc) {
        case 2: e = cat("subs32(c, ", n, ", ", op2, ")"); break;
        case 3: e = cat("subs32(c, ", op2, ", ", n, ")"); break;
        case 4: e = cat("adds32(c, ", n, ", ", op2, ")"); break;
        case 5: e = cat("adcs32(c, ", n, ", ", op2, ")"); break;
        case 6: e = cat("sbcs32(c, ", n, ", ", op2, ")"); break;
        case 7: e = cat("sbcs32(c, ", op2, ", ", n, ")"); break;
        case 10: e = cat("subs32(c, ", n, ", ", op2, ")"); break;
        case 11: e = cat("adds32(c, ", n, ", ", op2, ")"); break;
        default: {
            std::string r;
            switch (opc) {
            case 0: case 8: r = cat("(", n, " & ", op2, ")"); break;
            case 1: case 9: r = cat("(", n, " ^ ", op2, ")"); break;
            case 12: r = cat("(", n, " | ", op2, ")"); break;
            case 13: r = op2; break;
            case 14: r = cat("(", n, " & ~", op2, ")"); break;
            default: r = cat("~", op2); break;
            }
            e = !carry.empty() ? cat("logic_c(c, ", r, ", ", carry, ")") : cat("logic_nz(c, ", r, ")");
        }
        }
    } else {
        switch (opc) {
        case 0: e = cat(n, " & ", op2); break;
        case 1: e = cat(n, " ^ ", op2); break;
        case 2: e = cat(n, " - ", op2); break;
        case 3: e = cat(op2, " - ", n); break;
        case 4: e = cat(n, " + ", op2); break;
        case 5: e = cat("adc32(c, ", n, ", ", op2, ")"); break;
        case 6: e = cat("sbc32(c, ", n, ", ", op2, ")"); break;
        case 7: e = cat("sbc32(c, ", op2, ", ", n, ")"); break;
        case 12: e = cat(n, " | ", op2); break;
        case 13: e = op2; break;
        case 14: e = cat(n, " & ~", op2); break;
        case 15: e = cat("~", op2); break;
        default: throw Unsupported{"dp test op without S"};
        }
    }
    if (test) {
        std::string code = !pre.empty() ? cat(pre, " (void)", e, ";") : cat("(void)", e, ";");
        return op(wrap(cond, !pre.empty() ? "{ " + code + " }" : code), name);
    }
    if (rd == (uint32_t)PC) {
        if (S) throw Unsupported{"dp with S to pc (exception return)"};
        if (opc == 13 && !I && !bits(w, 4, 1) && bits(w, 0, 4) == (uint32_t)LR && bits(w, 5, 7) == 0)
            return mk(K_RET, "", cond, "mov pc, lr");
        if (opc == 4 && rn == (uint32_t)PC && !I && !bits(w, 4, 1) && bits(w, 5, 2) == 0 && bits(w, 7, 5) == 2) {
            Insn i = mk(K_JT_ADD, "", cond, "add pc, pc, rm, lsl #2");
            i.ts = cat("c->r[", bits(w, 0, 4), "]");
            return i;
        }
        Insn i = mk(K_BX, pre, cond, name + " pc");
        i.ts = cat("(", e, ")");
        return i;
    }
    std::string body = !pre.empty() ? cat(pre, " c->r[", rd, "] = ", e, ";") : cat("c->r[", rd, "] = ", e, ";");
    return op(wrap(cond, !pre.empty() ? "{ " + body + " }" : body), name);
}

Insn Lifter::misc(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t o = bits(w, 21, 2), op2 = bits(w, 4, 3);
    uint32_t rd = bits(w, 12, 4), rm = bits(w, 0, 4), rn = bits(w, 16, 4);
    if (bits(w, 7, 1)) return half_mul(w, a, cond);
    if (op2 == 0) {
        if (o & 1) {
            uint32_t mask = bits(w, 18, 2) << 2;
            if (bits(w, 22, 1)) throw Unsupported{"msr spsr"};
            return op(wrap(cond, cat("wr_apsr(c, c->r[", rm, "], ", mask, ");")), "msr");
        }
        if (bits(w, 22, 1)) throw Unsupported{"mrs spsr"};
        return op(wrap(cond, cat("c->r[", rd, "] = rd_apsr(c);")), "mrs");
    }
    if (op2 == 1 && o == 1) {
        if (rm == (uint32_t)LR) return mk(K_RET, "", cond, "bx lr");
        Insn i = mk(K_BX, "", cond, "bx");
        i.ts = cat("c->r[", rm, "]");
        return i;
    }
    if (op2 == 1 && o == 3) return op(wrap(cond, cat("c->r[", rd, "] = clz32(c->r[", rm, "]);")), "clz");
    if (op2 == 3 && o == 1) {
        Insn i = mk(K_BLX, "", cond, "blx");
        i.ts = cat("c->r[", rm, "]");
        return i;
    }
    if (op2 == 4) {
        uint32_t size = 1u << o;
        const char *poly = bits(w, 9, 1) ? "0x82F63B78u" : "0xEDB88320u";
        return op(wrap(cond, cat("c->r[", rd, "] = crc32_le(c->r[", rn, "], c->r[", rm, "], ", size, ", ", poly, ");")), "crc32");
    }
    if (op2 == 5) {
        std::string n = cat("c->r[", rn, "]"), m = cat("c->r[", rm, "]"), e;
        switch (o) {
        case 0: e = cat("qadd32(c, ", m, ", ", n, ")"); break;
        case 1: e = cat("qsub32(c, ", m, ", ", n, ")"); break;
        case 2: e = cat("qadd32(c, ", m, ", qadd32(c, ", n, ", ", n, "))"); break;
        default: e = cat("qsub32(c, ", m, ", qadd32(c, ", n, ", ", n, "))"); break;
        }
        return op(wrap(cond, cat("c->r[", rd, "] = ", e, ";")), "qadd");
    }
    if (op2 == 7 && o == 1) {
        uint32_t imm = bits(w, 8, 12) << 4 | bits(w, 0, 4);
        return mk(K_TRAP, cat("rt32_brk(c, ", imm, ", ", hx(a), ");"), "", "bkpt");
    }
    throw Unsupported{cat("misc op ", o, " op2 ", op2)};
}

Insn Lifter::half_mul(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t o = bits(w, 21, 2);
    uint32_t rd = bits(w, 16, 4), ra = bits(w, 12, 4), rs = bits(w, 8, 4), rm = bits(w, 0, 4);
    uint32_t x = bits(w, 5, 1), y = bits(w, 6, 1);
    std::string hm = cat("(int32_t)(int16_t)(c->r[", rm, "] >> ", 16 * x, ")");
    std::string hs = cat("(int32_t)(int16_t)(c->r[", rs, "] >> ", 16 * y, ")");
    if (o == 3) return op(wrap(cond, cat("c->r[", rd, "] = (uint32_t)(", hm, " * ", hs, ");")), "smulxy");
    if (o == 0) return op(wrap(cond, cat("c->r[", rd, "] = acc_q(c, (uint32_t)(", hm, " * ", hs, "), c->r[", ra, "]);")), "smlaxy");
    if (o == 1) {
        std::string prod = cat("(uint32_t)(((int64_t)(int32_t)c->r[", rm, "] * (int16_t)(c->r[", rs, "] >> ", 16 * y, ")) >> 16)");
        if (x) return op(wrap(cond, cat("c->r[", rd, "] = ", prod, ";")), "smulwy");
        return op(wrap(cond, cat("c->r[", rd, "] = acc_q(c, ", prod, ", c->r[", ra, "]);")), "smlawy");
    }
    return op(wrap(cond, cat("{ int64_t acc_ = (int64_t)((uint64_t)c->r[", rd, "] << 32 | c->r[", ra, "]) + (int64_t)", hm,
                             " * ", hs, "; c->r[", ra, "] = (uint32_t)acc_; c->r[", rd, "] = (uint32_t)((uint64_t)acc_ >> 32); }")),
              "smlalxy");
}

Insn Lifter::mul_extra(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t op2 = bits(w, 5, 2);
    if (op2 == 0) {
        if (bits(w, 24, 1)) return sync(w, a, cond);
        return mul(w, a, cond);
    }
    return extra_ldst(w, a, cond);
}

Insn Lifter::mul(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t o = bits(w, 21, 3), S = bits(w, 20, 1);
    uint32_t rd = bits(w, 16, 4), ra = bits(w, 12, 4), rm = bits(w, 8, 4), rn = bits(w, 0, 4);
    std::string n = cat("c->r[", rn, "]"), m = cat("c->r[", rm, "]");
    if (o == 0) {
        std::string e = cat(n, " * ", m);
        return op(wrap(cond, S ? cat("c->r[", rd, "] = logic_nz(c, ", e, ");") : cat("c->r[", rd, "] = ", e, ";")), "mul");
    }
    if (o == 1) {
        std::string e = cat(n, " * ", m, " + c->r[", ra, "]");
        return op(wrap(cond, S ? cat("c->r[", rd, "] = logic_nz(c, ", e, ");") : cat("c->r[", rd, "] = ", e, ";")), "mla");
    }
    if (o == 3 && !S) return op(wrap(cond, cat("c->r[", rd, "] = c->r[", ra, "] - ", n, " * ", m, ";")), "mls");
    if (o == 2 && !S)
        return op(wrap(cond, cat("{ uint64_t r_ = (uint64_t)", n, " * ", m, " + c->r[", ra, "] + c->r[", rd, "]; c->r[", ra,
                                 "] = (uint32_t)r_; c->r[", rd, "] = (uint32_t)(r_ >> 32); }")),
                  "umaal");
    if (o >= 4) {
        uint32_t sg = o & 2, acc = o & 1;
        std::string p = sg ? cat("(uint64_t)((int64_t)(int32_t)", n, " * (int32_t)", m, ")") : cat("(uint64_t)", n, " * ", m);
        if (acc) p += cat(" + ((uint64_t)c->r[", rd, "] << 32 | c->r[", ra, "])");
        const char *s = S ? "logic_nz64(c, r_)" : "r_";
        const char *nm = !acc ? (sg ? "smull" : "umull") : (sg ? "smlal" : "umlal");
        return op(wrap(cond, cat("{ uint64_t r_ = ", p, "; r_ = ", s, "; c->r[", ra, "] = (uint32_t)r_; c->r[", rd,
                                 "] = (uint32_t)(r_ >> 32); }")),
                  nm);
    }
    throw Unsupported{cat("multiply op ", o)};
}

Insn Lifter::sync(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t rn = bits(w, 16, 4), rt = bits(w, 12, 4), rt2 = bits(w, 0, 4);
    if (!bits(w, 23, 1)) throw Unsupported{"swp"};
    uint32_t size = bits(w, 21, 2), L = bits(w, 20, 1), kind = bits(w, 8, 2);
    auto T = [&](uint32_t s) -> std::pair<const char *, const char *> {
        if (s == 0) return {"32", "uint32_t"};
        if (s == 2) return {"8", "uint8_t"};
        if (s == 3) return {"16", "uint16_t"};
        throw PyFatal("KeyError", "T");
    };
    std::string addr = cat("c->r[", rn, "]");
    if (kind == 0) {
        if (size == 1) throw Unsupported{"lda/stl dword"};
        auto [sz, ty] = T(size);
        if (L) return op(wrap(cond, cat("c->r[", rt, "] = LDA(", sz, ", ", ty, ", ", addr, ");")), "lda");
        return op(wrap(cond, cat("STL(", ty, ", ", addr, ", c->r[", rt2, "]);")), "stl");
    }
    if (size == 1) {
        if (L)
            return op(wrap(cond, cat("{ uint64_t v_ = ldrexd(c, ", addr, "); c->r[", rt, "] = (uint32_t)v_; c->r[", rt + 1,
                                     "] = (uint32_t)(v_ >> 32); }")),
                      "ldrexd");
        return op(wrap(cond, cat("c->r[", rt, "] = strexd(c, ", addr, ", (uint64_t)c->r[", rt2 + 1, "] << 32 | c->r[", rt2, "]);")),
                  "strexd");
    }
    const char *sz = T(size).first;
    if (L) return op(wrap(cond, cat("c->r[", rt, "] = ldrex", sz, "(c, ", addr, ");")), "ldrex");
    return op(wrap(cond, cat("c->r[", rt, "] = strex", sz, "(c, ", addr, ", c->r[", rt2, "]);")), "strex");
}

Insn Lifter::ldst(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t I = bits(w, 25, 1), P = bits(w, 24, 1), U = bits(w, 23, 1), B = bits(w, 22, 1), W = bits(w, 21, 1), L = bits(w, 20, 1);
    uint32_t rn = bits(w, 16, 4), rt = bits(w, 12, 4);
    Off off;
    if (I) {
        if (rn == (uint32_t)PC && rt == (uint32_t)PC && bits(w, 5, 2) == 0 && bits(w, 7, 5) == 2 && P && U && !W && L) {
            Insn i = mk(K_JT_LDR, "", cond, "ldr pc, [pc, rm, lsl #2]");
            i.ts = cat("c->r[", bits(w, 0, 4), "]");
            return i;
        }
        off = {false, 0, shift_imm(w, a, false).first};
    } else {
        off = {true, (int64_t)bits(w, 0, 12), ""};
    }
    Addr ad = addressing(a, rn, off, P, U, W || !P);
    if (!P && off.is_int && off.i == 0) ad.wb = "";
    const char *ld = B ? "LD8" : "LD32", *st = B ? "ST8" : "ST32";
    return ldst_common(a, cond, rt, rn, ad.ea, ad.wb, L, ld, st, cat(L ? "ldr" : "str", B ? "b" : ""), ad.has_lit, ad.lit);
}

Insn Lifter::extra_ldst(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t P = bits(w, 24, 1), U = bits(w, 23, 1), imm = bits(w, 22, 1), W = bits(w, 21, 1), L = bits(w, 20, 1);
    uint32_t rn = bits(w, 16, 4), rt = bits(w, 12, 4), op2 = bits(w, 5, 2);
    Off off = imm ? Off{true, (int64_t)(bits(w, 8, 4) << 4 | bits(w, 0, 4)), ""} : Off{false, 0, R(bits(w, 0, 4), a)};
    Addr ad = addressing(a, rn, off, P, U, W || !P);
    if (!P && imm && off.i == 0) ad.wb = "";
    if (op2 == 1) return ldst_common(a, cond, rt, rn, ad.ea, ad.wb, L, "LD16", "ST16", L ? "ldrh" : "strh", ad.has_lit, ad.lit);
    if (L) {
        const char *ld = op2 == 2 ? "LDS8" : "LDS16";
        return ldst_common(a, cond, rt, rn, ad.ea, ad.wb, true, ld, nullptr, op2 == 2 ? "ldrsb" : "ldrsh", ad.has_lit, ad.lit);
    }
    if (rt & 1) throw Unsupported{"ldrd/strd odd register"};
    return ldst_common(a, cond, rt, rn, ad.ea, ad.wb, op2 == 2, nullptr, nullptr, op2 == 2 ? "ldrd" : "strd", ad.has_lit,
                       ad.lit, true);
}

Insn Lifter::ldm(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t P = bits(w, 24, 1), U = bits(w, 23, 1), S = bits(w, 22, 1), W = bits(w, 21, 1), L = bits(w, 20, 1);
    uint32_t rn = bits(w, 16, 4);
    std::vector<int> regs;
    for (int i = 0; i < 16; i++)
        if (w >> i & 1) regs.push_back(i);
    if (S) throw Unsupported{"ldm/stm user registers"};
    if (regs.empty()) throw Unsupported{"empty register list"};
    int n = (int)regs.size();
    int start = P ? (U ? 4 : -4 * n) : (U ? 0 : -4 * n + 4);
    std::vector<std::string> stmts{cat("uint32_t b_ = c->r[", rn, "];")};
    bool has_pc = regs.back() == PC;
    if (L) {
        for (int i = 0; i < n; i++)
            if (regs[i] != PC) stmts.push_back(cat("uint32_t v", i, "_ = LD32(b_ + ", start + 4 * i, ");"));
        bool rn_in = false;
        for (int r : regs) rn_in |= (uint32_t)r == rn;
        if (W && !rn_in) stmts.push_back(cat("c->r[", rn, "] = b_ ", U ? "+" : "-", " ", 4 * n, ";"));
        for (int i = 0; i < n; i++)
            if (regs[i] != PC) stmts.push_back(cat("c->r[", regs[i], "] = v", i, "_;"));
        if (has_pc) {
            auto join = [&]() {
                std::string s;
                for (size_t i = 0; i < stmts.size(); i++) s += (i ? " " : "") + stmts[i];
                return s;
            };
            if (rn == (uint32_t)SP && W && U) return mk(K_RET, "{ " + join() + " }", cond, "pop pc");
            stmts.insert(stmts.begin() + 1, cat("t_ = LD32(b_ + ", start + 4 * (n - 1), ");"));
            Insn i = mk(K_BX, "uint32_t t_; { " + join() + " }", cond, "ldm pc");
            i.ts = "t_";
            return i;
        }
    } else {
        for (int i = 0; i < n; i++) stmts.push_back(cat("ST32(b_ + ", start + 4 * i, ", ", R((uint32_t)regs[i], a), ");"));
        if (W) stmts.push_back(cat("c->r[", rn, "] = b_ ", U ? "+" : "-", " ", 4 * n, ";"));
    }
    std::string s;
    for (size_t i = 0; i < stmts.size(); i++) s += (i ? " " : "") + stmts[i];
    return op(wrap(cond, "{ " + s + " }"), L ? "ldm" : "stm");
}

Insn Lifter::media(uint32_t w, uint32_t a, const std::string &cond) {
    uint32_t op1 = bits(w, 20, 5), op2 = bits(w, 5, 3);
    uint32_t rd = bits(w, 12, 4), rn = bits(w, 16, 4), rm = bits(w, 0, 4), rs = bits(w, 8, 4);
    std::string D = cat("c->r[", rd, "]"), N = cat("c->r[", rn, "]"), M = cat("c->r[", rm, "]");
    uint32_t rot = bits(w, 10, 2) * 8;
    std::string rv = rot ? cat("ROR32(", M, ", ", rot, ")") : M;
    if (op1 == 0x18 && op2 == 0) {
        uint32_t d = bits(w, 16, 4), acc = bits(w, 12, 4);
        std::string e = cat("usad8(c->r[", rm, "], c->r[", rs, "])", acc == 15 ? std::string() : cat(" + c->r[", acc, "]"));
        return op(wrap(cond, cat("c->r[", d, "] = ", e, ";")), "usad8");
    }
    if ((op1 == 0x1A || op1 == 0x1B) && (op2 & 3) == 2)
        return op(wrap(cond, cat(D, " = sbfx32(", M, ", ", bits(w, 7, 5), ", ", bits(w, 16, 5) + 1, ");")), "sbfx");
    if ((op1 == 0x1E || op1 == 0x1F) && (op2 & 3) == 2)
        return op(wrap(cond, cat(D, " = ubfx32(", M, ", ", bits(w, 7, 5), ", ", bits(w, 16, 5) + 1, ");")), "ubfx");
    if ((op1 == 0x1C || op1 == 0x1D) && (op2 & 3) == 0) {
        uint32_t lsb = bits(w, 7, 5), msb = bits(w, 16, 5);
        if (msb < lsb) throw Unsupported{"bfi msb < lsb"};
        std::string src = rm == 15 ? "0u" : M;
        return op(wrap(cond, cat(D, " = bfi32(", D, ", ", src, ", ", lsb, ", ", msb - lsb + 1, ");")), "bfi");
    }
    if (op1 == 0x1F && op2 == 7) return mk(K_TRAP, cat("rt32_udf(c, ", hx(a), ");"), "", "udf");
    if ((op1 == 0x11 || op1 == 0x13) && op2 == 0 && bits(w, 12, 4) == 15) {
        uint32_t d = bits(w, 16, 4), n_ = bits(w, 0, 4), m_ = bits(w, 8, 4);
        const char *fn = op1 == 0x11 ? "sdiv32" : "udiv32";
        return op(wrap(cond, cat("c->r[", d, "] = ", fn, "(c->r[", n_, "], c->r[", m_, "]);")), fn);
    }
    if (op1 == 0x15 && (op2 == 0 || op2 == 1 || op2 == 6 || op2 == 7)) {
        uint32_t d = bits(w, 16, 4), acc = bits(w, 12, 4), m_ = bits(w, 8, 4), n_ = bits(w, 0, 4);
        const char *rnd = (op2 & 1) ? " + 0x80000000ll" : "";
        std::string prod = cat("(int64_t)(int32_t)c->r[", n_, "] * (int32_t)c->r[", m_, "]");
        std::string e;
        if (op2 < 2) e = acc == 15 ? prod : cat("((int64_t)c->r[", acc, "] << 32) + ", prod);
        else e = cat("((int64_t)c->r[", acc, "] << 32) - ", prod);
        return op(wrap(cond, cat("c->r[", d, "] = (uint32_t)((uint64_t)((", e, ")", rnd, ") >> 32);")), "smmul");
    }
    if (op1 == 0x10 && op2 <= 3) {
        uint32_t d = bits(w, 16, 4), acc = bits(w, 12, 4), m_ = bits(w, 8, 4), n_ = bits(w, 0, 4);
        std::string sw = (op2 & 1) ? cat("ROR32(c->r[", m_, "], 16)") : cat("c->r[", m_, "]");
        std::string lo = cat("(int32_t)(int16_t)c->r[", n_, "] * (int32_t)(int16_t)", sw);
        std::string hi = cat("(int32_t)(int16_t)(c->r[", n_, "] >> 16) * (int32_t)(int16_t)(", sw, " >> 16)");
        std::string e = op2 < 2 ? cat("((int64_t)", lo, " + ", hi, ")") : cat("((int64_t)", lo, " - ", hi, ")");
        if (acc != 15) e = cat(e, " + (int32_t)c->r[", acc, "]");
        return op(wrap(cond, cat("{ int64_t s_ = ", e, "; if (s_ != (int32_t)s_) c->q = 1; c->r[", d, "] = (uint32_t)s_; }")), "smuad");
    }
    if (op1 == 0x08 && op2 == 5) return op(wrap(cond, cat(D, " = sel32(c, ", N, ", ", M, ");")), "sel");
    if (op1 == 0x08 && (op2 & 1) == 0) {
        uint32_t sh = bits(w, 7, 5);
        if (op2 & 2) {
            std::string b = cat("(uint32_t)((int32_t)", M, " >> ", sh ? sh : 31, ")");
            return op(wrap(cond, cat(D, " = (", N, " & 0xFFFF0000u) | (", b, " & 0xFFFFu);")), "pkhtb");
        }
        return op(wrap(cond, cat(D, " = (", N, " & 0xFFFFu) | ((", M, " << ", sh, ") & 0xFFFF0000u);")), "pkhbt");
    }
    if ((op1 == 0x0A || op1 == 0x0B || op1 == 0x0E || op1 == 0x0F) && (op2 & 1) == 0) {
        uint32_t sh = bits(w, 7, 5);
        std::string src = !bits(w, 6, 1) ? cat("(int64_t)(int32_t)(", M, " << ", sh, ")")
                                         : cat("(int64_t)((int32_t)", M, " >> ", sh ? sh : 31, ")");
        if (op1 & 4) return op(wrap(cond, cat(D, " = usat32(c, ", src, ", ", bits(w, 16, 5), ");")), "usat");
        return op(wrap(cond, cat(D, " = ssat32(c, ", src, ", ", bits(w, 16, 5) + 1, ");")), "ssat");
    }
    if (op2 == 3 && (op1 == 0x0A || op1 == 0x0B || op1 == 0x0E || op1 == 0x0F)) {
        const char *cast = op1 == 0x0A ? "(uint32_t)(int32_t)(int8_t)" : op1 == 0x0B ? "(uint32_t)(int32_t)(int16_t)"
                         : op1 == 0x0E ? "(uint32_t)(uint8_t)" : "(uint32_t)(uint16_t)";
        const char *nm = op1 == 0x0A ? "sxtb" : op1 == 0x0B ? "sxth" : op1 == 0x0E ? "uxtb" : "uxth";
        std::string e = rn == 15 ? cat(cast, rv) : cat(N, " + ", cast, rv);
        return op(wrap(cond, cat(D, " = ", e, ";")), nm);
    }
    if (op1 == 0x0C && op2 == 3) {
        std::string e = cat("(", rv, " & 0x00FF00FFu)");
        if (rn != 15) e = cat("(((", N, " & 0xFFFFu) + (", e, " & 0xFFFFu)) & 0xFFFFu) | (((", N, " >> 16) + (", e, " >> 16)) << 16)");
        return op(wrap(cond, cat(D, " = ", e, ";")), "uxtb16");
    }
    if (op1 == 0x0B && op2 == 1) return op(wrap(cond, cat(D, " = __builtin_bswap32(", M, ");")), "rev");
    if (op1 == 0x0B && op2 == 5) return op(wrap(cond, cat(D, " = rev16_32(", M, ");")), "rev16");
    if (op1 == 0x0F && op2 == 5) return op(wrap(cond, cat(D, " = revsh32(", M, ");")), "revsh");
    if (op1 == 0x0F && op2 == 1) return op(wrap(cond, cat(D, " = rbit32(", M, ");")), "rbit");
    if (op1 == 0x05 && op2 == 4) return op(wrap(cond, cat(D, " = uadd8(c, ", N, ", ", M, ");")), "uadd8");
    if (op1 == 0x05 && op2 == 7) return op(wrap(cond, cat(D, " = usub8(c, ", N, ", ", M, ");")), "usub8");
    if (op1 == 0x06 && op2 == 4) return op(wrap(cond, cat(D, " = uqadd8(", N, ", ", M, ");")), "uqadd8");
    if (op1 == 0x06 && op2 == 7) return op(wrap(cond, cat(D, " = uqsub8(", N, ", ", M, ");")), "uqsub8");
    if ((op1 == 0x01 || op1 == 0x02 || op1 == 0x03 || op1 == 0x05 || op1 == 0x06 || op1 == 0x07) &&
        (op2 <= 4 || op2 == 7)) {
        int sg = op1 < 4, kind = (int)(op1 & 3) - 1;
        static const char *const sn[] = {"s", "q", "sh"}, *const un[] = {"u", "uq", "uh"};
        std::string nm = sg ? sn[kind] : un[kind];
        nm += op2 == 0 ? "add16" : op2 == 1 ? "asx" : op2 == 2 ? "sax" : op2 == 3 ? "sub16" : op2 == 4 ? "add8" : "sub8";
        return op(wrap(cond, cat(D, " = par_addsub(c, ", N, ", ", M, ", ", sg, ", ", kind, ", ", op2, ");")), nm);
    }
    char b[8];
    snprintf(b, sizeof b, "%#x", op1);
    throw Unsupported{cat("media op1 ", op1 ? b : "0x0", " op2 ", op2)};
}

Insn Lifter::cp15(uint32_t w, uint32_t a, const std::string &cond) {
    if ((w & 0x0FF00FFF) == 0x0C500F1E || (w & 0x0FF00FFF) == 0x0C500F0E) {
        uint32_t rt = bits(w, 12, 4), rt2 = bits(w, 16, 4);
        return op(wrap(cond, cat("{ uint64_t t_ = rt_ticks(); c->r[", rt, "] = (uint32_t)t_; c->r[", rt2, "] = (uint32_t)(t_ >> 32); }")),
                  (w & 0x0FF00FFF) == 0x0C500F1E ? "mrrc cntvct" : "mrrc cntpct");
    }
    if (bits(w, 24, 4) == 0xE && bits(w, 4, 1)) {
        uint32_t L = bits(w, 20, 1), opc1 = bits(w, 21, 3), crn = bits(w, 16, 4), rt = bits(w, 12, 4), opc2 = bits(w, 5, 3),
                 crm = bits(w, 0, 4);
        if (opc1 == 0 && crn == 13 && crm == 0 && (opc2 == 2 || opc2 == 3)) {
            const char *reg = opc2 == 3 ? "tpidruro" : "tpidrurw";
            if (L) return op(wrap(cond, cat("c->r[", rt, "] = c->", reg, ";")), "mrc tls");
            return op(wrap(cond, cat("c->", reg, " = c->r[", rt, "];")), "mcr tls");
        }
        if (opc1 == 0 && crn == 14 && crm == 0 && opc2 == 0 && L) return op(wrap(cond, cat("c->r[", rt, "] = 19200000u;")), "mrc cntfrq");
        if ((crn == 7 && crm == 10) || (crn == 7 && crm == 5)) return op("__atomic_thread_fence(__ATOMIC_SEQ_CST);", "cp15 barrier");
    }
    char b[16];
    snprintf(b, sizeof b, "%08x", w);
    throw Unsupported{cat("cp15 ", b)};
}

}  // namespace glgen32
