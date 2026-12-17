// AArch64 -> C static recompiler: the Lifter (one word -> Insn) and the FP/SIMD asm form.
//
// Derived from LASRecomp runtime/gen/lifter.cpp at 3dcde482 (PR #861), Copyright (c) 2026 Peiikai, MIT License (see
// tools/guest-lifter/LICENSE and cpp/NOTICE). Modified for guest-lifter (owner 11-20): the 16-bit by-element Rm fix
// (2ae3f9a), namespace glgen; glgen rewrite step 3 (11-21): the integer groups are decoded into ir::Inst
// (a64/decode.cpp) and printed from it (emit/int.cpp); what stays here is the FP/SIMD asm form, the text helpers and
// the dispatch; step 6 (11-22): the asm form is one free function, simd_asm (no second Lifter for --vlocal), AsmInsn
// holds its operands in fixed arrays and masks, and a batch's scratch use is counted (AsmScratch). gaddr() is kept:
// with DYN_BASE off (guest-lifter has no --dyn-base) it prints exactly what hx() does.
//
// Integer, memory, and control flow are translated to C. FP/SIMD instructions (and CRC32) are either re-emitted as
// inline assembly (simd "asm", AArch64 hosts), with guest V registers loaded from / stored to the Cpu struct around
// each batch, so their semantics are bit-exact by construction, or lowered to portable C (simd "c", simd_c.cpp +
// runtime/simd.h).
#include "glgen_internal.hpp"

#include "a64/decode.hpp"
#include "emit/emit.hpp"

#include <algorithm>
#include <cstdio>

namespace glgen {

const char *const COND_NAMES[16] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                                    "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};
const int SCRATCH[9] = {9, 10, 11, 12, 13, 14, 15, 16, 17};

thread_local bool DYN_BASE = false;

int asm_flags_reg(uint32_t xs) { return xs >> 16 & 1 ? 8 : 16; }

std::string hexs(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "%llx", (unsigned long long)v);
    return b;
}

std::string hx(uint64_t v) { return "0x" + hexs(v) + "ull"; }

std::string hx_signed(int64_t v) { return v < 0 ? "0x-" + hexs((uint64_t)-v) + "ull" : hx((uint64_t)v); }

std::string hex08(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "%08x", v);
    return b;
}

// gen.py --dyn-base (Android): the guest window starts wherever the process has room instead of at CANON. Addresses
// the code derives from its own pc (ADR / ADRP, literal loads, return addresses, branch and dispatch targets, svc /
// brk / udf sites) are then emitted as GB + offset, GB being the window's actual start (a local of every function
// that uses it, read from lasgame_gb). Without the flag the output is unchanged. From LASRecompAndroid by mamcjr (MIT).
std::string gaddr(uint64_t v) {
    if (DYN_BASE && CANON <= v && v < CANON + WINDOW) return "(GB + 0x" + hexs(v - CANON) + "ull)";
    return hx(v);
}

std::string join(std::span<const std::string> v, const std::string &sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); i++) {
        if (i) s += sep;
        s += v[i];
    }
    return s;
}

// ---------------------------------------------------------------- Lifter

Lifter::Lifter(uint64_t base_, const std::string &simd) : base(base_) {
    if (simd != "asm" && simd != "c") throw GenError("simd='" + simd + "'");
    sc = simd == "c";
}

static AsmInsn ldst_simd(uint32_t w, uint64_t pc);
static AsmInsn fp_simd(uint32_t w);

// CRC32 on an aarch64 host: the host has the same instruction (asm form)
static AsmInsn crc_asm(uint32_t w) {
    AsmInsn a;
    a.word = w;
    for (auto [p, r] : {std::pair<int, int>{0, (int)bits(w, 0, 5)}, {5, (int)bits(w, 5, 5)}, {16, (int)bits(w, 16, 5)}})
        if (r != 31) a.add_gpr(p, r);
    return a;
}

AsmInsn simd_asm(uint32_t w, uint64_t pc, int sub) {
    if (sub == ir::Crc) return crc_asm(w);
    if (sub == ir::SimdLdSt) return ldst_simd(w, pc);
    return fp_simd(w);
}

// pc is absolute. Integer words: decode, then print (emit_int). An integer encoding the lifter does not translate is
// thrown as Unsupported here, at this one boundary, because the callers still turn it into their trap text (until
// the error path of step 8).
Insn Lifter::lift(uint32_t w, uint64_t pc, const CWriter &cw) const {
    auto d = a64::try_decode(w, pc);
    if (!d) throw Unsupported(a64::why_text(d.error(), w));
    const ir::Inst &i = *d;
    if (i.op != ir::Op::Simd) return emit_int(i, pc, sc, cw);
    if (sc) {
        SimdC s(cw);
        Insn in = Insn::op(i.sub == ir::Crc ? s.crc(w) : i.sub == ir::SimdLdSt ? s.ldst(w, pc) : s.dp(w, pc));
        in.fx = s.fx;
        return in;
    }
    return Insn::as(simd_asm(w, pc, i.sub));
}

// FP/SIMD loads and stores are passed through as asm; GPR address regs are remapped.
static AsmInsn ldst_simd(uint32_t w, uint64_t pc) {
    int rt = (int)bits(w, 0, 5);
    if (bits(w, 27, 3) == 0b011 && bits(w, 24, 2) == 0) {  // literal -> LDR (imm, offset 0) via scratch
        int opc = (int)bits(w, 30, 2);
        int size, o;
        if (opc == 0) size = 2, o = 1;
        else if (opc == 1) size = 3, o = 1;
        else if (opc == 2) size = 0, o = 3;
        else throw GenError("KeyError: 3");
        uint64_t addr = pc + (uint64_t)(sext(bits(w, 5, 19), 19) * 4);
        uint32_t nw = ((uint32_t)size << 30) | 0x3D000000u | ((uint32_t)o << 22) | (31u << 5) | (uint32_t)rt;
        AsmInsn a;
        a.word = nw;
        a.vregs = 1u << rt;
        a.has_const = true, a.const_pos = 5, a.const_val = addr;
        return a;
    }
    if (bits(w, 31, 1) == 0 && (bits(w, 24, 6) == 0b001100 || bits(w, 24, 6) == 0b001101)) {  // structures
        int post = (int)bits(w, 23, 1);
        int rn = (int)bits(w, 5, 5), rm = (int)bits(w, 16, 5);
        int n;
        if (bits(w, 24, 1) == 0) {
            switch (bits(w, 12, 4)) {
                case 0: case 2: n = 4; break;
                case 4: case 6: n = 3; break;
                case 7: n = 1; break;
                case 8: case 10: n = 2; break;
                default: throw Unsupported("ldst multiple opcode");
            }
        } else {
            n = (int)(((bits(w, 13, 1) << 1) | bits(w, 21, 1)) + 1);
        }
        AsmInsn a;
        a.word = w;
        for (int i = 0; i < n; i++) a.vregs |= 1u << ((rt + i) % 32);
        a.add_gpr(5, rn == 31 ? GPR_SP : rn);
        if (post && rm != 31) a.add_gpr(16, rm);
        return a;
    }
    int rn = (int)bits(w, 5, 5);
    AsmInsn a;
    a.word = w;
    a.add_gpr(5, rn == 31 ? GPR_SP : rn);
    a.vregs = 1u << rt;
    if (bits(w, 27, 3) == 0b101) {  // pair
        a.vregs |= 1u << bits(w, 10, 5);
    } else if (bits(w, 27, 3) == 0b111 && bits(w, 24, 2) == 0 && bits(w, 21, 1) && bits(w, 10, 2) == 2) {
        int rm = (int)bits(w, 16, 5);
        if (rm != 31) a.add_gpr(16, rm);
    }
    return a;
}

// ------------------------------------------------------------ FP / SIMD data processing

static AsmInsn fp_simd(uint32_t w) {
    int rd = (int)bits(w, 0, 5), rn = (int)bits(w, 5, 5), rm = (int)bits(w, 16, 5), ra = (int)bits(w, 10, 5);
    if ((w & 0x9F000400) == 0x0F000000 || (w & 0xDF000400) == 0x5F000000) {
        // x indexed element: where the index is H:L:M, Rm is v0-v15 and bit 20 (M) is part of the index
        // (guest-lifter 2ae3f9a: 16-bit integer lanes; prop/guest-lifter/fp16-elem-rm: FP16, FMLAL/FMLSL, BFMLAL)
        int sz = (int)bits(w, 22, 2), opc = (int)bits(w, 12, 4), U = (int)bits(w, 29, 1);
        bool vec = (w & 0x9F000400) == 0x0F000000;
        bool rm4 = false;
        if (sz == 1)  // 16-bit lanes, except BFDOT (U0 1111) and FCMLA (U1 0xx1): their index is H:L or H, Rm is M:Rm
            rm4 = !(!U && opc == 15) && !(U && (opc & 9) == 1);
        else if (sz == 0)  // FP16 FMLA / FMLS / FMUL (U0 0001 0101 1001), FMULX (U1 1001); not SUDOT/USDOT (1111)
            rm4 = (!U && (opc == 1 || opc == 5 || opc == 9)) || (U && opc == 9);
        else if (sz == 2)  // FMLAL / FMLSL (U0 0000 0100), FMLAL2 / FMLSL2 (U1 1000 1100)
            rm4 = vec && ((!U && (opc == 0 || opc == 4)) || (U && (opc == 8 || opc == 12)));
        else  // BFMLALB/T (U0 1111)
            rm4 = vec && !U && opc == 15;
        if (rm4) rm &= 15;
    }
    auto V = [](int r) { return 1u << r; };
    // Only fields that are registers in this encoding (prop/guest-lifter/powf-a64): bits 14:10 are Ra only in FP
    // 3-source and crypto 4-register (EOR3/BCAX); bits 20:16 are no register in the forms below. A phantom V operand
    // is an in/out of the asm batch, so reglocal keeps it live and stores its local at the next exit or call: after a
    // call that local is stale (a callee may clobber v4-v7/v16-v31, reload_call takes back v0-v3 only), and the stale
    // value replaced what the callee left (libc powf a64~native: ORR (vector) = MOV vd, vn named v7 through bits 14:10).
    bool has_ra = (w & 0x5F000000) == 0x1F000000 || (w & 0xFF800000) == 0xCE000000;
    bool no_rm = (w & 0x9F3E0C00) == 0x0E200800 ||                                   // two-register misc
                 (w & 0xDF3E0C00) == 0x5E200800 ||                                   // scalar two-register misc
                 (w & 0x9F3E0C00) == 0x0E300800 ||                                   // across lanes
                 (w & 0xDF3E0C00) == 0x5E300800 ||                                   // scalar pairwise
                 (w & 0x9F7E0C00) == 0x0E780800 ||                                   // FP16 two-register misc
                 (w & 0xDF7E0C00) == 0x5E780800 ||                                   // scalar FP16 two-register misc
                 ((w & 0x9F800400) == 0x0F000400 && bits(w, 19, 4) != 0) ||        // shift by immediate
                 ((w & 0xDF800400) == 0x5F000400 && bits(w, 19, 4) != 0) ||        // scalar shift by immediate
                 (w & 0xFF3E0C00) == 0x4E280800 ||                                   // AES
                 (w & 0xFF3E0C00) == 0x5E280800 ||                                   // SHA two-register
                 (w & 0xDFE08400) == 0x5E000400 ||                                   // scalar DUP (element): imm5
                 (w & 0xFFE08400) == 0x6E000400;                                     // INS (element): imm5, imm4
    uint32_t vregs = V(rd) | V(rn) | (no_rm ? 0 : V(rm)) | (has_ra ? V(ra) : 0);
    if ((w & 0x9FF80400) == 0x0F000400) vregs = V(rd);  // modified immediate (MOVI/MVNI/ORR/BIC/FMOV): Rn is a:b:c:d:e
    int gpos = -1, greg = 0;  // (the one general operand: bit position, register)
    bool flags = false;
    if ((w & 0x5F20FC00) == 0x1E200000) {  // FP <-> integer
        int opcode = (int)bits(w, 16, 3);
        if (opcode == 0 || opcode == 1 || opcode == 4 || opcode == 5 || opcode == 6) {
            gpos = 0, greg = rd;
            vregs = V(rn);
        } else {
            gpos = 5, greg = rn;
            vregs = V(rd);
        }
    } else if ((w & 0x5F200000) == 0x1E000000) {  // FP <-> fixed point
        int opcode = (int)bits(w, 16, 3);
        if (opcode == 0 || opcode == 1) {
            gpos = 0, greg = rd;
            vregs = V(rn);
        } else {
            gpos = 5, greg = rn;
            vregs = V(rd);
        }
    } else if ((w & 0x9FE08400) == 0x0E000400 && bits(w, 29, 1) == 0) {  // AdvSIMD copy
        int imm4 = (int)bits(w, 11, 4);
        if (imm4 == 1 || imm4 == 3) {
            gpos = 5, greg = rn;
            vregs = V(rd);
        } else if (imm4 == 5 || imm4 == 7) {
            gpos = 0, greg = rd;
            vregs = V(rn);
        } else {
            vregs = V(rd) | V(rn);
        }
    } else if ((w & 0xBFE08C00) == 0x0E000000) {  // TBL/TBX
        int n = (int)bits(w, 13, 2) + 1;
        vregs = V(rd) | V(rm);
        for (int i = 0; i < n; i++) vregs |= V((rn + i) % 32);
    }
    if ((w & 0x5F203C00) == 0x1E202000 || (w & 0x5F200C00) == 0x1E200400 || (w & 0x5F200C00) == 0x1E200C00) flags = true;
    AsmInsn a;
    a.word = w;
    a.vregs = vregs;
    if (gpos >= 0 && greg != 31) a.add_gpr(gpos, greg);  // register 31 is zr in these encodings
    a.flags = flags;
    return a;
}

// Whether a fits the scratch registers of a batch that already maps the guest registers in `mapped` (bit g, GPR_SP =
// bit 32) and uses `n` scratch registers: emit_asm_batch would map each new register (stopping with Unsupported at the
// ninth), then each constant. On true the batch state takes a's registers. A constant that finds no scratch stops the
// generator, as it did when the whole batch was printed to test the limit.
bool AsmScratch::add(const AsmInsn &a) {
    uint64_t m = mapped;
    int k = n;
    for (auto g : a) {
        if (m >> g.reg & 1) continue;
        if (k >= 9) return false;
        m |= 1ull << g.reg, k++;
    }
    if (a.has_const) {
        if (k >= 9) throw GenError("IndexError: list index out of range");
        k++;
    }
    mapped = m, n = k;
    return true;
}

// Emit one inline-asm block for a run of FP/SIMD instructions.
std::string emit_asm_batch(const std::vector<const AsmInsn *> &batch) {
    uint32_t vregs = 0;
    std::vector<std::pair<int, int>> gmap;  // (guest reg, scratch), insertion order
    bool flags = false;
    std::vector<std::pair<int, uint64_t>> consts;
    std::vector<uint32_t> words;
    auto find = [&](int g) -> int {
        for (auto &e : gmap)
            if (e.first == g) return e.second;
        return -1;
    };
    for (const AsmInsn *a : batch) {
        vregs |= a->vregs;
        flags |= a->flags;
        uint32_t w = a->word;
        for (auto g : *a) {
            if (find(g.reg) < 0) {
                if (gmap.size() + consts.size() >= 9) throw Unsupported("scratch exhausted");
                gmap.push_back({g.reg, SCRATCH[gmap.size() + consts.size()]});
            }
            w = (w & ~(31u << g.pos)) | ((uint32_t)find(g.reg) << g.pos);
        }
        if (a->has_const) {
            size_t k = gmap.size() + consts.size();
            if (k >= 9) throw GenError("IndexError: list index out of range");
            int s = SCRATCH[k];
            consts.push_back({s, a->const_val});
            w = (w & ~(31u << a->const_pos)) | ((uint32_t)s << a->const_pos);
        }
        words.push_back(w);
    }
    auto each_v = [&](auto f) {
        for (int v = 0; v < 32; v++)
            if (vregs >> v & 1) f(v);
    };
    uint32_t xs = 0;  // (scratch registers x9-x17 as bits)
    for (auto &e : gmap) xs |= 1u << e.second;
    for (auto &e : consts) xs |= 1u << e.first;
    const int fr = asm_flags_reg(xs);
    std::vector<std::string> lines;
    std::vector<std::string> ins = {"\"r\"(c)"};
    for (auto [g, s] : gmap) {
        int off = g == GPR_SP ? OFF_SP : OFF_X + 8 * g;
        lines.push_back(cat("ldr x", s, ", [%0, #", off, "]"));
    }
    for (auto [s, val] : consts) {
        ins.push_back("\"r\"(" + gaddr(val) + ")");
        lines.push_back(cat("mov x", s, ", %", (int)ins.size() - 1));
    }
    each_v([&](int v) { lines.push_back(cat("ldr q", v, ", [%0, #", OFF_V + 16 * v, "]")); });
    if (flags) {
        lines.push_back(cat("ldr x", fr, ", [%0, #", OFF_NZCV, "]"));
        lines.push_back(cat("msr nzcv, x", fr));
    }
    for (uint32_t x : words) lines.push_back(".inst 0x" + hex08(x));
    if (flags) {
        lines.push_back(cat("mrs x", fr, ", nzcv"));
        lines.push_back(cat("str x", fr, ", [%0, #", OFF_NZCV, "]"));
    }
    each_v([&](int v) { lines.push_back(cat("str q", v, ", [%0, #", OFF_V + 16 * v, "]")); });
    for (auto [g, s] : gmap) {
        int off = g == GPR_SP ? OFF_SP : OFF_X + 8 * g;
        lines.push_back(cat("str x", s, ", [%0, #", off, "]"));
    }
    std::vector<std::string> clob;
    each_v([&](int v) { clob.push_back(cat("\"v", v, "\"")); });
    if (flags) xs |= 1u << fr;
    for (int s = 0; s < 32; s++)
        if (xs >> s & 1) clob.push_back(cat("\"x", s, "\""));
    clob.push_back("\"cc\"");
    clob.push_back("\"memory\"");
    std::string body = join(lines, "\\n\\t");
    return "__asm__ volatile(\"" + body + "\" :: " + join(ins, ", ") + " : " + join(clob, ", ") + ");";
}

}  // namespace glgen
