// Register-local emission (port of guestlifter/reglocal.py: gen.py --regs lazy|strict, --vlocal, --ipa-masks).
// SPDX-License-Identifier: MIT. guest-lifter's own code, ported from our reglocal.py function by function (each names
// the Python it ports); see reglocal.py for the design (calls, returns, full syncs, lazy vs strict, VLOCAL, IPA masks).
//
// Each instruction's C is lifted in the local form (CWriter::local: x3, sp_, nzcv, LCOND_EQ(nzcv), l_adds64(&nzcv,
// ...); glgen rewrite step 5), so nothing rewrites printed text. Every analysis reads the function's block IR
// (ir/func.hpp, lifter stage S3.1): build_func (ir/cfg.cpp) gives what each instruction reads and writes and the
// blocks, built once per function and shared by the nonabi questions, the IPA masks, the regcall plan and the emit;
// ir/live.cpp holds the per-function passes. Register sets are bit masks in the order of reglocal.MREGS (x0-x30, sp,
// v0-v31: 64 bits), which is also reglocal.order(): every store/load list comes out in bit order.
#include "gen_parts.hpp"
#include "a64/decode.hpp"
#include "ir/func.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <deque>
#include <unordered_set>

using glgen::ir::Func;

namespace glgen {

namespace {

constexpr int SPB = 31;  // sp's bit; v<n> = 32 + n
inline uint64_t XB(int i) { return 1ull << i; }
inline uint64_t VB(int i) { return 1ull << (32 + i); }
uint64_t xrange(int a, int b) {  // x<a>..x<b-1>
    uint64_t m = 0;
    for (int i = a; i < b && i < 31; i++) m |= XB(i);
    return m;
}
uint64_t vrange(int a, int b) {
    uint64_t m = 0;
    for (int i = a; i < b; i++) m |= VB(i);
    return m;
}
const uint64_t ARGS = xrange(0, 9) | vrange(0, 8) | XB(SPB) | XB(29);
const uint64_t CALLER_X = xrange(0, 19) | XB(30);
const uint64_t CALLEE = xrange(19, 29) | vrange(8, 16);
const uint64_t CALL_KILLS = CALLER_X | vrange(0, 8) | vrange(16, 32) | ARGS;
const uint64_t X30 = XB(30);

inline int popc(uint64_t m) { return __builtin_popcountll(m); }

// ------------------------------------------------------------ text of register lists

// a register bit's Cpu-struct slot, and the local that holds it (V: L_.v[n] when VLOCAL)
std::string cref(int b) { return b < 32 ? CWriter::mem().xd(b) : CWriter::mem().vslot(b - 32); }
std::string lref(int b, bool VL) {
    if (b < 32) return CWriter::local().xd(b);
    return VL ? "L_.v[" + std::to_string(b - 32) + "]" : CWriter::local().vslot(b - 32);
}
template <class Fn> void each_bit(uint64_t m, Fn f) {
    while (m) {
        int b = __builtin_ctzll(m);
        f(b);
        m &= m - 1;
    }
}
std::string store(uint64_t rs, bool VL) {
    std::string s;
    each_bit(rs, [&](int b) {
        if (!s.empty()) s += ' ';
        s += cref(b) + " = " + (b >= 32 && !VL ? "(__uint128_t)" : "") + lref(b, VL) + ";";
    });
    return s;
}
std::string load(uint64_t rs, bool VL) {
    std::string s;
    each_bit(rs, [&](int b) {
        if (!s.empty()) s += ' ';
        s += lref(b, VL) + " = " + (b >= 32 && !VL ? "(V16)" : "") + cref(b) + ";";
    });
    return VL ? s + " L_.fpcr = c->fpcr;" : s;
}

// ------------------------------------------------------------ reglocal.asm_batch

std::string asm_batch(const std::vector<const AsmInsn *> &batch) {
    std::vector<std::pair<int, int>> gmap;  // (guest reg, scratch), insertion order
    std::vector<std::pair<int, uint64_t>> consts;
    std::vector<uint32_t> words;
    uint32_t vin = 0, vout = 0;
    std::set<int> gin, gout;
    bool frd = false, fwr = false, mem = false;
    auto gfind = [&](int g) -> int {
        for (auto &p : gmap)
            if (p.first == g) return p.second;
        return -1;
    };
    for (const AsmInsn *a : batch) {
        uint32_t w = a->word;
        uint32_t u, d, io;
        ir::asm_v_du(*a, u, d, io);
        vin |= (u | io) & ~vout;
        vout |= d | io;
        if (a->flags) {
            if ((w & 0x5F200C00) == 0x1E200400 || (w & 0x5F200C00) == 0x1E200C00) frd = frd || !fwr;
            if ((w & 0x5F200C00) != 0x1E200C00) fwr = true;
        }
        mem = mem || ir::asm_is_mem(w);
        std::vector<ir::GDu> du = ir::asm_g_du(*a);
        for (auto &g : du) {
            int s = gfind(g.g);
            if (s < 0) {
                if (gmap.size() + consts.size() >= 9) throw Unsupported("scratch exhausted");
                s = SCRATCH[gmap.size() + consts.size()];
                gmap.push_back({g.g, s});
            }
            if (g.use && !gout.count(g.g)) gin.insert(g.g);
            w = (w & ~(31u << g.pos)) | ((uint32_t)s << g.pos);
        }
        for (auto &g : du)
            if (g.def) gout.insert(g.g);
        if (a->has_const) {
            if (gmap.size() + consts.size() >= 9) throw Unsupported("scratch exhausted");
            int s = SCRATCH[gmap.size() + consts.size()];
            consts.push_back({s, a->const_val});
            w = (w & ~(31u << a->const_pos)) | ((uint32_t)s << a->const_pos);
        }
        words.push_back(w);
    }
    if ((size_t)popc(vin | vout) + gmap.size() + consts.size() + 2 > 28) throw Unsupported("too many operands");
    std::vector<std::string> pre, outs, ins, post;
    auto gl = [](int g) { return CWriter::local().xd(g == GPR_SP ? 31 : g); };
    for (auto &p : gmap) {
        int g = p.first, s = p.second;
        std::string gs = "g" + std::to_string(s);
        pre.push_back("register uint64_t " + gs + " __asm__(\"x" + std::to_string(s) + "\")" + (gin.count(g) ? " = " + gl(g) : "") + ";");
        if (gout.count(g)) {
            outs.push_back(std::string("\"") + (gin.count(g) ? "+" : "=") + "r\"(" + gs + ")");
            post.push_back(gl(g) + " = " + gs + ";");
        } else {
            ins.push_back("\"r\"(" + gs + ")");
        }
    }
    for (auto &c : consts) {
        std::string gs = "g" + std::to_string(c.first);
        pre.push_back("register uint64_t " + gs + " __asm__(\"x" + std::to_string(c.first) + "\") = " + hx(c.second) + ";");
        ins.push_back("\"r\"(" + gs + ")");
    }
    for (int v = 0; v < 32; v++) {
        if (!((vin | vout) >> v & 1)) continue;
        std::string q = "q" + std::to_string(v), vn = "v" + std::to_string(v);
        bool vi = vin >> v & 1, vo = vout >> v & 1;
        pre.push_back("register V16 " + q + " __asm__(\"" + vn + "\")" + (vi ? " = " + vn : "") + ";");
        if (vo) {
            outs.push_back(std::string("\"") + (vi ? "+" : "=") + "w\"(" + q + ")");
            post.push_back(vn + " = " + q + ";");
        } else {
            ins.push_back("\"w\"(" + q + ")");
        }
    }
    std::vector<std::string> lines;
    uint32_t xs = 0;  // (scratch registers x9-x17 as bits)
    for (auto &p : gmap) xs |= 1u << p.second;
    for (auto &c : consts) xs |= 1u << c.first;
    const std::string fr = "x" + std::to_string(asm_flags_reg(xs));
    if (frd || fwr) {
        pre.push_back("register uint64_t fl __asm__(\"" + fr + "\")" + (frd ? " = nzcv;" : ";"));
        if (frd) lines.push_back("msr nzcv, " + fr);
        if (fwr) {
            outs.push_back(std::string("\"") + (frd ? "+" : "=") + "r\"(fl)");
            post.push_back("nzcv = fl;");
        } else {
            ins.push_back("\"r\"(fl)");
        }
    }
    for (uint32_t x : words) lines.push_back(".inst 0x" + hex08(x));
    if (fwr) lines.push_back("mrs " + fr + ", nzcv");
    std::vector<std::string> clob;
    if (frd || fwr) clob.push_back("\"cc\"");
    if (mem) clob.push_back("\"memory\"");
    return "{ " + join(pre, " ") + " __asm__ volatile(\"" + join(lines, "\\n\\t") + "\" : " + join(outs, ", ") + " : " +
           join(ins, ", ") + (clob.empty() ? "" : " : " + join(clob, ", ")) + "); " + join(post, " ") + " }";
}

const char *loop_bar(const std::string &preempt) {
    return preempt == "loop_edge" ? "LOOP_EDGE();" : "__asm__ volatile(\"\" ::: \"memory\");";
}

}  // namespace

// ------------------------------------------------------------ gen.main's nonabi pass, per function

RlAbi rl_abi(const Func &f) {
    RlAbi r;
    r.result_callees = ir::result_temp_calls(f);
    r.exposed = ir::exposed_temps(f);
    r.clobbered = !r.exposed && ir::clobbered_callee(f);  // (gen.main asks clobbered_callee only when not exposed)
    return r;
}

// ------------------------------------------------------------ reglocal.emit

std::vector<std::string> rl_emit(const RlModule &m, const RlOpts &o, const Func &f, const std::vector<uint64_t> &labels_in,
                                 const JTables &tables, bool strict_mode, const std::set<uint64_t> &nonabi, const IpaMap *ipa,
                                 std::vector<uint64_t> &refs_out, RlStats &st) {
    const uint64_t entry = f.entry, end = f.end;
    const size_t n = f.n();
    const bool VL = f.vlocal && f.any_vop;
    if (o.vlocal && m.simd_c) {
        if (VL) st.vlocal++;
        else if (f.any_vop || !f.vlocal) st.vlocal_off++;
        else st.vlocal_none++;
    }
    bool calls_nonabi = f.falls_off && nonabi.count(end);  // (a direct call or jump out of the function, or falling off its end)
    for (size_t i = 0; i < n && !calls_nonabi; i++) {
        const ir::FIns &x = f.ins[i];
        if ((x.kind == Kind::bl || ((x.kind == Kind::b || x.kind == Kind::bcond) && !f.inside(x.target))) && nonabi.count(x.target))
            calls_nonabi = true;
    }
    bool strict = strict_mode || f.full || calls_nonabi;
    (strict ? st.local_strict : st.local_lazy)++;
    uint64_t refs = f.refs;
    uint64_t xs = refs & 0xFFFFFFFFull, vs = refs & ~0xFFFFFFFFull;
    uint64_t lazy_cs = strict ? 0 : CALLEE;
    uint64_t call_set = ARGS | (strict ? CALLEE : 0);
    std::vector<ir::DirtySite> sites;  // (in instruction order)
    if (ipa) {
        for (size_t i = 0; i < n; i++) {
            if (f.ins[i].kind != Kind::bl) continue;
            uint64_t t = f.ins[i].target;
            auto it = ipa->find(t);
            if (it != ipa->end() && !nonabi.count(t) && m.text.in_text(t)) {
                const Mask3 &mk = it->second;
                sites.push_back({(uint32_t)i, mk.r | (mk.w & ~mk.mw), mk.w | X30, call_set});
            }
        }
    }
    auto site_at = [&](size_t i) -> const ir::DirtySite * {
        auto it = std::lower_bound(sites.begin(), sites.end(), (uint32_t)i, [](const ir::DirtySite &s, uint32_t k) { return s.i < k; });
        return it != sites.end() && it->i == i ? &*it : nullptr;
    };
    auto din = ir::dirty_in(f, CALL_KILLS | (strict ? CALLEE : 0), sites);
    // (L2e) the entry check (profiler + core-gate preemption) only where it can matter: a function that calls, leaves
    // by a jump (tail call, indirect jump, falling off its end) or loops. A leaf returns soon, and its caller checked.
    // A loop around a call to such a leaf checks at its back edge instead (LOOP_EDGE). --fnprof: every function.
    // --preempt lean (research/lifted-overhead-20261202.md): no entry check in a function that calls, unless it also leaves
    // without returning (tail jump, indirect jump, jump table, falling off its end: a cycle through tail calls has no back
    // edge). A call returns, and the back edges of a function that calls carry LOOP_EDGE (L2e), so its loops still check;
    // call-free loops keep the entry check (their back edges stay plain barriers). A non-looping call chain (recursion)
    // reaches its next check within its depth. entry / loop_edge: unchanged.
    bool has_call = false, jump_out = !tables.empty() || f.falls_off, back_edge = false;
    for (size_t i = 0; i < n; i++) {
        const ir::FIns &x = f.ins[i];
        const bool jmp = x.kind == Kind::b || x.kind == Kind::bcond;
        if (x.kind == Kind::bl || x.kind == Kind::blr) has_call = true;
        else if (jmp && !f.inside(x.target)) jump_out = true;
        else if (jmp && x.target <= f.pc((uint32_t)i)) back_edge = true;
        else if (x.kind == Kind::br) jump_out = true;
    }
    bool needs_gate = o.fnprof || jump_out;
    if (!needs_gate) needs_gate = o.preempt == "lean" ? back_edge && !has_call : has_call || back_edge;
    if (!needs_gate && (has_call || back_edge)) st.entry_edge++;
    else if (!needs_gate) st.leaf_noentry++;
    std::vector<std::string> out = {"void " + fname(entry) + "(Cpu *c) {"};
    if (needs_gate) out.push_back("    FN_ENTER_L(" + hx(entry) + ");");
    if (xs) {
        std::string s = "    uint64_t ";
        bool first = true;
        each_bit(xs, [&](int b) {
            s += (first ? "" : ", ") + lref(b, VL) + " = " + ((lazy_cs >> b & 1) ? "0" : cref(b));
            first = false;
        });
        out.push_back(s + ";");
    }
    out.push_back("    uint64_t nzcv = c->nzcv; (void)nzcv;");
    if (VL) {
        std::string s = "    Cpu L_; L_.fpcr = c->fpcr;";
        each_bit(vs, [&](int b) { s += " L_.v[" + std::to_string(b - 32) + "] = " + ((lazy_cs >> b & 1) ? "0" : cref(b)) + ";"; });
        out.push_back(s);
    } else if (vs) {
        std::string s = "    V16 ";
        bool first = true;
        each_bit(vs, [&](int b) {
            s += (first ? "" : ", ") + lref(b, false) + " = " + ((lazy_cs >> b & 1) ? std::string("{0}") : "(V16)" + cref(b));
            first = false;
        });
        out.push_back(s + ";");
    }
    uint64_t reload_call = (CALLER_X | vrange(0, 4)) & refs;
    uint64_t ret_set = xrange(0, o.ret_x) | vrange(0, 4) | XB(SPB) | XB(29) | (strict ? CALLEE : 0);
    uint64_t defer = 0;
    for (auto &s : sites) {  // (argument registers a masked call left dirty: a return stores them)
        uint64_t d = din[s.i].first ? din[s.i].second : f.alldefs;
        defer |= (d & s.stores) & ~s.touch & ~s.written;
    }
    defer &= ~ret_set;
    uint64_t tail_set = call_set | X30;
    std::vector<uint64_t> refs_v;
    auto full_store = [&](uint64_t d) { return store(d, VL) + " c->nzcv = nzcv;"; };
    auto full_load = [&]() { return load(refs, VL) + " nzcv = c->nzcv;"; };
    const char *bar = loop_bar(has_call && !o.fnprof ? std::string("loop_edge") : o.preempt);
    auto jump = [&](uint64_t t, uint64_t d, bool has_at, uint64_t at) -> std::string {
        if (entry <= t && t < end)
            return has_at && t <= at ? std::string("{ ") + bar + " goto L_" + hexs(t) + "; }" : "goto L_" + hexs(t) + ";";
        if (!m.text.in_text(t))
            return store(d & tail_set, VL) + " c->pc = " + hx(t) + "; __attribute__((musttail)) return rt_dispatch(c);";
        refs_v.push_back(t);
        if (nonabi.count(t)) return full_store(d) + " __attribute__((musttail)) return " + fname(t) + "(c);";
        return store(d & tail_set, VL) + " __attribute__((musttail)) return " + fname(t) + "(c);";
    };
    // (CONTRACTS r20) after a call to setjmp: the site record and a host setjmp in this frame (rt_sj_begin), and a volatile
    // snapshot of the register locals the guest's setjmp keeps (x19-x29, sp, v8-v15), taken back when the guest's longjmp
    // comes back here (rt_sj_catch); x0 (the longjmp value) and the rest come from the Cpu struct after the call as usual.
    // The snapshot arrays are function-scope (sj_decl, put after the header): a block-scope array's lifetime ends with its
    // block, and clang may give its stack slot to later code before the longjmp comes back (stack colouring).
    std::vector<std::string> sj_decl;
    auto sj_site = [&](uint64_t a) -> std::string {
        const std::string k = std::to_string(sj_decl.size());
        uint64_t snap = refs & (xrange(19, 29) | XB(29) | XB(SPB) | vrange(8, 16));
        std::string sx, sv, rs;
        int nx = 0, nv = 0;
        each_bit(snap, [&](int b) {
            if (b < 32) {
                sx += " sj_x" + k + "_[" + std::to_string(nx) + "] = " + lref(b, VL) + ";";
                rs += " " + lref(b, VL) + " = sj_x" + k + "_[" + std::to_string(nx++) + "];";
            } else {
                sv += " sj_v" + k + "_[" + std::to_string(nv) + "] = " + std::string(VL ? "" : "(__uint128_t)") + lref(b, VL) + ";";
                rs += " " + lref(b, VL) + " = " + (VL ? "" : "(V16)") + "sj_v" + k + "_[" + std::to_string(nv++) + "];";
            }
        });
        st.sj_sites++;
        sj_decl.push_back("    volatile uint64_t sj_x" + k + "_[" + std::to_string(nx ? nx : 1) + "]; volatile __uint128_t sj_v" + k + "_[" +
                          std::to_string(nv ? nv : 1) + "]; (void)sj_x" + k + "_; (void)sj_v" + k + "_;");
        return "{" + sx + sv + " if (GL_SJ_SET(rt_sj_begin(c, " + hx(a + 4) + ", " + ((refs >> SPB & 1) ? lref(SPB, VL) : std::string("c->sp")) +
               ", __builtin_frame_address(0)))) {" + rs + " } } ";
    };
    bool all_labels = !tables.empty();
    std::vector<uint64_t> every;
    const std::vector<uint64_t> *labels = &labels_in;
    if (all_labels) {
        for (uint64_t a = entry; a < end; a += 4) every.push_back(a);
        labels = &every;
    }
    std::deque<AsmInsn> bown;  // (the batch's instructions; a deque keeps their addresses)
    std::vector<const AsmInsn *> batch;
    std::string batch_txt;  // (asm_batch(batch) of the batch as it stands: always valid)
    auto flush = [&]() {
        if (!batch.empty()) {
            out.push_back("    " + batch_txt);
            batch.clear(), bown.clear();
        }
    };
    int last = -1;
    auto dead_after = [](int k) {
        return k == (int)Kind::b || k == (int)Kind::br || k == (int)Kind::ret || k == (int)Kind::trap;
    };
    for (const ir::Block &bk : f.blocks)
        for (uint32_t i = bk.first; i <= bk.last(); i++) {
            const uint64_t a = bk.pc + 4 * (uint64_t)(i - bk.first);
            const ir::FIns &x = f.ins[i];
            uint64_t d = din[i].first ? din[i].second : f.alldefs;  // (not reached from the entry: any state)
            bool at_label = std::binary_search(labels->begin(), labels->end(), a);
            // L2a dead tails: an instruction with no label after a b / br / ret / trap (nothing can fall into it, every
            // jump target has a label, and all_labels functions keep every instruction) that the entry flow does not
            // reach is not emitted: no spill list, no rt_udf line. Reachable traps keep their spill (the crash report
            // prints the guest registers: rt_fatal_trace).
            if (!at_label && !all_labels && !din[i].first && dead_after(last)) {
                st.dead_insns++;
                continue;
            }
            if (at_label) {
                flush();
                out.push_back("L_" + hexs(a) + ":;");
            }
            const Kind k = x.kind;
            const Insn in = m.lift(a);  // (the instruction's text: the IR holds none)
            if (k == Kind::asm_) {
                bown.push_back(in.asm_), batch.push_back(&bown.back());
                bool ok = false;
                if (batch.size() <= 24) {
                    try {
                        batch_txt = asm_batch(batch);
                        ok = true;
                    } catch (const Unsupported &) {
                    }
                }
                if (!ok) {
                    batch.pop_back(), bown.pop_back();
                    flush();
                    bown.push_back(in.asm_), batch.push_back(&bown.back());
                    try {
                        batch_txt = asm_batch(batch);
                    } catch (const Unsupported &e) {
                        throw GenError(std::string("lifter.Unsupported: ") + e.what() + " (reglocal.emit at " + hx(a) + ")");
                    }
                }
                last = (int)k;
                continue;
            }
            flush();
            const std::string &c = k == Kind::bcond ? in.cond : (k == Kind::blr || k == Kind::br) ? in.target_expr : in.code;
            if (k == Kind::op) {
                if (x.fl & ir::F_SVC) out.push_back("    " + full_store(d) + " " + c + " " + full_load());
                else if (VL && (x.fl & ir::F_VOP)) out.push_back("    { Cpu *const c = &L_; " + c + " }");
                else if (VL && (x.fl & ir::F_FPCRW)) out.push_back("    " + c + " L_.fpcr = c->fpcr;");
                else out.push_back("    " + c);
            } else if (k == Kind::trap) {
                out.push_back("    " + full_store(d) + " " + c);
            } else if (k == Kind::b) {
                out.push_back("    " + jump(x.target, d, true, a));
            } else if (k == Kind::bcond) {
                out.push_back("    if (" + c + ") { " + jump(x.target, d, true, a) + " }");
            } else if (k == Kind::bl) {
                uint64_t t = x.target;
                if (m.text.in_text(t)) {
                    refs_v.push_back(t);
                    const ir::DirtySite *si = site_at(i);
                    const std::string sj = is_setjmp_fn(t) ? sj_site(a) : std::string();
                    if (nonabi.count(t)) {
                        out.push_back("    " + full_store(d) + " c->x[30] = " + hx(a + 4) + "; " + fname(t) + "(c); " + sj + full_load());
                    } else if (si) {
                        uint64_t stv = d & call_set & si->touch;
                        uint64_t rl = reload_call & si->written;
                        st.ipa_store_cut += popc(d & call_set) - popc(stv);
                        st.ipa_reload_cut += popc(reload_call) - popc(rl);
                        out.push_back("    " + store(stv, VL) + " c->x[30] = " + hx(a + 4) + "; " + fname(t) + "(c); " + sj + load(rl, VL));
                    } else {
                        out.push_back("    " + store(d & call_set, VL) + " c->x[30] = " + hx(a + 4) + "; " + fname(t) + "(c); " +
                                      sj + load(reload_call, VL));
                    }
                } else {
                    out.push_back("    " + store(d & call_set, VL) + " c->x[30] = " + hx(a + 4) + "; c->pc = " + hx(t) +
                                  "; rt_dispatch(c); " + load(reload_call, VL));
                }
            } else if (k == Kind::blr) {
                out.push_back("    " + store(d & call_set, VL) + " c->pc = " + c + "; c->x[30] = " + hx(a + 4) + "; GL_IC_CALL(c); " +
                              load(reload_call, VL));
            } else if (k == Kind::br) {
                auto jt = tables.find(a);
                if (jt != tables.end() && jt->second.all) {
                    out.push_back("    c->pc = " + c + "; goto L_dispatch;");
                } else if (jt != tables.end() && jt->second) {
                    std::string cases;
                    for (size_t j = 0; j < jt->second.targets.size(); j++) {
                        uint64_t t = jt->second.targets[j];
                        cases += (j ? " case " : "case ") + hx(t) + ": goto L_" + hexs(t) + ";";
                    }
                    out.push_back("    switch (" + c + ") { " + cases + " default: break; }");
                    out.push_back("    c->pc = " + c + "; goto L_dispatch;");
                } else {
                    out.push_back("    " + store(d & tail_set, VL) + " c->pc = " + c + "; GL_IC_TAIL(c)");
                }
            } else if (k == Kind::ret) {
                if (defer) st.ipa_ret_add += popc(d & defer);
                out.push_back("    " + store(d & (ret_set | defer), VL) + " return;");
            }
            last = (int)k;
        }
    flush();
    if (!(last == (int)Kind::b || last == (int)Kind::br || last == (int)Kind::ret || last == (int)Kind::trap)) {
        uint64_t d = (din[n - 1].first ? din[n - 1].second : f.alldefs) | f.ins[n - 1].def;
        out.push_back(end < m.text.hi ? "    " + jump(end, d, false, 0) : "    rt_udf(c, " + hx(end) + ");");
    }
    if (!sj_decl.empty()) out.insert(out.begin() + 1, sj_decl.begin(), sj_decl.end());  // (CONTRACTS r20: function scope)
    if (all_labels) {
        out.push_back("L_dispatch:");
        std::string cases;
        for (uint64_t t = entry; t < end; t += 4) cases += (t != entry ? " case " : "case ") + hx(t) + ": goto L_" + hexs(t) + ";";
        out.push_back("    switch (c->pc) { " + cases + " default: break; }");
        out.push_back("    " + full_store(f.alldefs) + " __attribute__((musttail)) return rt_dispatch(c);");
    }
    out.push_back("}");
    if (o.fp_any && VL) {  // (fp_exact, simd.h FPCR_RX) the function-local FPCR carries the function's mode, decided here:
        // a relaxed function sets the pseudo bit at every load (entry, after calls), so its FPRX tests fold to 1 and
        // only the plain host op is emitted; an exact one masks it off, so they fold to 0 (main's code). The reload
        // after a guest MSR FPCR also warns once if the guest turns FZ or RMode on (relaxed functions ignore them).
        const bool rx = o.fp_relaxed != (o.fp_flip.count(entry) != 0);
        (rx ? st.fp_relaxed : st.fp_exact)++;
        static const std::string from = "L_.fpcr = c->fpcr;";
        const std::string to = rx ? "L_.fpcr = c->fpcr | FPCR_RX;" : "L_.fpcr = c->fpcr & FPCR_GUEST;";
        const std::string to_msr = rx ? "L_.fpcr = GL_FPCR_RX_MSR(c->fpcr);" : to;
        for (auto &l : out) {
            const std::string &t = l.find("c->fpcr = ") != std::string::npos ? to_msr : to;  // (the MSR FPCR line)
            for (size_t p = l.find(from); p != std::string::npos; p = l.find(from, p + t.size())) l.replace(p, from.size(), t);
        }
        // (owner 11-28) contraction: a relaxed module is compiled with fp contract(fast) (gen.cpp, after the includes, so the
        // header helpers keep the default); a function on fp_exact_list there turns it off for its own body.
        if (!rx && o.fp_relaxed) {
            out[0] = "GL_FP_EXACT_FN " + out[0];
            out.insert(out.begin() + 1, "#ifdef __clang__\n#pragma clang fp contract(off)\n#endif");
        }
    }
    refs_out.insert(refs_out.end(), refs_v.begin(), refs_v.end());
    return out;
}

// ------------------------------------------------------------ IPA masks (reglocal.ipa_masks)

uint64_t mbits_names(std::span<const std::string> names) {  // reglocal.mbits of register names
    uint64_t b = 0;
    for (auto &r : names) {
        int bit = -1;
        if (r == "sp") bit = SPB;
        else if (r.size() >= 2 && (r[0] == 'x' || r[0] == 'v') && (r.size() == 2 || r[1] != '0') &&
                 std::all_of(r.begin() + 1, r.end(), [](char c) { return c >= '0' && c <= '9'; }) && r.size() <= 3) {
            int k = atoi(r.c_str() + 1);
            if (r[0] == 'x' && k <= 30) bit = k;
            if (r[0] == 'v' && k <= 31) bit = 32 + k;
        }
        b |= bit < 0 ? MALL : 1ull << bit;  // (a name outside the mask set: everything)
    }
    return b;
}

std::string mtext(uint64_t b) {
    if (b == MALL) return "*";
    std::vector<std::string> out;
    auto run = [&](const char *pre, int base, int cnt) {
        int i = 0;
        while (i < cnt) {
            if (b >> (base + i) & 1) {
                int j = i;
                while (j + 1 < cnt && (b >> (base + j + 1) & 1)) j++;
                out.push_back(i == j ? pre + std::to_string(i) : pre + std::to_string(i) + "-" + pre + std::to_string(j));
                i = j + 1;
            } else {
                i++;
            }
        }
    };
    run("x", 0, 31);
    if (b >> SPB & 1) out.push_back("sp");
    run("v", 32, 32);
    return out.empty() ? "-" : join(out, ",");
}


namespace {

using ir::Node;
using ir::Term;

// _node_live: what a call or exit node makes of the live-out, given the callees' masks (get: the mask of a local callee)
template <class Get> uint64_t node_live(const Node &nd, uint64_t out, Get R, Get MW) {
    if (nd.k == 'u') return MALL;
    if (nd.k == 'x' || !nd.k) return out;
    if (nd.k == 'c') return ((out & ~MW(nd.t)) | R(nd.t)) & ~X30;
    return out | R(nd.t);
}

// One local function as the IPA solves it: its block IR and the call / exit node of each block (the local set fixed)
struct IpaFn {
    const Func *f;
    std::vector<Term> T;
    std::vector<uint32_t> callees;  // (indices into the local list: every 'c' / 't' node's target, sorted, unique)
};

// the (R, W) pass: the may-read and may-write masks of a function from its callees' current masks
template <class Get> std::pair<uint64_t, uint64_t> ipa_solve(const IpaFn &s, Get R, Get W, Get MW, std::vector<uint64_t> &in) {
    const Func &f = *s.f;
    uint64_t w = f.ipa_wbase;
    for (const Term &t : s.T) {
        for (const Node *nd : {&t.n1, &t.n2}) {
            if (nd->k == 'u') w = MALL;
            else if (nd->k == 'c' || nd->k == 't') w |= W(nd->t);
        }
        if (w == MALL) break;
    }
    if (!f.n()) return {0, w};
    ir::live_blocks(f, in, [&](size_t b, uint64_t out) {
        const Term &t = s.T[b];
        if (!t.n1.k) return out;
        return t.n2.k ? node_live(t.n1, node_live(t.n2, out, R, MW), R, MW) : node_live(t.n1, out, R, MW);
    });
    return {in[0], w};
}

// the must-write pass: x0..x(ret_x - 1) surely written x0..x(ret_x - 1) at every exit, forward (meet = AND)
template <class Get> uint64_t ipa_solve_mw(const IpaFn &s, Get MW) {
    const Func &f = *s.f;
    const size_t nb = f.blocks.size();
    if (!nb) return 0;
    std::vector<std::pair<bool, uint64_t>> mi(nb, {false, 0});
    mi[0] = {true, 0};
    std::vector<uint32_t> work = {0};
    bool have_acc = false;
    uint64_t acc = 0;
    while (!work.empty()) {
        const uint32_t b = work.back();
        work.pop_back();
        const ir::Block &bk = f.blocks[b];
        const Term &t = s.T[b];
        uint64_t v = mi[b].second | bk.mdef;
        for (const Node *nd : {&t.n1, &t.n2})
            if (nd->k == 'c') v |= MW(nd->t);
        for (const Node *e : {&t.e1, &t.e2}) {
            if (!e->k) continue;
            uint64_t ev = e->k == 't' ? v | MW(e->t) : v;
            acc = have_acc ? acc & ev : ev;
            have_acc = true;
        }
        auto visit = [&](uint32_t q) {
            uint64_t nw = mi[q].first ? mi[q].second & v : v;
            if (!mi[q].first || nw != mi[q].second) mi[q] = {true, nw}, work.push_back(q);
        };
        if (f.ins[bk.last()].fl & ir::F_ALL)
            for (uint32_t q = 0; q < nb; q++) visit(q);
        for (uint32_t q : f.succ(bk)) visit(q);
    }
    return have_acc ? acc : 0;
}

}  // namespace

IpaMap ipa_masks(const RlModule &m, const RlOpts &o, std::span<const uint64_t> local_in,
                 const std::function<const Func &(uint64_t)> &func_of, uint64_t drop, long &steps) {
    std::vector<uint64_t> local(local_in.begin(), local_in.end());
    std::sort(local.begin(), local.end());
    local.erase(std::unique(local.begin(), local.end()), local.end());
    const size_t N = local.size();
    std::unordered_map<uint64_t, uint32_t> idx;
    idx.reserve(N);
    for (size_t k = 0; k < N; k++) idx[local[k]] = (uint32_t)k;
    auto is_local = [&](uint64_t t) { return idx.count(t) != 0; };
    std::vector<IpaFn> S(N);
    std::vector<std::vector<uint32_t>> callers(N);
    for (size_t k = 0; k < N; k++) {
        IpaFn &s = S[k];
        s.f = &func_of(local[k]);
        s.T = ir::terms(*s.f, is_local, m.text.hi);
        for (const Term &t : s.T)
            for (const Node *nd : {&t.n1, &t.n2})
                if (nd->k == 'c' || nd->k == 't') s.callees.push_back(idx.at(nd->t));
        std::sort(s.callees.begin(), s.callees.end());
        s.callees.erase(std::unique(s.callees.begin(), s.callees.end()), s.callees.end());
        for (uint32_t t : s.callees) callers[t].push_back((uint32_t)k);  // (k rises: each list stays sorted)
    }
    steps = 0;
    std::vector<uint64_t> MW(N, 0), R(N, 0), W(N, 0);
    auto get = [&](const std::vector<uint64_t> &M) {
        const std::vector<uint64_t> *p = &M;
        return [p, &idx](uint64_t t) { return (*p)[idx.at(t)]; };
    };
    auto requeue = [&](uint32_t a, std::vector<uint32_t> &work, std::vector<uint8_t> &queued) {
        auto &cs = callers[a];
        for (auto it = cs.rbegin(); it != cs.rend(); ++it)
            if (!queued[*it]) queued[*it] = 1, work.push_back(*it);
    };
    {
        std::vector<uint32_t> work;
        for (size_t k = N; k-- > 0;) work.push_back((uint32_t)k);
        std::vector<uint8_t> queued(N, 1);
        while (!work.empty()) {
            uint32_t a = work.back();
            work.pop_back();
            queued[a] = 0;
            steps++;
            uint64_t mw = ipa_solve_mw(S[a], get(MW));
            if (mw != MW[a]) {
                MW[a] = mw;
                requeue(a, work, queued);
            }
        }
    }
    {
        std::vector<uint8_t> have_r(N, 0);
        std::vector<uint32_t> work;
        for (size_t k = N; k-- > 0;) work.push_back((uint32_t)k);
        std::vector<uint8_t> queued(N, 1);
        std::vector<uint64_t> in;
        while (!work.empty()) {
            uint32_t a = work.back();
            work.pop_back();
            queued[a] = 0;
            steps++;
            auto rw = ipa_solve(S[a], get(R), get(W), get(MW), in);
            if (!have_r[a] || rw.first != R[a] || rw.second != W[a]) {
                have_r[a] = 1;
                R[a] = rw.first, W[a] = rw.second;
                requeue(a, work, queued);
            }
        }
    }
    (void)o;
    IpaMap out;
    out.reserve(N);
    for (size_t k = 0; k < N; k++) out[local[k]] = {R[k] & ~drop, W[k] & ~drop, MW[k]};
    return out;
}

// ------------------------------------------------------------ regcall stage A: the plan (analysis only)
// research/lift-regcall-20261202.md section 10 (the S0 census was the first form of these passes). Nothing here
// changes emitted code: the plan goes to stderr and to --decisions; stage B emits from it. Masks are over the
// MREGS bits (x0-x30, sp, v0-v31).
//   eligibility: a local function (not HLE, not nonabi, no jump table, not patched) whose exits are ret, a direct
//     tail to another eligible function, or a trap. Demotion reasons: indirect_br, tail_out_of_text,
//     tail_nonlocal_target, tail_to_demoted (least fixpoint), skip / not_only (--regcall-skip / --regcall-only),
//     no_mask (the IPA pass did not cover it: --limit). T2 (S0 10.1c): the same rule with an indirect br allowed;
//     counted only.
//   arguments: exact = the IPA may-read mask R (an unknown callee reads everything); trust = R_P, the least
//     fixpoint where an unknown callee (blr, svc, indirect br, non-local call) reads nothing the function did not
//     give it and writes the caller-saved set. --regcall-exact functions keep exact masks (the port opt-out list,
//     owner 12-02): their R_P is pinned to R, and their own unknown callees read everything in the RD pass.
//   results: RD = x2-x7 live right after a call into the function, least fixpoint through returns and direct tails,
//     intersected with what the callee may write (x0/x1 are always returned). WIDE_IND = the union over blr sites.
namespace {
const uint64_t RC_X2_7 = xrange(2, 8);
const uint64_t RC_XARGS = xrange(0, 9) | XB(29);
const uint64_t RC_CALLERW = xrange(0, 19) | X30 | vrange(0, 8) | vrange(16, 32);
// host parameter budgets after c and sp (S0 10.2): arm64 x29, x0-x4; x86-64 x29, x0-x2
const uint64_t RC_BUDGET_A64 = xrange(0, 5) | XB(29);
const uint64_t RC_BUDGET_X86 = xrange(0, 3) | XB(29);
int rc_hibit(uint64_t v) { return v ? 63 - __builtin_clzll(v) : -1; }
double rc_share(double a, double b) { return b > 0 ? 100.0 * a / b : 0.0; }
// One local function as the plan reads it: its block IR, the call / exit node of each block, and its raw call and exit
// sites (targets as written; the block whose last instruction it is)
struct RcFn {
    const Func *f = nullptr;
    std::vector<Term> T;
    std::vector<std::pair<uint32_t, uint64_t>> bl_sites, tail_sites;  // (block, target): bl; b / b.cond out + fall-off
    std::vector<uint32_t> blr_sites;
    bool indbr = false;  // an indirect br
};
RcFn rc_fn(const Func &f, const std::unordered_set<uint64_t> &lset, uint64_t text_hi) {
    RcFn s;
    s.f = &f;
    s.T = ir::terms(f, [&](uint64_t t) { return lset.count(t) != 0; }, text_hi);
    for (uint32_t b = 0; b < f.blocks.size(); b++) {
        const ir::FIns &x = f.ins[f.blocks[b].last()];
        if (x.kind == Kind::bl) s.bl_sites.push_back({b, x.target});
        else if (x.kind == Kind::blr) s.blr_sites.push_back(b);
        else if ((x.kind == Kind::b || x.kind == Kind::bcond) && !f.inside(x.target)) s.tail_sites.push_back({b, x.target});
        else if (x.kind == Kind::br) s.indbr = true;
    }
    if (f.falls_off) s.tail_sites.push_back({(uint32_t)f.blocks.size() - 1, f.end});
    return s;
}
}  // namespace

RegcallPlan regcall_plan(const RlModule &m, const RlOpts &o, const std::vector<RegcallIn> &fns, const IpaMap &ipa,
                         const RegcallCfg &cfg, const std::string &name) {
    auto t0 = std::chrono::steady_clock::now();
    RegcallPlan P;
    std::unordered_set<uint64_t> entryset, lset;
    std::vector<size_t> loc;
    long n_hle = 0, n_nonabi = 0, n_jt = 0, n_patched = 0;
    for (size_t i = 0; i < fns.size(); i++) {
        const RegcallIn &f = fns[i];
        entryset.insert(f.entry);
        if (f.hle) n_hle++, P.cls[f.entry] = 'h';
        else if (f.nonabi) n_nonabi++, P.cls[f.entry] = 'n';
        else if (f.jt) n_jt++, P.cls[f.entry] = 'j';
        else if (f.patched) n_patched++, P.cls[f.entry] = 'p';
        else loc.push_back(i), lset.insert(f.entry);
    }
    const size_t N = loc.size();
    std::unordered_map<uint64_t, size_t> idx;
    std::vector<RcFn> S;
    S.reserve(N);
    std::vector<uint64_t> ent(N), Rx(N, MALL), Wx(N, MALL), MWx(N, 0), wt(N, 0), insns(N);
    std::vector<uint8_t> have(N, 0), forced(N, 0);
    for (size_t k = 0; k < N; k++) {
        const RegcallIn &f = fns[loc[k]];
        ent[k] = f.entry, insns[k] = (f.end - f.entry) / 4;
        idx[f.entry] = k;
        S.push_back(rc_fn(*f.func, lset, m.text.hi));
        auto it = ipa.find(f.entry);
        if (it != ipa.end()) Rx[k] = it->second.r, Wx[k] = it->second.w, MWx[k] = it->second.mw, have[k] = 1;
        auto w = cfg.weights.find(f.entry);
        if (w != cfg.weights.end()) wt[k] = w->second;
        forced[k] = cfg.exact.count(f.entry) != 0;
    }
    auto at = [&](uint64_t t) -> long {
        auto it = idx.find(t);
        return it == idx.end() ? -1 : (long)it->second;
    };
    // ---- eligibility (tail rule), strict and T2
    auto eligibility = [&](bool t2, std::vector<const char *> &why) {
        why.assign(N, nullptr);
        for (size_t k = 0; k < N; k++) {
            if (cfg.skip.count(ent[k])) why[k] = "skip";
            else if (cfg.only_set && !cfg.only.count(ent[k])) why[k] = "not_only";
            else if (!have[k]) why[k] = "no_mask";
            else if (S[k].indbr && !t2) why[k] = "indirect_br";
            else
                for (auto &ts : S[k].tail_sites)
                    if (!lset.count(ts.second)) {
                        why[k] = entryset.count(ts.second) ? "tail_nonlocal_target" : "tail_out_of_text";
                        break;
                    }
        }
        for (bool ch = true; ch;) {
            ch = false;
            for (size_t k = 0; k < N; k++) {
                if (why[k]) continue;
                for (auto &ts : S[k].tail_sites)
                    if (why[(size_t)at(ts.second)]) {
                        why[k] = "tail_to_demoted", ch = true;
                        break;
                    }
            }
        }
    };
    std::vector<const char *> why, why_t2;
    eligibility(false, why);
    eligibility(true, why_t2);
    // ---- trust masks R_P / W_P (Kleene iteration over all local functions)
    std::vector<uint64_t> RP(N, 0), WP(N, 0);
    for (size_t k = 0; k < N; k++)
        if (forced[k]) RP[k] = Rx[k], WP[k] = Wx[k];
    {
        auto nodeP = [&](const Node &nd, uint64_t out) -> uint64_t {
            if (nd.k == 'u' || nd.k == 'x') return out;
            long j = at(nd.t);
            uint64_t r = j < 0 ? 0 : RP[(size_t)j];
            uint64_t mw = j < 0 ? 0 : MWx[(size_t)j];
            if (nd.k == 'c') return ((out & ~mw) | r) & ~X30;
            return out | r;
        };
        std::vector<uint64_t> live;
        for (bool ch = true; ch;) {
            ch = false;
            for (size_t k = 0; k < N; k++) {
                if (forced[k]) continue;
                const RcFn &s = S[k];
                if (!s.f->n()) continue;
                ir::live_blocks(*s.f, live, [&](size_t b, uint64_t out) {
                    const Term &t = s.T[b];
                    if (!t.n1.k) return out;
                    return t.n2.k ? nodeP(t.n1, nodeP(t.n2, out)) : nodeP(t.n1, out);
                });
                if (live[0] != RP[k]) RP[k] = live[0], ch = true;
                uint64_t w = s.f->ipa_wbase;
                for (const Term &t : s.T)
                    for (const Node *nd : {&t.n1, &t.n2}) {
                        if (nd->k == 'u') w |= RC_CALLERW;
                        else if (nd->k == 'c' || nd->k == 't') {
                            long j = at(nd->t);
                            if (j >= 0) w |= WP[(size_t)j];
                        }
                    }
                if (w != WP[k]) WP[k] = w, ch = true;
            }
        }
    }
    // ---- RD: 4 variants (0 exact, 1 trust, 2 exact & W(callee), 3 trust & W(callee)); the plan keeps 2 and 3
    std::vector<uint64_t> RDv[4];
    uint64_t wide[4] = {0, 0, 0, 0};
    long blr_dem[4] = {0, 0, 0, 0}, blr_tot = 0;
    int passes[4] = {0, 0, 0, 0};
    for (int variant = 0; variant < 4; variant++) {
        const bool trust = variant & 1, wint = variant & 2;
        std::vector<uint64_t> &RD = RDv[variant];
        RD.assign(N, 0);
        auto rof = [&](uint64_t t) -> uint64_t {
            long j = at(t);
            return j < 0 ? 0 : trust ? RP[(size_t)j] : Rx[(size_t)j];
        };
        auto mwof = [&](uint64_t t) -> uint64_t {
            long j = at(t);
            return j < 0 ? 0 : MWx[(size_t)j];
        };
        auto wof = [&](uint64_t t) -> uint64_t {
            long j = at(t);
            return j < 0 ? MALL : trust ? WP[(size_t)j] : Wx[(size_t)j];
        };
        std::vector<uint64_t> after, live;
        for (bool changed = true; changed;) {
            changed = false;
            passes[variant]++;
            wide[variant] = 0, blr_dem[variant] = 0, blr_tot = 0;
            for (size_t k = 0; k < N; k++) {
                if (why[k]) continue;
                const RcFn &s = S[k];
                if (!s.f->n()) continue;
                const bool tr = trust && !forced[k];
                auto node_live = [&](const Node &nd, uint64_t out) -> uint64_t {
                    if (nd.k == 'u') return tr ? out : MALL;
                    if (nd.k == 'x') return out;
                    if (nd.k == 'c') return ((out & ~mwof(nd.t)) | rof(nd.t)) & ~X30;
                    return out | rof(nd.t);
                };
                uint64_t seed = RD[k] & RC_X2_7;
                after.assign(s.f->blocks.size(), 0);
                ir::live_blocks(*s.f, live, [&](size_t b, uint64_t out) {  // (after: the block's live-out, seeded at exits)
                    const Term &t = s.T[b];
                    if (t.e1.k) out |= seed;
                    after[b] = out;
                    if (!t.n1.k) return out;
                    return t.n2.k ? node_live(t.n1, node_live(t.n2, out)) : node_live(t.n1, out);
                });
                for (auto &bs : s.bl_sites) {
                    long j = at(bs.second);
                    if (j < 0 || why[(size_t)j]) continue;
                    uint64_t d = after[(size_t)bs.first] & RC_X2_7;
                    if (wint) d &= wof(bs.second);
                    if (d & ~RD[(size_t)j]) RD[(size_t)j] |= d, changed = true;
                }
                for (auto &ts : s.tail_sites) {
                    long j = at(ts.second);
                    if (j < 0 || why[(size_t)j]) continue;
                    if (seed & ~RD[(size_t)j]) RD[(size_t)j] |= seed, changed = true;
                }
                for (int bi : s.blr_sites) {
                    blr_tot++;
                    uint64_t d = after[(size_t)bi] & RC_X2_7;
                    wide[variant] |= d;
                    if (d) blr_dem[variant]++;
                }
            }
        }
    }
    // ---- the plan
    const int use = cfg.trust ? 3 : 2;
    P.wide_ind = wide[use];
    long n_v2 = 0, n_t2 = 0, n_forced = 0;
    uint64_t w_all = 0, w_v2 = 0, w_t2 = 0, insn_all = 0, insn_v2 = 0;
    for (auto &kv : cfg.weights)
        if (entryset.count(kv.first)) w_all += kv.second;
    std::map<std::string, std::pair<long, uint64_t>> dem;  // reason -> (functions, weight)
    for (size_t k = 0; k < N; k++) {
        RegcallFn r;
        r.state = why[k] ? why[k] : "v2";
        r.r_exact = Rx[k], r.r_trust = RP[k], r.w_exact = Wx[k], r.w_trust = WP[k];
        r.rd_exact = RDv[2][k], r.rd_trust = RDv[3][k];
        r.forced_exact = forced[k];
        const bool tr = cfg.trust && !forced[k];
        r.a = tr ? RP[k] : Rx[k];
        r.rd = RDv[use][k];
        P.fns[ent[k]] = r;
        P.cls[ent[k]] = why[k] ? 'd' : 'v';
        insn_all += insns[k];
        n_forced += forced[k];
        if (!why_t2[k]) n_t2++, w_t2 += wt[k];
        if (why[k]) {
            auto &d = dem[why[k]];
            d.first++, d.second += wt[k];
        } else
            n_v2++, w_v2 += wt[k], insn_v2 += insns[k];
    }
    P.n_v2 = n_v2, P.n_local = (long)N;
    const char *nm = name.c_str();
    auto pct = [](double a, double b) { return rc_share(a, b); };
    if (!cfg.quiet) fprintf(stderr, "regcall[%s] plan (analysis only; abi %s, %ld functions forced exact): functions %zu: hle %ld nonabi %ld jumptable %ld patched %ld local %zu (insns %llu)\n",
            nm, cfg.trust ? "trust" : "exact", n_forced, fns.size(), n_hle, n_nonabi, n_jt, n_patched, N, (unsigned long long)insn_all);
    {
        std::string d;
        for (auto &e : dem) d += " " + e.first + " " + std::to_string(e.second.first);
        if (!cfg.quiet) fprintf(stderr, "regcall[%s] tail rule demotes %ld of %zu local:%s; v2 %ld (%.1f%% of functions, %.1f%% of local, %.1f%% of local insns); T2 (indirect br allowed) v2 %ld\n",
                nm, (long)N - n_v2, N, d.c_str(), n_v2, pct(n_v2, fns.size()), pct(n_v2, N), pct(insn_v2, insn_all), n_t2);
        if (w_all) {
            std::string dw;
            char b[96];
            for (auto &e : dem) snprintf(b, sizeof b, " %s %.1f%%", e.first.c_str(), pct(e.second.second, w_all)), dw += b;
            if (!cfg.quiet) fprintf(stderr, "regcall[%s] entry weights (%zu fns, total %llu): v2 %.1f%%, T2 %.1f%%; demoted:%s (of all entries)\n", nm, cfg.weights.size(),
                    (unsigned long long)w_all, pct(w_v2, w_all), pct(w_t2, w_all), dw.c_str());
        }
    }
    // arity, x29/x8/V, out of budget: exact and trust
    for (int tv = 0; tv < 2; tv++) {
        long ar[10] = {0}, cnt = 0, x29n = 0, x8n = 0, vn = 0, oA = 0, oX = 0;
        uint64_t arw[10] = {0}, tw = 0, x29w = 0, x8w = 0, vw = 0, oAw = 0, oXw = 0;
        for (size_t k = 0; k < N; k++) {
            if (why[k]) continue;
            uint64_t R = (tv ? RP[k] : Rx[k]) & (RC_XARGS | vrange(0, 8));
            int a = rc_hibit(R & xrange(0, 9)) + 1;
            ar[a]++, arw[a] += wt[k], cnt++, tw += wt[k];
            if (R >> 29 & 1) x29n++, x29w += wt[k];
            if (R >> 8 & 1) x8n++, x8w += wt[k];
            if (R & vrange(0, 8)) vn++, vw += wt[k];
            if (R & RC_XARGS & ~RC_BUDGET_A64) oA++, oAw += wt[k];
            if (R & RC_XARGS & ~RC_BUDGET_X86) oX++, oXw += wt[k];
        }
        std::string h;
        for (int a = 0; a < 10; a++) {
            char b[64];
            snprintf(b, sizeof b, " x<%d:%.1f/%.1f", a, pct(ar[a], cnt), pct(arw[a], tw));
            h += b;
        }
        const char *vnm = tv ? "trust" : "exact";
        if (!cfg.quiet) fprintf(stderr, "regcall[%s] v2 arity %s (highest x in R + 1; %% functions / %% weight):%s\n", nm, vnm, h.c_str());
        if (!cfg.quiet) fprintf(stderr, "regcall[%s] v2 %s: x29 in R %.1f/%.1f, x8 %.1f/%.1f, v0-v7 %.1f/%.1f; out of budget: arm64 x29,x0-x4 %.1f/%.1f, x86-64 x29,x0-x2 %.1f/%.1f\n",
                nm, vnm, pct(x29n, cnt), pct(x29w, tw), pct(x8n, cnt), pct(x8w, tw), pct(vn, cnt), pct(vw, tw), pct(oA, cnt), pct(oAw, tw), pct(oX, cnt), pct(oXw, tw));
    }
    {  // static call-site mix
        long s_v2 = 0, s_dem = 0, s_nl = 0, s_oot = 0, s_blr = 0, t_all = 0, t_v2 = 0;
        for (size_t k = 0; k < N; k++) {
            s_blr += (long)S[k].blr_sites.size();
            for (auto &bs : S[k].bl_sites) {
                long j = at(bs.second);
                if (!entryset.count(bs.second)) s_oot++;
                else if (j < 0) s_nl++;
                else if (why[(size_t)j]) s_dem++;
                else s_v2++;
            }
            for (auto &ts : S[k].tail_sites) {
                long j = at(ts.second);
                t_all++, t_v2 += j >= 0 && !why[(size_t)j];
            }
        }
        long sd = s_v2 + s_dem + s_nl + s_oot + s_blr;
        {  // (stage B's calling-convention arm: lifted-to-lifted direct calls and tails, from every lifted function)
            std::map<char, long> cb, ct;
            for (const RegcallIn &f : fns) {
                if (f.hle) continue;
                long j = at(f.entry);
                if (j < 0) continue;  // (non-local callers keep today's form; their sites are counted by stage B)
                for (auto &bs : S[(size_t)j].bl_sites) cb[P.cls_of(bs.second)]++;
                for (auto &ts : S[(size_t)j].tail_sites) ct[P.cls_of(ts.second)]++;
            }
            std::string a, b2;
            for (auto &e : cb) a += std::string(" ") + e.first + " " + std::to_string(e.second);
            for (auto &e : ct) b2 += std::string(" ") + e.first + " " + std::to_string(e.second);
            if (!cfg.quiet) fprintf(stderr, "regcall[%s] call graph from local functions by callee class (v v2, d demoted, h hle, n nonabi, j jump table, p patched, o no entry): bl%s; tails%s\n", nm, a.c_str(), b2.c_str());
        }
        if (!cfg.quiet) fprintf(stderr, "regcall[%s] static call sites %ld: to v2 %.1f%%, to demoted-local %.1f%%, to nonabi/hle/jt %.1f%%, out of text %.1f%%, indirect blr %.1f%%; tail sites %ld (%.1f%% to v2)\n",
                nm, sd, pct(s_v2, sd), pct(s_dem, sd), pct(s_nl, sd), pct(s_oot, sd), pct(s_blr, sd), t_all, pct(t_v2, t_all));
    }
    {
        static const char *const vname[4] = {"exact", "trust", "exact & W", "trust & W"};
        for (int v = 0; v < 4; v++) {
            long nrd = 0;
            uint64_t wrd = 0;
            for (size_t k = 0; k < N; k++)
                if (!why[k] && RDv[v][k]) nrd++, wrd += wt[k];
            if (!cfg.quiet) fprintf(stderr, "regcall[%s] RD [%s]: %d passes; v2 with demanded x2-x7 results %ld (%.1f%%, weight %.1f%%); WIDE_IND = %s (blr sites %ld, with demand %.1f%%)%s\n",
                    nm, vname[v], passes[v], nrd, pct(nrd, n_v2), pct(wrd, w_v2), mtext(wide[v]).c_str(), blr_tot, pct(blr_dem[v], blr_tot), v == use ? " <- plan" : "");
        }
    }
    {  // static traffic delta per v2 entry (entry-weighted; unweighted if no weights): what moves into host registers
        for (int arch = 0; arch < 2; arch++) {
            const uint64_t bud = arch ? RC_BUDGET_X86 : RC_BUDGET_A64;
            double reg_a = 0, mem_a = 0, v_a = 0, reg_r = 0, mem_r = 0, tot = 0;
            for (size_t k = 0; k < N; k++) {
                if (why[k]) continue;
                const RegcallFn &r = P.fns[ent[k]];
                double w = w_all ? (double)wt[k] : 1.0;
                const uint64_t W = cfg.trust && !forced[k] ? WP[k] : Wx[k];
                reg_a += w * (1 + popc(r.a & RC_XARGS & bud));  // (+ sp)
                mem_a += w * popc(r.a & RC_XARGS & ~bud);
                v_a += w * popc(r.a & vrange(0, 8));
                reg_r += w * popc(W & xrange(0, 2));
                mem_r += w * popc(r.rd & RC_X2_7);
                tot += w;
            }
            if (tot == 0) tot = 1;
            if (!cfg.quiet) fprintf(stderr, "regcall[%s] traffic per v2 entry (%s, %s; registers, each one Cpu store + one load today): in host registers: args+sp %.2f, results x0-x1 %.2f; still through Cpu: args out of budget %.2f, V args %.2f, results x2-x7 %.2f\n",
                    nm, arch ? "x86-64 x29,x0-x2" : "arm64 x29,x0-x4", w_all ? "entry-weighted" : "unweighted", reg_a / tot, reg_r / tot, mem_a / tot, v_a / tot, mem_r / tot);
        }
    }
    if (!cfg.quiet) fprintf(stderr, "regcall[%s] plan time %.1fs\n", nm, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    return P;
}

}  // namespace glgen
