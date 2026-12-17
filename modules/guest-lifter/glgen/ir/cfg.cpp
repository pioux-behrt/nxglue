// glgen IR: build_func, a guest function as blocks (lifter stage S3.1). SPDX-License-Identifier: MIT. guest-lifter's own code.
//
// What each instruction reads and writes comes from ir::effects() for the integer ops (glgen rewrite step 4), for FP/SIMD
// under --simd c from what SimdC recorded as it printed the registers (Insn::fx) and, with --vlocal, from the word's asm
// form (simd_asm: its V operands; step 6); asm-form instructions (--simd asm) from their operand list. So no generated
// text is scanned. The kind and the target of each instruction come from its lift (the register-local form), as emit
// sees them (excl=idiom fuses a loop into its first instruction).
#include "func.hpp"
#include "../gen_parts.hpp"
#include "../a64/decode.hpp"

#include <algorithm>

namespace glgen::ir {

namespace {

constexpr int SPB = 31;

// Integer ops: ir::effects. A CASP whose Rs or Rt is register 31 names register 32 (its pair's second half): the
// generator stops there, as the text scan did (its C names c->x[32]).
Effects int_effects(const Inst &d) {
    if (d.op == Op::Excl && d.sub == Casp && (d.rm.n == 31 || d.rd.n == 31))
        throw GenError("reglocal: register token 'x32' outside x0-x30/sp (the C++ port keeps registers as bits)");
    return effects(d);
}

uint64_t vbits(uint32_t vm) { return (uint64_t)vm << 32; }

// the V registers an instruction surely writes (as register bits)
uint64_t v_sure_defs(uint32_t w, uint32_t d, uint32_t io) {
    if (asm_is_mem(w)) return vbits(d | (bits(w, 22, 1) ? io : 0));
    uint32_t rd = 1u << bits(w, 0, 5);
    return vbits(d | (io & rd));
}

bool writeback(uint32_t w) {
    if (bits(w, 31, 1) == 0 && (bits(w, 24, 6) == 0b001100 || bits(w, 24, 6) == 0b001101)) return bits(w, 23, 1) == 1;
    if (bits(w, 27, 3) == 0b101) return bits(w, 23, 2) == 1 || bits(w, 23, 2) == 3;
    if (bits(w, 27, 3) == 0b111 && bits(w, 24, 2) == 0 && !bits(w, 21, 1)) return bits(w, 10, 2) == 1 || bits(w, 10, 2) == 3;
    return false;
}

int gbit(int g) {
    if (g == GPR_SP) return SPB;
    if (g < 0 || g > 30) throw GenError("reglocal: asm operand x" + std::to_string(g) + " outside x0-x30/sp");
    return g;
}

}  // namespace

bool asm_is_mem(uint32_t w) { return bits(w, 25, 1) == 0 && bits(w, 27, 1) == 1; }

void asm_v_du(const AsmInsn &a, uint32_t &u, uint32_t &d, uint32_t &io) {
    uint32_t w = a.word, vr = a.vregs;
    u = d = io = 0;
    if (asm_is_mem(w)) {
        if (bits(w, 31, 1) == 0 && (bits(w, 24, 6) == 0b001100 || bits(w, 24, 6) == 0b001101)) {  // structures
            (bits(w, 22, 1) ? io : u) = vr;
            return;
        }
        (bits(w, 22, 1) ? d : u) = vr;
        return;
    }
    if ((w & 0x5F000000) == 0x1E000000 || (w & 0x5F000000) == 0x1F000000) {  // scalar FP data processing
        uint32_t rd = 1u << bits(w, 0, 5), rn = 1u << bits(w, 5, 5), rm = 1u << bits(w, 16, 5), ra = 1u << bits(w, 10, 5);
        if (a.ngprs) {
            (a.gprs[0].pos == 0 ? u : d) = vr;
            return;
        }
        if ((w & 0x5F200000) == 0x1E000000) {  // fixed point <-> FP with zr: conservative
            io = vr;
            return;
        }
        if (a.flags && (w & 0x5F200C00) != 0x1E200C00) {  // fcmp / fccmp: no destination
            u = rn | rm;
            return;
        }
        if ((w & 0x5F000000) == 0x1F000000) {
            u = rn | rm | ra, d = rd;
            return;
        }
        if ((w & 0x5F201C00) == 0x1E201000) {  // fmov immediate
            d = rd;
            return;
        }
        if ((w & 0x5F200C00) == 0x1E200800 || (w & 0x5F200C00) == 0x1E200C00) {  // 2-source, fcsel
            u = rn | rm, d = rd;
            return;
        }
        if ((w & 0x5F207C00) == 0x1E204000) {  // 1-source
            u = rn, d = rd;
            return;
        }
        io = vr;
        return;
    }
    io = vr;  // AdvSIMD and the rest
}

std::vector<GDu> asm_g_du(const AsmInsn &a) {
    bool mem = asm_is_mem(a.word);
    bool wb = mem && writeback(a.word);
    std::vector<GDu> out;
    for (auto g : a) out.push_back({g.reg, g.pos, mem || g.pos != 0, (wb && g.pos == 5) || (!mem && g.pos == 0)});
    return out;
}

Func build_func(const RlModule &m, const RlOpts &o, uint64_t entry, uint64_t end, const JTables &tables) {
    Func f;
    f.entry = entry, f.end = end;
    const size_t n = (size_t)((end - entry) / 4);
    f.ins.assign(n, FIns{});
    f.vlocal = o.vlocal && m.simd_c;
    std::vector<uint8_t> lead(n + 1, 0);  // (a block starts here)
    std::vector<std::vector<uint32_t>> tsucc;  // (jump-table targets of a br, by instruction; few)
    std::vector<uint32_t> tsucc_at;
    auto idx = [&](uint64_t t) { return (uint32_t)((t - entry) / 4); };
    if (n) lead[0] = 1;
    for (size_t i = 0; i < n; i++) {
        const uint64_t a = entry + 4 * i;
        const uint32_t word = m.text.word(a);
        const Insn in = m.lift(a);
        FIns &x = f.ins[i];
        const Kind k = x.kind = in.kind;
        const Inst d = a64::decode(word, a);
        bool ends = false;
        if (k == Kind::op || k == Kind::trap) {
            const bool simd = d.op == Op::Simd && k == Kind::op;
            Effects e{};
            bool vref = false;
            if (simd) {  // FP/SIMD C: what SimdC recorded as it printed; all of it but CRC32 touches V state
                e.use.bits = in.fx.use, e.def.bits = in.fx.def, e.flags_use = in.fx.flags_use, e.flags_def = in.fx.flags_def;
                vref = d.sub != Crc;
            } else {
                e = int_effects(d);
            }
            x.use = e.use.bits, x.def = e.def.bits;
            bool vop = false;
            if (f.vlocal && simd) {  // V operands from the word's asm form
                bool asm_ok = false;
                AsmInsn ai;
                try {
                    ai = simd_asm(word, a, d.sub);
                    asm_ok = true;
                } catch (const Unsupported &) {
                }
                if (asm_ok) {
                    uint32_t vu, vd, vio;
                    asm_v_du(ai, vu, vd, vio);
                    f.vdefs |= v_sure_defs(ai.word, vd, vio);
                    x.use |= vbits(vu | vio);
                    x.def |= vbits(vd | vio);
                    vop = true;
                } else if (vref) {
                    f.vlocal = false;  // (V state touched where the decode sees none: keep this function in the struct)
                }
            }
            x.fl = (e.save ? F_SAVE : 0) | (e.flags_use ? F_FUSE : 0) | (e.flags_def ? F_FDEF : 0) | (e.svc ? F_SVC : 0) |
                   (e.ctl ? F_CTL : 0) | (vref ? F_VREF : 0) | (vop ? F_VOP : 0) |
                   (d.op == Op::Msr && d.sub == Fpcr ? F_FPCRW : 0);
            if (e.svc) f.full = true, ends = true;
            if (k == Kind::trap) ends = true;
        } else if (k == Kind::asm_) {
            for (auto &g : asm_g_du(in.asm_)) {
                uint64_t b = 1ull << gbit(g.g);
                if (g.use) x.use |= b;
                if (g.def) x.def |= b;
            }
            uint32_t vu, vd, vio;
            asm_v_du(in.asm_, vu, vd, vio);
            f.vdefs |= v_sure_defs(in.asm_.word, vd, vio);
            x.fl = in.asm_.flags ? F_FDEF : 0;
            x.use |= vbits(vu | vio);
            x.def |= vbits(vd | vio);
        } else if (k == Kind::bcond) {
            Effects e = effects(d);
            x.use = e.use.bits;
            x.fl = e.flags_use ? F_FUSE : 0;
            x.target = in.target;
            if (f.inside(in.target)) lead[idx(in.target)] = 1;
            ends = true;
        } else if (k == Kind::b) {
            x.target = in.target;
            if (f.inside(in.target)) lead[idx(in.target)] = 1;
            ends = true;
        } else if (k == Kind::blr || k == Kind::br) {
            x.use = effects(d).use.bits;
            ends = true;
            if (k == Kind::br) {
                auto jt = tables.find(a);
                if (jt != tables.end() && jt->second.all) x.fl = F_ALL, f.any_all = true;
                else if (jt != tables.end() && jt->second) {
                    std::vector<uint32_t> ts;
                    for (uint64_t t : jt->second.targets)
                        if (f.inside(t)) ts.push_back(idx(t)), lead[idx(t)] = 1;
                    tsucc.push_back(std::move(ts)), tsucc_at.push_back((uint32_t)i);
                }
                if (jt != tables.end() && jt->second) f.full = true;  // (the dispatch fallback can leave with any state)
            }
        } else if (k == Kind::bl) {
            x.target = in.target;
            ends = true;
        } else {  // ret
            ends = true;
        }
        if (ends) lead[i + 1] = 1;
        if (bits(word, 25, 1) == 0 && bits(word, 26, 2) == 0b11 && bits(word, 22, 1) == 0 && bits(word, 5, 5) == 31) {
            if (bits(word, 27, 3) == 0b101) f.vsaved |= 1ull << (32 + bits(word, 0, 5)) | 1ull << (32 + bits(word, 10, 5));
            else if (bits(word, 27, 3) == 0b111) f.vsaved |= 1ull << (32 + bits(word, 0, 5));
        }
    }
    if (n) {
        Kind lk = f.ins[n - 1].kind;
        f.falls_off = !(lk == Kind::b || lk == Kind::br || lk == Kind::ret || lk == Kind::trap);
    }
    if (f.any_all) std::fill(lead.begin(), lead.end(), 1);  // (an 'all' br may land on any instruction)
    for (size_t i = 0; i < n; i++) {
        FIns &x = f.ins[i];
        f.any_vop |= (x.fl & F_VOP) != 0;
        f.refs |= x.use | x.def, f.alldefs |= x.def;
    }
    // the IPA view: V state touched with its V operands unknown reads and writes every V register
    const bool vl = f.vlocal && f.any_vop;
    for (size_t i = 0; i < n; i++) {
        FIns &x = f.ins[i];
        if ((x.kind == Kind::op || x.kind == Kind::trap) && (x.fl & F_VREF) && !(vl && (x.fl & F_VOP))) x.fl |= F_VSTRUCT;
        f.ipa_wbase |= f.ipa_def((uint32_t)i);
        if (x.kind == Kind::bl || x.kind == Kind::blr) f.ipa_wbase |= 1ull << 30;
    }
    // blocks
    f.block_of.assign(n, 0);
    for (size_t i = 0; i < n;) {
        size_t j = i + 1;
        while (j < n && !lead[j]) j++;
        Block b{};
        b.pc = entry + 4 * i, b.first = (uint32_t)i, b.n = (uint32_t)(j - i);
        for (size_t k = i; k < j; k++) f.block_of[k] = (uint32_t)f.blocks.size();
        f.blocks.push_back(b);
        i = j;
    }
    uint64_t mwc = 0;  // (x0..x(ret_x - 1))
    for (int r = 0; r < o.ret_x && r < 31; r++) mwc |= 1ull << r;
    std::vector<std::vector<uint32_t>> preds(f.blocks.size());
    size_t ti = 0;
    for (size_t bi = 0; bi < f.blocks.size(); bi++) {
        Block &b = f.blocks[bi];
        for (uint32_t k = b.first + b.n; k-- > b.first;) {  // (gen / kill, backward)
            b.gen = f.ipa_use(k) | (b.gen & ~f.ipa_def(k));
            b.kill |= f.ipa_def(k);
            if (!(f.ins[k].fl & F_CTL)) b.mdef |= f.ipa_def(k) & mwc;
        }
        const uint32_t l = b.last();
        const FIns &x = f.ins[l];
        std::vector<uint32_t> s;
        const bool next = l + 1 < n;
        switch (x.kind) {
        case Kind::op:
        case Kind::asm_:
        case Kind::bl:
        case Kind::blr:
            if (next) s.push_back(l + 1);
            break;
        case Kind::bcond:
            if (next) s.push_back(l + 1);
            if (f.inside(x.target)) s.push_back(idx(x.target));
            break;
        case Kind::b:
            if (f.inside(x.target)) s.push_back(idx(x.target));
            break;
        case Kind::br:
            if (ti < tsucc_at.size() && tsucc_at[ti] == l) s = tsucc[ti++];
            if (x.fl & F_ALL) f.all_preds.push_back((uint32_t)bi);
            break;
        default: break;  // (ret, trap: no successor)
        }
        b.s0 = (uint32_t)f.succ_e.size();
        std::vector<uint32_t> sb;
        for (uint32_t t : s) sb.push_back(f.block_of[t]);
        std::sort(sb.begin(), sb.end());
        sb.erase(std::unique(sb.begin(), sb.end()), sb.end());
        for (uint32_t t : sb) f.succ_e.push_back(t), preds[t].push_back((uint32_t)bi);
        b.ns = (uint32_t)sb.size();
    }
    for (size_t bi = 0; bi < f.blocks.size(); bi++) {
        Block &b = f.blocks[bi];
        b.p0 = (uint32_t)f.pred_e.size(), b.np = (uint32_t)preds[bi].size();
        f.pred_e.insert(f.pred_e.end(), preds[bi].begin(), preds[bi].end());
    }
    f.blocks.shrink_to_fit(), f.succ_e.shrink_to_fit();  // (kept for the whole IPA: no growth slack)
    return f;
}

}  // namespace glgen::ir
