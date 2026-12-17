// glgen/a32/gen32.cpp: guestlifter/a32/gen32.py (whole-module A32 generator) line by line, plus coldmark.py's
// load_keep / is_cold / cold_protos / rule_txt. The output folder is byte-identical to gen32.py's.
// SPDX-License-Identifier: MIT
//
//   glgen32-cpp <name> <nso> <base> <outdir> [--hle FILE] [--chunk N] [--chunk-bytes N] [--big-fn N] [--limit N]
//               [--cold-lines N] [--cold-keep FILE] [--stats-only] [--[no-]guest-syms] [--regs mem]
//   glgen32-cpp --lift-words BASE FILE    one line per little-endian word of FILE (tools/gen-cpp-liftdump32.py)
// Not ported: --decisions (decisions.py; refused with an error).
#include "a32.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <sys/stat.h>
#include <unordered_set>
#include <cctype>

extern "C" {
#include "sha256.h"  // tools/guest-lifter/tools/gamebuild (-I)
}

namespace glgen32 {

using syms::fname;

void write_if_changed(const std::string &path, const std::string &text) {
    {
        std::ifstream f(path, std::ios::binary);
        if (f) {
            std::string cur((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (cur == text) return;
        }
    }
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o << text;
    if (!o) throw PyFatal("OSError", "cannot write " + path);
}

namespace {

std::string sanitize(const std::string &sym) {  // 'hle_' + re.sub(r'[^A-Za-z0-9_]', '_', sym)
    std::string o = "hle_";
    for (unsigned char ch : sym) {
        if ((ch & 0xC0) == 0x80) continue;
        o += ((isalnum(ch) && ch < 0x80) || ch == '_') ? (char)ch : '_';
    }
    return o;
}

constexpr int PCREL_BACK = 12;

bool may_write(uint32_t w, uint32_t r) {
    if (bits(w, 28, 4) == 0xF) return true;
    uint32_t op = bits(w, 25, 3);
    if (op == 5) return true;
    if (op == 4) return (bits(w, 20, 1) && (bits(w, r, 1) || bits(w, 15, 1))) || (bits(w, 21, 1) && bits(w, 16, 4) == r);
    if ((w & 0x0FFFFFD0) == 0x012FFF10) return true;
    if (op == 6 || op == 7) return true;
    if (op == 0 && (w & 0x0F0000F0) == 0x00000090) return bits(w, 16, 4) == r || bits(w, 12, 4) == r;
    if ((op == 2 || op == 3) && bits(w, 20, 1) == 0 && bits(w, 24, 1) == 1 && bits(w, 21, 1) == 0) return false;
    if ((op == 2 || op == 3) && (bits(w, 21, 1) || !bits(w, 24, 1)) && bits(w, 16, 4) == r) return true;
    return bits(w, 12, 4) == r || bits(w, 12, 4) == 15;
}

uint32_t rot_imm(uint32_t w) {
    uint32_t r = bits(w, 8, 4) * 2, i = bits(w, 0, 8);
    return r ? ((i >> r) | (i << (32 - r))) : i;
}

struct WalkInfo {
    std::vector<uint32_t> reached;  // sorted
    std::unordered_set<int64_t> data;
    std::set<uint32_t> labels, ext, codeptrs;
    std::map<uint32_t, std::vector<uint32_t>> tables;
};

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace

const Insn &Module::lift(uint32_t a) {
    auto it = cache.find(a);
    if (it != cache.end()) return it->second;
    Insn ins;
    try {
        ins = lifter.lift(word(a), a);
    } catch (const Unsupported &e) {
        std::string reason;  // re.sub(r'[0-9a-f]{8}', '*', str(e)) (counted for the stderr summary)
        const std::string &m = e.msg;
        for (size_t i = 0; i < m.size();) {
            size_t k = 0;
            while (i + k < m.size() && k < 8 && ((m[i + k] >= '0' && m[i + k] <= '9') || (m[i + k] >= 'a' && m[i + k] <= 'f'))) k++;
            if (k == 8) { reason += '*'; i += 8; }
            else { reason += m[i]; i++; }
        }
        unsup[reason]++;
        std::string msg;
        for (size_t i = 0; i < m.size(); i++) {  // .replace("*/", "")
            if (m[i] == '*' && i + 1 < m.size() && m[i + 1] == '/') { i++; continue; }
            msg += m[i];
        }
        ins = Insn{};
        ins.kind = K_TRAP;
        ins.code = cat("rt32_udf(c, ", hx(a), "); /* ", msg, " */");
        ins.name = "unsupported";
    }
    return cache.emplace(a, std::move(ins)).first->second;
}

Module::Module(const std::string &nm, const std::string &path, uint32_t b)
    : name(nm), nso(path), base(b), lo(b + nso.text.first), hi(b + nso.text.first + nso.text.second), lifter(vfp) {
    // callee_names
    for (auto &s : nso.syms)
        if (s.shndx && (s.info & 0xF) == STT_FUNC) names[(int64_t)b + (s.value & ~1u)] = s.name;
    std::map<uint32_t, std::string> slot;
    for (auto &r : nso.relocs)
        if (r.type == R_ARM_JUMP_SLOT && r.sym < nso.syms.size()) slot[r.off] = nso.syms[r.sym].name;
    uint32_t t0 = nso.text.first, tl = nso.text.second;
    for (int64_t o = t0; o < (int64_t)t0 + tl - 8; o += 4) {
        uint32_t w0 = nso.u32(o), w1 = nso.u32(o + 4), w2 = nso.u32(o + 8);
        if ((w0 & 0xFFFFF000) == 0xE28FC000 && (w1 & 0xFFFFF000) == 0xE28CC000 && (w2 & 0xFFFFF000) == 0xE5BCF000) {
            uint32_t g = (uint32_t)((o + 8 + rot_imm(w0) + rot_imm(w1) + (w2 & 0xFFF)) & 0xFFFFFFFF);
            auto it = slot.find(g);
            if (it != slot.end()) names[(int64_t)b + o] = it->second;
        }
    }
    std::cerr << nm << ": build " << nso.build_id.substr(0, 16) << ", text " << hx(lo) << "-" << hx(hi) << "\n";
}

namespace {

struct Gen {
    Module &m;
    explicit Gen(Module &mm) : m(mm) {}

    std::set<uint32_t> seeds() {
        Nso32 &n = m.nso;
        int64_t b = m.base;
        std::set<int64_t> s;
        for (auto &sy : n.syms)
            if (sy.shndx && (sy.info & 0xF) == STT_FUNC) s.insert(b + (sy.value & ~1u));
        for (auto &r : n.relocs) {
            if (r.type == R_ARM_RELATIVE) s.insert(b + r.add);
            else if (r.type == R_ARM_ABS32 && r.sym < n.syms.size() && n.syms[r.sym].shndx && (n.syms[r.sym].info & 0xF) == STT_FUNC)
                s.insert(b + (((int64_t)n.syms[r.sym].value + r.add) & ~(int64_t)1));
        }
        for (uint32_t o : n.init_array) s.insert(b + n.u32(o));
        for (int t : {12, 13})
            if (n.dyn.count(t)) s.insert(b + n.dyn[t]);
        s.insert(m.lo);
        std::set<uint32_t> o;
        for (int64_t a : s)
            if (m.in_text(a)) o.insert((uint32_t)a);
        return o;
    }

    bool table_count(int64_t a, int64_t entry, uint32_t idx, long &cnt) {
        for (int back = 1; back < 6; back++) {
            int64_t p = a - 4 * back;
            if (p < entry) break;
            uint32_t w = m.word(p);
            if ((w & 0x0FF0F000) == 0x03500000 && bits(w, 16, 4) == idx) {
                uint32_t v = rot_imm(w);
                if (v < 4096) { cnt = (long)v + 1; return true; }
                return false;
            }
        }
        return false;
    }

    // (targets or None, table words)
    bool table(uint32_t a, const Insn &ins, uint32_t entry, std::vector<uint32_t> &tg, std::vector<int64_t> &dw) {
        size_t lb = ins.ts.find("c->r[");
        uint32_t idx = (uint32_t)std::stoul(ins.ts.substr(lb + 5));
        long cnt = 0;
        bool have = table_count(a, entry, idx, cnt);
        if (ins.kind == K_JT_ADD) {
            if (!have) {
                cnt = 0;
                while (m.in_text((int64_t)a + 8 + 4 * cnt) && bits(m.word((int64_t)a + 8 + 4 * cnt), 24, 4) == 0xA && cnt < 4096) cnt++;
            }
            if (!cnt) return false;
            for (long k = 0; k < cnt; k++) tg.push_back((uint32_t)(a + 8 + 4 * k));
            return true;
        }
        if (!have) return false;
        int64_t tbl = (int64_t)a + 8;
        for (long k = 0; k < cnt; k++) tg.push_back((uint32_t)(((int64_t)m.base + m.word(tbl + 4 * k)) & 0xFFFFFFFF));
        for (uint32_t t : tg)
            if (!m.in_text(t)) { tg.clear(); return false; }
        for (long k = 0; k < cnt; k++) dw.push_back(tbl + 4 * k);
        return true;
    }

    bool pic_table(uint32_t a, uint32_t entry, uint32_t end, std::vector<uint32_t> &tg, std::vector<int64_t> &words) {
        uint32_t w = m.word(a);
        if ((w & 0x0FE00FF0) != 0x00800000 || bits(w, 12, 4) != 15) return false;
        std::set<uint32_t> regs{bits(w, 16, 4), bits(w, 0, 4)};
        bool haveT = false, have_cnt = false, have_rbase = false;
        int64_t T = 0;
        long cnt = 0;
        uint32_t rbase = 0;
        std::set<uint32_t> written;
        for (int back = 1; back < 64; back++) {
            int64_t p = (int64_t)a - 4 * back;
            if (p < entry) break;
            uint32_t pw = m.word(p);
            if (!haveT && (pw & 0x0FFF0000) == 0x028F0000 && regs.count(bits(pw, 12, 4)) && !written.count(bits(pw, 12, 4))) {
                T = (p + 8 + rot_imm(pw)) & 0xFFFFFFFF;
                haveT = true;
                rbase = bits(pw, 12, 4), have_rbase = true;
                if (back >= 12) break;
            }
            if (!haveT) {
                if (((pw >> 25) & 7) == 5 || (pw & 0x0FFFFFF0) == 0x012FFF30) {
                    if (back >= 12) break;
                    written.insert(regs.begin(), regs.end());
                } else if (((pw >> 26) & 3) != 3 && !(((pw >> 26) & 3) == 1 && !((pw >> 20) & 1))) {
                    written.insert(bits(pw, 12, 4));
                }
            }
            if (back >= 12) continue;
            if ((pw & 0x0FF0F000) == 0x03500000) {
                uint32_t v = rot_imm(pw);
                cnt = (long)v + 1, have_cnt = true;
                bool have_lw = false, have_ri = false;
                uint32_t lw = 0, ri = 0;
                for (int lb = 1; lb < 5; lb++) {
                    int64_t q = (int64_t)a - 4 * lb;
                    if (q <= p) break;
                    uint32_t qw = m.word(q);
                    if ((qw & 0x0E500000) == 0x06100000 && regs.count(bits(qw, 12, 4))) { lw = qw, have_lw = true; break; }
                    if (((qw >> 26) & 3) != 3 && regs.count(bits(qw, 12, 4))) break;
                }
                if (have_lw) {
                    ri = bits(lw, 0, 4), have_ri = true;
                    if (bits(lw, 4, 8) == 0 && have_rbase && ri == rbase) ri = bits(lw, 16, 4);
                }
                uint32_t rc = bits(pw, 16, 4);
                bool unshifted = have_ri && bits(lw, 4, 8) == 0 && !have_rbase;
                if (have_ri && rc != ri && !(unshifted && rc == bits(lw, 16, 4))) {
                    uint32_t sw = m.word(p - 4);
                    if ((sw & 0x0FFF0070) == 0x01A00020 && bits(sw, 12, 4) == rc && bits(sw, 0, 4) == ri && bits(sw, 7, 5))
                        cnt = (long)((uint64_t)(v + 1ull) << bits(sw, 7, 5));
                    else have_cnt = false;
                }
                break;
            }
        }
        if (!haveT || (have_cnt && cnt > 4096) || !(entry <= T && T < end)) return false;
        if (!have_cnt) {
            cnt = 0;
            int64_t limit = end;
            while (cnt < 256 && T + 4 * cnt < limit) {
                int64_t off = (int32_t)m.word(T + 4 * cnt);
                int64_t t = (T + off) & 0xFFFFFFFF;
                if ((t & 3) || !(entry <= t && t < end)) break;
                if (t > T) limit = std::min(limit, t);
                cnt++;
            }
            if (!cnt) return false;
        }
        for (long k = 0; k < cnt; k++) words.push_back(T + 4 * k);
        for (int64_t o : words) {
            int64_t off = (int32_t)m.word(o);
            int64_t t = (T + off) & 0xFFFFFFFF;
            if (!m.in_text(t)) { tg.clear(); words.clear(); return false; }
            tg.push_back((uint32_t)t);
        }
        return true;
    }

    WalkInfo walk(uint32_t entry, uint32_t end) {
        WalkInfo r;
        std::unordered_set<uint32_t> reached;
        r.labels.insert(entry);
        std::vector<uint32_t> work{entry};
        auto add_targets = [&](const std::vector<uint32_t> &tg, std::vector<uint32_t> &wk) {
            for (uint32_t t : tg) {
                if (entry <= t && t < end) { r.labels.insert(t); wk.push_back(t); }
                else r.ext.insert(t);
            }
        };
        while (!work.empty()) {
            int64_t a = work.back();
            work.pop_back();
            while (entry <= a && a < end && !reached.count((uint32_t)a) && !r.data.count(a)) {
                reached.insert((uint32_t)a);
                const Insn &ins = m.lift((uint32_t)a);
                for (int64_t l : ins.lits) r.data.insert(l);
                Kind k = ins.kind;
                if (k == K_BX || k == K_BLX || k == K_RET || k == K_TRAP) m.stats[cat(KIND_NAMES[k], ":", ins.name)]++;
                if (k == K_B) {
                    uint32_t t = ins.ti;
                    if (entry <= t && t < end) { r.labels.insert(t); work.push_back(t); }
                    else if (m.in_text(t)) r.ext.insert(t);
                } else if (k == K_BL) {
                    if (m.in_text(ins.ti)) r.ext.insert(ins.ti);
                } else if (k == K_BX && ins.name == "add pc") {
                    std::vector<uint32_t> tg;
                    std::vector<int64_t> dw;
                    pic_table((uint32_t)a, entry, end, tg, dw);
                    for (int64_t d : dw) r.data.insert(d);
                    if (!tg.empty()) {
                        r.tables[(uint32_t)a] = tg;
                        m.stats["pic_tables"]++;
                        add_targets(tg, work);
                    }
                } else if (k == K_JT_ADD || k == K_JT_LDR) {
                    std::vector<uint32_t> tg;
                    std::vector<int64_t> dw;
                    table((uint32_t)a, ins, entry, tg, dw);
                    for (int64_t d : dw) r.data.insert(d);
                    if (!tg.empty()) {
                        r.tables[(uint32_t)a] = tg;
                        m.stats["jumptables"]++;
                        add_targets(tg, work);
                    } else {
                        m.stats["jumptable_unresolved"]++;
                    }
                }
                if (is_terminator(k) && ins.cond.empty()) break;
                a += 4;
            }
        }
        r.reached.assign(reached.begin(), reached.end());
        std::sort(r.reached.begin(), r.reached.end());
        // pc-relative code pointers
        for (uint32_t a : r.reached) {
            uint32_t w = m.word(a);
            if ((w & 0x0FFF0FF0) == 0x008F0000 && bits(w, 28, 4) != 0xF) {
                uint32_t rr = bits(w, 0, 4);
                for (int back = 1; back <= PCREL_BACK; back++) {
                    int64_t p = (int64_t)a - 4 * back;
                    if (p < 0 || !reached.count((uint32_t)p)) break;
                    uint32_t pw = m.word(p);
                    if ((pw & 0x0F7F0000) == 0x051F0000 && bits(pw, 12, 4) == rr) {
                        int64_t lit = p + 8 + (bits(pw, 23, 1) ? (int64_t)bits(pw, 0, 12) : -(int64_t)bits(pw, 0, 12));
                        int64_t t = ((int64_t)a + 8 + m.word(lit)) & 0xFFFFFFFF;
                        if (m.in_text(t)) r.codeptrs.insert((uint32_t)t);
                        break;
                    }
                    if (back >= 5 && may_write(pw, rr)) break;
                }
            }
        }
        return r;
    }

    std::vector<std::string> emit_function(uint32_t entry, const WalkInfo &info, const std::map<int64_t, std::string> &hle,
                                           std::set<uint32_t> &refs) {
        std::vector<std::string> out{cat("void ", fname(entry), "(Cpu32 *c) {")};
        auto h = hle.find(entry);
        if (h != hle.end()) {
            out.push_back(cat("    ", sanitize(h->second), "(c);"));
            out.push_back("}");
            return out;
        }
        out.push_back(cat("    FN_ENTER(", hx(entry), ");"));
        const std::vector<uint32_t> &order = info.reached;
        auto reached = [&](int64_t t) { return t >= 0 && t <= 0xFFFFFFFFll && std::binary_search(order.begin(), order.end(), (uint32_t)t); };
        auto jump = [&](int64_t t) -> std::string {
            if (reached(t)) return cat("goto L_", hexs((uint64_t)t), ";");
            if (!(t >= 0 && t <= 0xFFFFFFFFll && m.entries.count((uint32_t)t)))
                return cat("c->pc = ", hx(t), "; __attribute__((musttail)) return rt32_dispatch(c);");
            refs.insert((uint32_t)t);
            return cat("__attribute__((musttail)) return ", fname((uint32_t)t), "(c);");
        };
        auto cw = [](const std::string &cond, const std::string &s) { return !cond.empty() ? "if (" + cond + ") { " + s + " }" : s; };
        const Insn *last = nullptr;
        long traps = 0;
        for (size_t i = 0; i < order.size(); i++) {
            uint32_t a = order[i];
            if (i && (int64_t)order[i - 1] + 4 != a && last && (!is_terminator(last->kind) || !last->cond.empty()))
                out.push_back("    " + jump((int64_t)order[i - 1] + 4));
            const Insn &ins = m.lift(a);
            if (info.labels.count(a)) out.push_back(cat("L_", hexs(a), ":;"));
            Kind k = ins.kind;
            if (k == K_OP) {
                if (!ins.code.empty()) out.push_back("    " + ins.code);
            } else if (k == K_TRAP) {
                traps++;
                out.push_back("    " + cw(ins.cond, ins.code));
            } else if (k == K_B) {
                out.push_back("    " + cw(ins.cond, jump(ins.ti)));
            } else if (k == K_BL) {
                uint32_t t = ins.ti;
                std::string call;
                auto cn = m.names.find(t);
                if (cn != m.names.end() && (cn->second == "setjmp" || cn->second == "_setjmp")) {
                    call = cat("c->r[14] = ", hx((int64_t)a + 4), "; RT32_SETJMP(c);");
                    m.unsup_fn["setjmp calls"]++;
                } else if (m.entries.count(t)) {
                    refs.insert(t);
                    call = cat("c->r[14] = ", hx((int64_t)a + 4), "; ", fname(t), "(c);");
                } else {
                    call = cat("c->r[14] = ", hx((int64_t)a + 4), "; c->pc = ", hx(t), "; rt32_dispatch(c);");
                }
                out.push_back("    " + cw(ins.cond, call));
            } else if (k == K_BLX) {
                out.push_back("    " + cw(ins.cond, cat("c->pc = ", ins.ts, "; c->r[14] = ", hx((int64_t)a + 4), "; GL_IC32_CALL(c);")));
            } else if (k == K_BX) {
                std::string body = cat("c->pc = ", ins.ts, "; GL_IC32_TAIL(c)");
                auto tb = info.tables.find(a);
                if (tb != info.tables.end()) {
                    std::set<uint32_t> u(tb->second.begin(), tb->second.end());
                    std::string cases;
                    for (uint32_t t : u) cases += (cases.empty() ? "" : " ") + cat("case ", hx(t), ": ", jump(t));
                    body = cat("c->pc = ", ins.ts, "; switch (c->pc) { ", cases, " default: break; } __attribute__((musttail)) return rt32_dispatch(c);");
                }
                body = "{ " + (!ins.code.empty() ? ins.code + " " : std::string()) + body + " }";
                out.push_back("    " + cw(ins.cond, body));
            } else if (k == K_RET) {
                out.push_back("    " + cw(ins.cond, !ins.code.empty() ? ins.code + " return;" : std::string("return;")));
            } else if (k == K_JT_ADD || k == K_JT_LDR) {
                auto tb = info.tables.find(a);
                std::string body;
                if (tb != info.tables.end() && !tb->second.empty()) {
                    std::string cases;
                    for (size_t j = 0; j < tb->second.size(); j++) cases += (j ? " " : "") + cat("case ", j, ": ", jump(tb->second[j]));
                    body = cat("switch (", ins.ts, ") { ", cases, " default: break; } rt32_udf(c, ", hx(a), ");");
                } else if (k == K_JT_ADD) {
                    body = cat("c->pc = ", hx((int64_t)a + 8), " + 4u * ", ins.ts, "; __attribute__((musttail)) return rt32_dispatch(c);");
                } else {
                    body = cat("c->pc = LD32(", hx((int64_t)a + 8), " + 4u * ", ins.ts, "); __attribute__((musttail)) return rt32_dispatch(c);");
                }
                out.push_back("    " + cw(ins.cond, body));
            }
            last = &ins;
        }
        if (last && (!is_terminator(last->kind) || !last->cond.empty())) {
            int64_t nxt = (int64_t)order.back() + 4;
            out.push_back("    " + (m.in_text(nxt) ? jump(nxt) : cat("rt32_udf(c, ", hx(nxt), ");")));
        }
        out.push_back("}");
        if (traps) m.unsup_fn["functions with traps"]++;
        return out;
    }
};

struct Args {
    std::string name, nso, outdir, hle, cold_keep, regs = "mem", decisions;
    uint32_t base = 0;
    long chunk = 1500, chunk_bytes = 1500000, big_fn = 100000, limit = 0, cold_lines = 0;
    bool stats_only = false, guest_syms = true;
};

[[noreturn]] void usage(const std::string &m) {
    std::cerr << "usage: glgen32-cpp name nso base outdir [options]: " << m << "\n";
    exit(2);
}

long to_long(const std::string &s, const std::string &opt) {
    char *e = nullptr;
    long v = strtol(s.c_str(), &e, 10);
    if (s.empty() || *e) usage("argument " + opt + ": invalid int value: '" + s + "'");
    return v;
}

Args parse(int argc, char **argv) {
    Args a;
    std::vector<std::string> pos;
    for (int i = 1; i < argc; i++) {
        std::string s = argv[i], key = s, val;
        bool has_eq = false;
        if (s.size() > 2 && s[0] == '-' && s[1] == '-') {
            size_t eq = s.find('=');
            if (eq != std::string::npos) key = s.substr(0, eq), val = s.substr(eq + 1), has_eq = true;
            if (key == "--stats-only") { a.stats_only = true; continue; }
            if (key == "--guest-syms") { a.guest_syms = true; continue; }
            if (key == "--no-guest-syms") { a.guest_syms = false; continue; }
            static const char *const withval[] = {"--hle", "--chunk", "--chunk-bytes", "--big-fn", "--limit", "--cold-lines", "--cold-keep",
                                                  "--decisions", "--regs"};
            bool known = false;
            for (const char *k : withval) known |= key == k;
            if (!known) usage("unrecognized arguments: " + s);
            if (!has_eq) {
                if (i + 1 >= argc) usage("argument " + key + ": expected one argument");
                val = argv[++i];
            }
            if (key == "--hle") a.hle = val;
            else if (key == "--chunk") a.chunk = to_long(val, key);
            else if (key == "--chunk-bytes") a.chunk_bytes = to_long(val, key);
            else if (key == "--big-fn") a.big_fn = to_long(val, key);
            else if (key == "--limit") a.limit = to_long(val, key);
            else if (key == "--cold-lines") a.cold_lines = to_long(val, key);
            else if (key == "--cold-keep") a.cold_keep = val;
            else if (key == "--decisions") a.decisions = val;
            else if (key == "--regs") a.regs = val;
        } else {
            pos.push_back(s);
        }
    }
    if (pos.size() != 4) usage("the following arguments are required: name, nso, base, outdir");
    a.name = pos[0], a.nso = pos[1], a.outdir = pos[3];
    {
        char *e = nullptr;
        unsigned long long v = strtoull(pos[2].c_str(), &e, 0);
        if (pos[2].empty() || *e) usage("argument base: invalid value: '" + pos[2] + "'");
        a.base = (uint32_t)v;
    }
    if (a.regs != "mem") usage("argument --regs: invalid choice: '" + a.regs + "' (choose from 'mem')");
    if (!a.decisions.empty()) {
        std::cerr << "glgen32-cpp: --decisions is not ported (guestlifter/decisions.py; use gen32.py)\n";
        exit(2);
    }
    return a;
}

std::set<uint32_t> load_keep(const std::string &path) {  // coldmark.load_keep
    std::set<uint32_t> keep;
    if (path.empty()) return keep;
    std::ifstream f(path);
    if (!f) throw PyFatal("FileNotFoundError", path);
    std::string l;
    while (std::getline(f, l)) {
        l = l.substr(0, l.find('#'));
        size_t b = l.find_first_not_of(" \t\r\n\v\f"), e = l.find_last_not_of(" \t\r\n\v\f");
        if (b == std::string::npos) continue;
        l = l.substr(b, e - b + 1);
        std::string w = l.substr(0, l.find_first_of(" \t\r\n\v\f"));
        if (w.compare(0, 2, "f_") == 0 || w.compare(0, 2, "0x") == 0) w = w.substr(2);
        for (size_t us; (us = w.find("__")) != std::string::npos;) w = w.substr(us + 2);  // .split('__')[-1]
        std::string t = w;
        std::string h;  // int(w, 16): optional 0x, underscores between digits; anything else is skipped
        size_t i = 0;
        if (t.compare(0, 2, "0x") == 0 || t.compare(0, 2, "0X") == 0) i = 2;
        bool ok = i < t.size();
        for (; i < t.size() && ok; i++) {
            if (isxdigit((unsigned char)t[i])) h += t[i];
            else if (t[i] == '_' && !h.empty() && i + 1 < t.size() && isxdigit((unsigned char)t[i + 1])) continue;
            else ok = false;
        }
        if (ok && !h.empty()) keep.insert((uint32_t)strtoull(h.c_str(), nullptr, 16));
    }
    return keep;
}

std::string keep_tag(const std::string &path) {
    if (path.empty()) return "-";
    std::ifstream f(path, std::ios::binary);
    std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Sha256 s;
    sha256_init(&s);
    sha256_add(&s, d.data(), d.size());
    char out[65];
    sha256_hex(&s, out);
    return std::string(out, 12);
}

std::vector<std::string> listdir(const std::string &d) {
    std::vector<std::string> v;
    if (DIR *dp = opendir(d.c_str())) {
        while (dirent *e = readdir(dp))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) v.push_back(e->d_name);
        closedir(dp);
    }
    return v;
}

void makedirs(const std::string &p) {
    for (size_t i = 1; i <= p.size(); i++)
        if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0777);
}

int gen_main(int argc, char **argv) {
    Args args = parse(argc, argv);
    double t0 = now();
    Module m(args.name, args.nso, args.base);
    Gen g(m);
    std::set<uint32_t> start_set = g.seeds();
    size_t nseed = start_set.size();
    std::map<int64_t, std::string> hle;
    if (!args.hle.empty()) {
        std::ifstream f(args.hle, std::ios::binary);
        if (f) {
            std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::set<std::string> want;
            size_t p = 0;
            while (p < all.size()) {  // universal newlines
                size_t q = all.find_first_of("\r\n", p);
                std::string l = all.substr(p, q == std::string::npos ? std::string::npos : q - p);
                if (q == std::string::npos) p = all.size();
                else p = (all[q] == '\r' && q + 1 < all.size() && all[q + 1] == '\n') ? q + 2 : q + 1;
                size_t b = l.find_first_not_of(" \t\v\f\x1c\x1d\x1e\x1f"), e = l.find_last_not_of(" \t\v\f\x1c\x1d\x1e\x1f");
                std::string s = b == std::string::npos ? "" : l.substr(b, e - b + 1);
                if (!s.empty() && l.compare(0, 1, "#") != 0) want.insert(s);
            }
            for (auto &s : m.nso.syms)
                if (s.shndx && want.count(s.name)) hle[(int64_t)args.base + (s.value & ~1u)] = s.name;
        }
    }
    std::map<std::pair<uint32_t, uint32_t>, WalkInfo> walked;
    int rounds = 0;
    std::vector<uint32_t> order;
    while (true) {
        rounds++;
        order.assign(start_set.begin(), start_set.end());
        std::set<uint32_t> nw;
        for (size_t i = 0; i < order.size(); i++) {
            uint32_t a = order[i], end = i + 1 < order.size() ? order[i + 1] : m.hi;
            auto key = std::make_pair(a, end);
            auto it = walked.find(key);
            if (it == walked.end()) it = walked.emplace(key, g.walk(a, end)).first;
            for (uint32_t t : it->second.ext)
                if (!start_set.count(t)) nw.insert(t);
            for (uint32_t t : it->second.codeptrs)
                if (!start_set.count(t)) nw.insert(t);
        }
        if (nw.empty()) break;
        start_set.insert(nw.begin(), nw.end());
    }
    std::map<uint32_t, const WalkInfo *> entries;
    long words = 0, datawords = 0;
    for (size_t i = 0; i < order.size(); i++) {
        uint32_t a = order[i], end = i + 1 < order.size() ? order[i + 1] : m.hi;
        const WalkInfo &w = walked.at({a, end});
        entries[a] = &w;
        words += (long)w.reached.size(), datawords += (long)w.data.size();
    }
    {
        std::ostringstream st;
        st << "{";
        bool first = true;
        for (auto &kv : m.stats) { st << (first ? "" : ", ") << "'" << kv.first << "': " << kv.second; first = false; }
        st << "}";
        char pct[32];
        snprintf(pct, sizeof pct, "%.1f", 100.0 * words * 4 / std::max<double>(1, m.hi - m.lo));
        std::cerr << args.name << ": " << nseed << " seeds, " << entries.size() << " functions, " << rounds << " rounds, " << words
                  << " code words (" << pct << "% of text), " << datawords << " literal words, " << st.str() << ", "
                  << (long)(now() - t0) << "s\n";
        long traps = 0;
        for (auto &kv : m.unsup) traps += kv.second;
        snprintf(pct, sizeof pct, "%.3f", 100.0 * traps / std::max(words, 1L));
        std::cerr << args.name << ": unsupported instructions " << traps << " (" << pct << "% of code words)\n";
        std::vector<std::pair<long, std::string>> u;
        for (auto &kv : m.unsup) u.push_back({-kv.second, kv.first});
        std::stable_sort(u.begin(), u.end(), [](auto &x, auto &y) { return x.first < y.first; });
        for (size_t i = 0; i < u.size() && i < 60; i++) {
            char b[16];
            snprintf(b, sizeof b, "%7ld", -u[i].first);
            std::cerr << "  " << b << "  " << u[i].second << "\n";
        }
    }
    if (args.stats_only) return 0;
    for (auto &kv : entries) m.entries.insert(kv.first);

    makedirs(args.outdir);
    const std::string od = args.outdir + "/";
    if (args.guest_syms) syms::guest_syms(m, args.base, m.entries, args.outdir, args.name);
    order.assign(m.entries.begin(), m.entries.end());
    if (args.limit && (size_t)args.limit < order.size()) order.resize((size_t)args.limit);
    std::set<uint32_t> cold_keep = args.cold_lines ? load_keep(args.cold_keep) : std::set<uint32_t>();
    static const std::string ATTR = "__attribute__((optnone, noinline)) ";
    long ncold = 0;
    long nchunks = 0;
    size_t ci = 0;
    struct Pending {
        bool has = false;
        uint32_t a;
        std::vector<std::string> lines;
        std::set<uint32_t> refs;
    } pending;
    while (ci < order.size() || pending.has) {
        std::vector<std::string> body;
        std::set<uint32_t> refs;
        size_t size = 0;
        std::vector<uint32_t> fns, cold;
        while ((pending.has || ci < order.size()) && (long)fns.size() < args.chunk && (long)size < args.chunk_bytes) {
            uint32_t a;
            std::vector<std::string> lines;
            std::set<uint32_t> r;
            if (pending.has) {
                a = pending.a, lines = std::move(pending.lines), r = std::move(pending.refs);
                pending = Pending{};
            } else {
                a = order[ci++];
                lines = g.emit_function(a, *entries.at(a), hle, r);
                auto c = syms::GUEST_COMMENTS.find(a);
                if (c != syms::GUEST_COMMENTS.end()) lines.insert(lines.begin(), "/* " + c->second + " */");
            }
            size_t n = syms::c_size(lines);
            if ((long)n > args.big_fn && !fns.empty()) {
                pending.has = true, pending.a = a, pending.lines = std::move(lines), pending.refs = std::move(r);
                break;
            }
            if (args.cold_lines) {
                long nl = 0;
                for (auto &l : lines)
                    if (l.compare(0, 2, "/*") != 0) nl += (long)std::count(l.begin(), l.end(), '\n') + 1;
                if (nl > args.cold_lines && !cold_keep.count(a)) cold.push_back(a);
            }
            for (auto &l : lines) body.push_back(std::move(l));
            size += n;
            fns.push_back(a);
            refs.insert(r.begin(), r.end());
            if ((long)n > args.big_fn) break;
        }
        char cn[16];
        snprintf(cn, sizeof cn, "%03ld", nchunks);
        std::string text = "#include \"cpu32.h\"\n";
        std::vector<uint32_t> cs(cold.begin(), cold.end());
        std::sort(cs.begin(), cs.end());
        for (uint32_t a : cs) text += ATTR + "void " + fname(a) + "(Cpu32 *c);\n";
        ncold += (long)cold.size();
        std::set<uint32_t> pr = refs;
        pr.insert(fns.begin(), fns.end());
        for (uint32_t r : pr) text += "void " + fname(r) + "(Cpu32 *c);\n";
        std::set<uint32_t> fs(fns.begin(), fns.end());
        for (auto &h : hle)
            if (h.first >= 0 && h.first <= 0xFFFFFFFFll && fs.count((uint32_t)h.first)) text += "void " + sanitize(h.second) + "(Cpu32 *c);\n";
        for (size_t i = 0; i < body.size(); i++) {
            if (i) text += '\n';
            text += body[i];
        }
        text += '\n';
        write_if_changed(od + args.name + "_" + cn + ".c", text);
        nchunks++;
    }
    for (auto &fn : listdir(args.outdir)) {
        const std::string &p = args.name;
        if (fn.size() == p.size() + 6 && fn.compare(0, p.size(), p) == 0 && fn[p.size()] == '_' && isdigit((unsigned char)fn[p.size() + 1]) &&
            isdigit((unsigned char)fn[p.size() + 2]) && isdigit((unsigned char)fn[p.size() + 3]) && fn.compare(p.size() + 4, 2, ".c") == 0 &&
            std::stol(fn.substr(p.size() + 1, 3)) >= nchunks)
            remove((od + fn).c_str());
    }
    std::string tbl = "#include \"cpu32.h\"\n";
    for (uint32_t a : order) tbl += "void " + fname(a) + "(Cpu32 *c);\n";
    tbl += "const uint32_t " + args.name + "_fn_addrs[] = {\n";
    for (size_t i = 0; i < order.size(); i++) tbl += (i ? ",\n" : "") + hx(order[i]);
    tbl += "};\n";
    tbl += "const GuestFn32 " + args.name + "_fn_ptrs[] = {\n";
    for (size_t i = 0; i < order.size(); i++) tbl += (i ? ",\n" : "") + fname(order[i]);
    tbl += "};\n";
    tbl += cat("const uint32_t ", args.name, "_fn_count = ", order.size(), ";\n");
    write_if_changed(od + args.name + "_table.c", tbl);
    write_if_changed(od + "regs.txt", args.regs + "\n");
    std::string cold_txt = od + "cold.txt";
    if (args.cold_lines)
        write_if_changed(cold_txt, cat("cold-lines ", args.cold_lines, " keep ", keep_tag(args.cold_keep), " marked ", ncold, "\n"));
    else
        remove(cold_txt.c_str());
    std::cerr << args.name << ": wrote " << nchunks << " chunks, " << (long)(now() - t0) << "s total\n";
    return 0;
}

// --lift-words BASE FILE: the per-word text check (tools/gen-cpp-liftdump32.py prints the same lines)
int lift_words(const std::string &bs, const std::string &path) {
    uint32_t base = (uint32_t)strtoull(bs.c_str(), nullptr, 0);
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    VfpLifter vfp;
    Lifter lf(vfp);
    std::string out;
    for (size_t i = 0; i + 4 <= raw.size(); i += 4) {
        uint32_t w;
        memcpy(&w, &raw[i], 4);
        uint32_t pc = base + (uint32_t)i;
        std::string line = hexs(pc) + " ";
        try {
            Insn ins = lf.lift(w, pc);
            line += KIND_NAMES[ins.kind];
            line += "|" + ins.code + "|";
            line += ins.tint ? hexs(ins.ti) : (ins.ts.empty() ? std::string("-") : ins.ts);
            line += "|" + (ins.cond.empty() ? std::string("-") : ins.cond) + "|";
            for (size_t k = 0; k < ins.lits.size(); k++) line += (k ? "," : "") + std::to_string(ins.lits[k]);
            line += "|" + ins.name;
        } catch (const Unsupported &e) {
            line += "unsupported " + e.msg;
        } catch (const PyFatal &e) {
            line += "fatal " + e.type;
        } catch (const PyErr &e) {
            line += "fatal " + e.type;
        }
        for (char &ch : line)
            if (ch == '\n') ch = '|';
        out += line + "\n";
        if (out.size() > (1 << 20)) { fwrite(out.data(), 1, out.size(), stdout); out.clear(); }
    }
    fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}

}  // namespace
}  // namespace glgen32

// glgen a32 <gen32.py arguments> | glgen a32 --lift-words BASE FILE (cpp/gen.cpp main passes argv from "a32" on)
int glgen32_main(int argc, char **argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--lift-words") return glgen32::lift_words(argv[2], argv[3]);
        return glgen32::gen_main(argc, argv);
    } catch (const glgen32::PyFatal &e) {
        std::cerr << "glgen a32: " << e.what() << "\n";
        return 1;
    } catch (const glgen32::PyErr &e) {
        std::cerr << "glgen a32: " << e.type << ": " << e.msg << "\n";
        return 1;
    } catch (const std::exception &e) {
        std::cerr << "glgen a32: " << e.what() << "\n";
        return 1;
    }
}

// glgen a32 lift-one (glgen lift-one --arch a32): tools/lift_one.py's a32 lane on glgen32's lifter.
// `<pc> <word>` lines in, one JSON object per line out (ok + "c" = the instruction's C on `Cpu32 *c`, or ok false + "why").
int glgen32_lift_one(int argc, char **argv) {
    (void)argc, (void)argv;  // (--arch a32 [--simd S]: A32 output is host independent)
    using namespace glgen32;
    VfpLifter vfp;
    Lifter lf(vfp);
    auto js = [](const std::string &s) {
        std::string o = "\"";
        for (unsigned char ch : s) {
            if (ch == '"') o += "\\\"";
            else if (ch == '\\') o += "\\\\";
            else if (ch == '\n') o += "\\n";
            else if (ch == '\t') o += "\\t";
            else if (ch < 0x20) {
                char b[8];
                snprintf(b, sizeof b, "\\u%04x", ch);
                o += b;
            } else o += (char)ch;
        }
        return o + "\"";
    };
    std::string line, out;
    while (std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string p0, p1;
        if (!(ss >> p0) || !(ss >> p1)) continue;
        uint32_t pc = (uint32_t)strtoull(p0.c_str(), nullptr, 16), w = (uint32_t)strtoull(p1.c_str(), nullptr, 16);
        bool ok = false;
        std::string s;
        try {
            Insn ins = lf.lift(w, pc);
            std::string k = KIND_NAMES[ins.kind];
            if (k == "op") ok = true, s = ins.code;
            else s = (k == "b" || k == "bl") ? "branch" : k;
        } catch (const Unsupported &e) {
            s = "unsupported " + e.msg;
        } catch (const PyErr &e) {
            s = "error " + e.type + ": " + e.msg;
        } catch (const std::exception &e) {
            s = std::string("error ") + e.what();
        }
        char hd[80];
        snprintf(hd, sizeof hd, "{\"pc\": \"0x%x\", \"word\": \"0x%08x\", \"ok\": %s, ", pc, w, ok ? "true" : "false");
        out += hd + std::string(ok ? "\"c\": " : "\"why\": ") + js(s) + "}\n";
    }
    fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}
