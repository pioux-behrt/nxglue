// Generate C for a whole NSO module: the driver (port of guestlifter/gen.py). SPDX-License-Identifier: MIT.
// guest-lifter's own code, first written as a port of our retired gen.py. Layout and idioms follow LASRecomp's
// runtime/gen/module.cpp (read for structure; MIT, Peiikai); no text of it is copied.
//
// Scope (P1 research/gen-cpp-p1-20261120.md, P2a gen-cpp-p2a-20261121.md): the --regs mem form, names (--guest-syms,
// names.cpp), --regs lazy|strict with --vlocal and --ipa-masks (reglocal.cpp). Not ported yet and refused with an
// error: --llm-names, --hot-list. --nce-table writes <name>_nce.c (the NCE site table). --libsig-names TSV (opt-in, names.cpp): open-source library names from a local libsig TSV. --decisions FILE: the analysis decisions as data. --regcall plan: the register-call analysis (stage A, emits nothing new; reglocal.cpp regcall_plan). The port's instruction patches come as
// data (--patches game_patches.tsv, patches.cpp = guestlifter/patchdata.py); with none, gen.py's empty stub table.
// A change that is meant to keep the generated C must keep it byte for byte: glgen's own output is the oracle (tools/glgen-corpus.sh: base vs tip, every output file compared).
#include "expected.hpp"
#include "gen_parts.hpp"
#include "jtemu.hpp"
#include "a64/decode.hpp"
#include "ir/inst.hpp"

#include <algorithm>
#include <cctype>
#include <strings.h>
#include <chrono>
#include <sys/resource.h>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <map>
#include <memory>
#include <functional>
#include <atomic>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace glgen {

namespace {

const uint64_t SCRATCH_MEM = 0x7300000000ull;

struct Opts {
    std::string name, nso, outdir;
    uint64_t base = 0;
    std::vector<std::string> hle, hle_keep;  // (both repeatable: the lists are joined)
    std::string prune, prune_keep;
    long chunk = 1500, chunk_bytes = 1500000, big_fn = 100000, limit = 0, cold_lines = 0, cold_split = 0;
    std::string cuts = "stable";  // (--cuts stable|size: stable = content-defined chunk cuts, the default; size = cut by size only, see the chunk loop)
    std::string cold_keep;
    std::vector<std::string> patches;  // (--patches, repeatable)
    bool no_patches = false;
    long jobs = 1;
    std::string regs = "mem", preempt = "entry";
    bool vlocal = false, ipa_masks = false, fnprof = false;
    long ret_regs = 8;
    std::string simd;
    bool guest_syms = true;
    std::string llm_names, libsig_names;
    bool mod0_seeds = false;
    long adr_window = 48, jt_window = 64;
    bool adr_table = true;
    std::string hot_list, decisions, census;
    bool nce_table = false;
    std::string ipa_masks_drop;
    std::string excl = "exact";  // (R6) --excl exact|idiom
    std::string fp_exact = "exact", fp_list;  // (--fp-exact, --fp-list: owner 11-28; simd.h FPCR_RX)
    bool fp_count = false;                     // (--fp-count: GL_FP_COUNT fix-up counters)
    // (regcall stage A, research/lift-regcall-20261202.md 10) --regcall off|plan: plan = the analysis only (stderr +
    // --decisions); the generated C is the same as off. c|check (emission) come with stage B and are refused here.
    std::string regcall = "off", regcall_abi = "trust";
    std::string regcall_exact, regcall_only, regcall_skip, regcall_weights;  // (address lists; weights: fnprof "addr count")
};

[[noreturn]] void die(const std::string &msg) { throw GenError(msg); }

// ------------------------------------------------------------ text helpers



// gen.sanitize: 'hle_' + every character outside [A-Za-z0-9_] as '_' (a UTF-8 sequence is one character, as in Python)
std::string sanitize(const std::string &sym) {
    std::string s = "hle_";
    for (unsigned char ch : sym) {
        if (isalnum(ch) || ch == '_') s += (char)ch;
        else if ((ch & 0xC0) != 0x80) s += '_';
    }
    return s;
}

bool is_word(char c) { return isalnum((unsigned char)c) || c == '_'; }

// gen.FN_REF.findall: \bf_(?:[A-Za-z0-9_]*__)?([0-9a-f]+)\(c\) -> the addresses
void fn_refs(const std::string &l, std::vector<uint64_t> &out) {
    if (l.find("(c)") == std::string::npos) return;  // (no match possible without it)
    size_t n = l.size();
    for (size_t i = 0; i + 2 < n; i++) {
        if (l[i] != 'f' || l[i + 1] != '_' || (i && is_word(l[i - 1]))) continue;
        size_t j = i;
        while (j < n && is_word(l[j])) j++;
        if (l.compare(j, 3, "(c)") != 0) {
            i = j;
            continue;
        }
        std::string run = l.substr(i + 2, j - i - 2);
        auto ishex = [](const std::string &s) {
            if (s.empty()) return false;
            for (char c : s)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            return true;
        };
        std::string hex;
        size_t p = run.rfind("__");
        if (p != std::string::npos && ishex(run.substr(p + 2))) hex = run.substr(p + 2);
        else if (ishex(run)) hex = run;
        if (!hex.empty() && hex.size() <= 16) out.push_back(strtoull(hex.c_str(), nullptr, 16));
        i = j;
    }
}

bool file_exists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

void remove_if_exists(const std::string &p) {
    if (file_exists(p)) unlink(p.c_str());
}

std::string strip(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// {l.strip() for l in open(p) if l.strip() and not l.startswith('#')}
std::set<std::string> read_names(const std::string &p) {
    std::set<std::string> out;
    std::ifstream f(p);
    if (!f) die("cannot open " + p);
    std::string l;
    while (std::getline(f, l)) {
        std::string s = strip(l);
        if (!s.empty() && !(l.size() && l[0] == '#')) out.insert(s);
    }
    return out;
}

void sort_unique(std::vector<uint64_t> &v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

bool has(const std::vector<uint64_t> &sorted, uint64_t a) { return std::binary_search(sorted.begin(), sorted.end(), a); }

// ------------------------------------------------------------ the module (gen.Module)

struct ScanResult {
    std::vector<uint64_t> labels, ext;  // sorted, unique
    std::map<uint64_t, Table> tables;
};

struct Brief {
    Kind kind;
    bool lifted = false;
    uint64_t target = 0;
};

struct Counter {
    std::vector<std::pair<std::string, long>> v;  // (insertion order, as a Python Counter prints)
    void add(const std::string &k, long n = 1) {
        for (auto &p : v)
            if (p.first == k) {
                p.second += n;
                return;
            }
        v.push_back({k, n});
    }
    long get(const std::string &k) const {
        for (auto &p : v)
            if (p.first == k) return p.second;
        return 0;
    }
    std::string text() const {
        std::string s = "{";
        for (size_t i = 0; i < v.size(); i++) s += (i ? ", '" : "'") + v[i].first + "': " + std::to_string(v[i].second);
        return s + "}";
    }
};

FILE *JT_LOG = nullptr;
bool TIMES = false;
double now();
void phase(const char *what, double t0) {
    if (!TIMES) return;
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);  // (peak RSS so far, KiB on Linux: boards without GNU time read it here)
    fprintf(stderr, "glgen-cpp: time %s %.2fs maxrss %ld KiB\n", what, now() - t0, (long)ru.ru_maxrss);
}

struct Module {
    std::string name;
    Nso nso;
    uint64_t base, lo, hi;
    std::vector<uint32_t> words;
    Lifter lifter;  // (stateless: lift() is const and safe from several emit threads)
    std::set<uint64_t> hle_keep;
    std::vector<Brief> cache;
    Counter stats;
    std::unique_ptr<Emu> mu;
    bool mod0_seeds = false;
    long jt_window = 64;
    std::set<uint64_t> jt_suspect;
    bool jt_far = false;
    // --regs lazy|strict (reglocal.cpp)
    std::string regs;                    // (m.regs: '' = the Cpu-struct form)
    std::set<uint64_t> nonabi;
    RlModule rl;
    RlOpts rlo;
    PatchTable patches;  // (self.patches: this build's hand-written instruction replacements)
    const IpaMap *ipa = nullptr;         // (reglocal.IPA)
    // the block IR of every local function (lifter S3.1: built once in the nonabi pass and read by the IPA, the regcall
    // plan and the emit; emit_function frees each one after its function is written). Emit threads touch only their own
    // function's entry and never add or remove one.
    mutable std::unordered_map<uint64_t, std::unique_ptr<ir::Func>> funcs;
    // --excl idiom (R6, research/lift-overhead-20261127.md 3.2; default exact): matched LDXR..STXR retry loops, start ->
    // words (3 swap, 4 read-modify-write); their other words: 1 = no code, 2 = the CBNZ, never taken
    std::map<uint64_t, int> excl_loops, excl_inner;

    Module(const std::string &name, const std::string &path, uint64_t base, const std::string &simd,
           const PatchesByBuild &by_build)
        : name(name), nso(path), base(base), lifter(base, simd) {
        lo = base + nso.text.first;
        hi = base + nso.text.first + nso.text.second;
        size_t n = nso.text.second / 4;
        words.resize(n);
        memcpy(words.data(), &nso.image[nso.text.first], n * 4);
        cache.resize(n);
        rl.lift = [this](uint64_t a) { return lift(a, CWriter::local()); };
        rl.text = TextView{lo, hi, &words};
        rl.simd_c = lifter.simd_c();
        // hand-written instruction replacements by address, per main build (other modules and unknown builds are
        // lifted unpatched)
        auto pb = by_build.find(nso.build_id.substr(0, 16));
        if (pb != by_build.end()) patches = pb->second;
        fprintf(stderr, "%s: build %s, %zu patches\n", name.c_str(), nso.build_id.substr(0, 16).c_str(), patches.size());
    }

    // loose words at base (glgen lift-block: one synthetic function, no NSO, no patches)
    Module(const std::vector<uint32_t> &w, uint64_t base, const std::string &simd)
        : name("t0"), base(base), lo(base), hi(base + 4 * w.size()), words(w), lifter(base, simd) {
        cache.resize(w.size());
        rl.lift = [this](uint64_t a) { return lift(a, CWriter::local()); };
        rl.text = TextView{lo, hi, &words};
        rl.simd_c = lifter.simd_c();
    }

    bool in_text(uint64_t a) const { return lo <= a && a < hi && a % 4 == 0; }
    uint32_t word(uint64_t a) const {
        if (a < lo || a >= hi) die("IndexError: word outside the text");
        return words[(a - lo) / 4];
    }
    // self.word(a) as Python indexes the tuple: a negative index counts from the end (_far_guard_suspect can look
    // before the text's first word)
    uint32_t word_py(uint64_t a) const {
        int64_t i = (int64_t)(a - lo);
        i = i >= 0 ? i / 4 : -((-i + 3) / 4);
        if (i < 0) i += (int64_t)words.size();
        if (i < 0 || i >= (int64_t)words.size()) die("IndexError: tuple index out of range");
        return words[(size_t)i];
    }

    // R6 shape matcher: the words at a form `LDXR Rt,[Xn]; OP Rd,Rt,<operand>; STXR Ws,Rd,[Xn]; CBNZ Ws,a` (OP one of
    // ADD/SUB immediate or shifted register, AND/ORR/EOR immediate or shifted register, no flags; sf = the access is 64
    // bits) or `LDXR Rt,[Xn]; STXR Ws,Rv,[Xn]; CBNZ Ws,a` (swap). Any acquire/release form (the host atomic is SEQ_CST,
    // as the CAS of the exact path is). Registers: Rt, Rd, Ws, Rv not 31; Xn not written in the loop; Ws differs from
    // Rt, Rd, Rv, Xn; the operand register is not Rt or Ws. 0: no match, else the loop's words.
    int excl_match(uint64_t a) const {
        using namespace ir;
        if (!in_text(a) || !in_text(a + 8)) return 0;
        Inst ld = a64::decode(word(a), a);
        if (ld.op != Op::Excl || ld.sub != Ldx) return 0;
        int size = ld.size, rt = ld.rd.n, rn = ld.rn.n;
        if (rt == 31 || rt == rn) return 0;
        Inst st = a64::decode(word(a + 4), a + 4);
        int len = 3;
        if (!(st.op == Op::Excl && st.sub == Stx)) {
            if (!in_text(a + 12)) return 0;
            Inst o = a64::decode(word(a + 4), a + 4);
            int rd = o.rd.n, sf = size == 3;
            if (o.sf != sf || o.setflags || rd == 31 || rd == rn || o.rn.n != rt) return 0;
            bool ok = false;
            if (o.op == Op::AddImm || o.op == Op::LogicImm) ok = o.op == Op::AddImm || o.sub <= 2;
            else if (o.op == Op::AddReg) ok = o.rm.n != rt && o.rm.n != 31;
            else if (o.op == Op::Logic) ok = o.sub <= 2 && !o.ext && o.rm.n != rt && o.rm.n != 31;
            if (!ok) return 0;
            st = a64::decode(word(a + 8), a + 8);
            if (!(st.op == Op::Excl && st.sub == Stx) || st.rd.n != rd) return 0;
            if ((o.op == Op::AddReg || o.op == Op::Logic) && o.rm.n == st.rm.n) return 0;
            len = 4;
        }
        int rs = st.rm.n, rv = st.rd.n;
        if (st.size != size || st.rn.n != rn || rs == 31 || rs == rt || rs == rv || rs == rn || (len == 3 && rv == rt))
            return 0;
        if (len == 3 && rv == 31) return 0;
        Inst br = a64::decode(word(a + 4 * (len - 1)), a + 4 * (len - 1));
        if (br.op != Op::Cbz || !br.ext || br.rd.n != rs || br.imm != a) return 0;
        return len;
    }
    // the matched loop as one host atomic: the registers end as the loop leaves them (Rt the value loaded, then OP's
    // own text for Rd, Ws = 0); excl_addr / excl_val are not touched (the relaxation's mask)
    Insn excl_fused(uint64_t a, int len, const CWriter &cw) const {
        using namespace ir;
        Inst ld = a64::decode(word(a), a);
        std::string T = "uint" + std::to_string(8 << ld.size) + "_t";
        std::string p = "(" + T + " *)(uintptr_t)" + cw.XS(ld.rn.n);
        std::string s = "{ " + T + " o_ = ";
        Inst st = a64::decode(word(a + 4 * (len - 2)), a + 4 * (len - 2));
        if (len == 3) {
            s += "__atomic_exchange_n(" + p + ", (" + T + ")" + cw.X(st.rd.n) + ", __ATOMIC_SEQ_CST); " +
                 cw.set_reg(1, ld.rd.n, "(uint64_t)o_");
        } else {
            Inst o = a64::decode(word(a + 4), a + 4);
            std::string fn, b;
            if (o.op == Op::AddImm || o.op == Op::AddReg) fn = o.sub ? "sub" : "add";
            else fn = o.sub == 0 ? "and" : o.sub == 1 ? "or" : "xor";
            if (o.op == Op::AddImm || o.op == Op::LogicImm) b = hx(o.imm);
            else b = shift_expr(o.sf, cw.R(o.sf, o.rm.n), o.shift_kind, o.shift_amt);
            Insn op = lifter.lift(word(a + 4), a + 4, cw);
            s += "__atomic_fetch_" + fn + "(" + p + ", (" + T + ")(" + b + "), __ATOMIC_SEQ_CST); " +
                 cw.set_reg(1, ld.rd.n, "(uint64_t)o_") + " " + op.code;
        }
        s += " " + cw.set_reg(0, st.rm.n, "0") + " }  /* excl=idiom: the LDXR/STXR loop " + hx(a) + " as one atomic */";
        return Insn::op(s);
    }

    // gen.Module.lift (full text: emit), its registers in cw's form
    Insn lift(uint64_t a, const CWriter &cw = CWriter::mem()) const {
        if (!excl_loops.empty()) {
            auto f = excl_loops.find(a);
            if (f != excl_loops.end()) return excl_fused(a, f->second, cw);
            auto g = excl_inner.find(a);
            if (g != excl_inner.end()) {
                if (g->second == 1) return Insn::op("/* excl=idiom: in the fused loop */");
                Insn i = lifter.lift(word(a), a, cw);
                i.cond = "0";  // (the CBNZ: the fused atomic never fails, so the retry edge is never taken)
                return i;
            }
        }
        try {
            return lifter.lift(word(a), a, cw);
        } catch (const Unsupported &e) {
            return Insn::trap("rt_udf(c, " + hx(a) + "); /* " + e.what() + " */");
        }
    }
    // gen.Module.lift, kind and integer target only, cached (the scan asks again and again)
    const Brief &brief(uint64_t a) {
        Brief &b = cache[(a - lo) / 4];
        if (!b.lifted) {
            try {
                Insn i = lifter.lift(word(a), a);
                b.kind = i.kind, b.target = i.target;
            } catch (const Unsupported &) {
                stats.add("unsupported");
                b.kind = Kind::trap, b.target = 0;
            }
            b.lifted = true;
        }
        return b;
    }
    Kind kind(uint64_t a) { return brief(a).kind; }

    std::vector<uint64_t> boundaries();
    Emu &emu();
    bool jump_table(uint64_t br_pc, uint64_t entry, uint64_t end, std::vector<uint64_t> &out);
    bool far_guard_suspect(uint64_t br_pc, const std::vector<uint64_t> &targets);
    std::vector<int> index_regs(uint64_t start, uint64_t at, int idx);
    void set_index(Emu &m, const std::vector<int> &regs, uint64_t i);
    bool emulate_table(uint64_t br_pc, uint64_t entry, uint64_t end, uint64_t start, int idx, long count,
                       uint64_t set_at, std::vector<uint64_t> &out);
    bool jump_table_taken(uint64_t br_pc, uint64_t entry, uint64_t end, std::vector<uint64_t> &out);
    bool jump_table_fallthrough(uint64_t br_pc, uint64_t entry, uint64_t end, std::vector<uint64_t> &out);
    bool computed_target(uint64_t br_pc, uint64_t entry);
    ScanResult scan(uint64_t entry, uint64_t end);
    std::vector<std::string> emit_function(uint64_t entry, uint64_t end, const std::vector<uint64_t> &labels,
                                           const std::map<uint64_t, Table> &tables,
                                           const std::map<uint64_t, std::string> &hle, std::vector<uint64_t> &refs_out,
                                           int &nbase, RlStats &rst, bool force_mem = false) const;
    // gen.Module.is_local: emit_function writes this (non-HLE) function in register-local form
    bool is_local(uint64_t entry, uint64_t end, const std::map<uint64_t, Table> &tables) const {
        return !regs.empty() && !nonabi.count(entry) && tables.empty() && !patched(entry, end);
    }
    // any(a in self.patches for a in range(entry, end, 4))
    bool patched(uint64_t entry, uint64_t end) const {
        for (auto it = patches.lower_bound(entry); it != patches.end() && it->first < end; ++it)
            if ((it->first - entry) % 4 == 0) return true;
        return false;
    }
};

inline bool is_kind(Kind k, std::initializer_list<Kind> ks) {
    for (Kind x : ks)
        if (k == x) return true;
    return false;
}

std::vector<uint64_t> Module::boundaries() {
    Nso &n = nso;
    uint64_t b = base;
    std::vector<uint64_t> starts;
    for (int64_t a : eh_frame_functions(n)) starts.push_back(b + (uint64_t)a);
    for (auto &s : n.syms)
        if (s.shndx && (s.info & 0xF) == 2) starts.push_back(b + s.value);
    // A RELATIVE addend inside the module header (the MOD0 offset word and the MOD0 block) is a data pointer to the
    // module start, not code (a retail module start, re-implemented in gen.py)
    size_t ilen = std::min<size_t>(0x40, n.image.size());
    uint64_t mod0 = n.image.size() >= 8 ? n.u32(4) : 0;
    int64_t hdr_end = (mod0 + 4 <= ilen && memcmp(&n.image[mod0], "MOD0", 4) == 0) ? (int64_t)mod0 + 0x1C : 0;
    if (mod0_seeds) hdr_end = 0;
    for (auto &r : n.relocs)
        if (r.type == R_AARCH64_RELATIVE && r.add >= hdr_end) starts.push_back(b + (uint64_t)r.add);
    std::vector<uint64_t> out;
    for (uint64_t a : starts)
        if (in_text(a)) out.push_back(a);
    sort_unique(out);
    return out;
}

// ------------------------------------------------------------ jump tables

Emu &Module::emu() {
    if (!mu) {
        mu.reset(new Emu(true));  // (unmapped reads map a zero page: run-time pointer windows)
        mu->mem_map(base, nso.image.size());
        mu->mem_write(base, nso.image.data(), nso.image.size());
        mu->mem_map(SCRATCH_MEM, 0x100000);
        mu->reg_write(Emu::CPACR_EL1, 0x300000);
    }
    return *mu;
}

// gen.Module.jump_table: resolve `br xN` targets from a bounds-checked jump table (false: None)
bool Module::jump_table(uint64_t br_pc, uint64_t entry, uint64_t end, std::vector<uint64_t> &r) {
    jt_far = false;
    bool ok = jump_table_fallthrough(br_pc, entry, end, r);
    if (ok && jt_far && far_guard_suspect(br_pc, r)) {
        jt_suspect.insert(br_pc);
        stats.add("jt_far_suspect");
        if (JT_LOG) fprintf(JT_LOG, "%llx suspect-far-guard\n", (unsigned long long)br_pc);
        return false;
    }
    if (!ok) ok = jump_table_taken(br_pc, entry, end, r);
    if (JT_LOG) {
        fprintf(JT_LOG, "%llx ", (unsigned long long)br_pc);
        if (ok && !r.empty()) {
            for (size_t i = 0; i < r.size(); i++) fprintf(JT_LOG, i ? " %llx" : "%llx", (unsigned long long)r[i]);
            fputc('\n', JT_LOG);
        } else {
            fputs("-\n", JT_LOG);
        }
    }
    return ok;
}

bool Module::far_guard_suspect(uint64_t br_pc, const std::vector<uint64_t> &targets) {
    if (targets.size() <= 1) return true;
    // the compare register of the guard: re-find guard + cmp as _jump_table_fallthrough did
    int64_t a = (int64_t)br_pc - 4;
    bool found = false;
    while (a >= 0 && (int64_t)br_pc - a <= 4 * jt_window) {
        uint32_t w = word_py((uint64_t)a);
        if ((w & 0xFF000010) == 0x54000000 && (bits(w, 0, 4) == 8 || bits(w, 0, 4) == 2)) {
            found = true;
            break;
        }
        a -= 4;
    }
    if (!found) return false;
    int64_t guard = a;
    int64_t c = guard - 4;
    int idx = -1;
    while (c >= 0 && guard - c <= 4 * 8) {
        uint32_t w = word_py((uint64_t)c);
        if ((w & 0x7F80001F) == 0x7100001F) {
            idx = (int)bits(w, 5, 5);
            break;
        }
        c -= 4;
    }
    if (idx < 0) return false;
    for (int64_t p = guard + 4; p < (int64_t)br_pc; p += 4) {
        uint32_t w = word_py((uint64_t)p);
        if ((int)bits(w, 5, 5) == idx || (int)bits(w, 16, 5) == idx) return false;
    }
    return true;
}

// gen.Module._index_regs
std::vector<int> Module::index_regs(uint64_t start, uint64_t at, int idx) {
    auto copy_src = [](uint32_t w) -> int {
        if ((w & 0x7F800000) == 0x12000000) return (int)bits(w, 5, 5);   // AND (imm)
        if ((w & 0x7FE0FFE0) == 0x2A0003E0) return (int)bits(w, 16, 5);  // MOV (ORR with zr)
        if ((w & 0x7F800000) == 0x53000000 || (w & 0x7F800000) == 0x13000000) return (int)bits(w, 5, 5);  // UBFM/SBFM
        return -1;
    };
    std::set<int> regs = {idx};
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint64_t a = start; a < at; a += 4) {
            uint32_t w = word(a);
            int rd = (int)(w & 31), src = copy_src(w);
            if (src < 0 || src >= 31 || rd >= 31) continue;
            int xy[2][2] = {{rd, src}, {src, rd}};
            for (auto &p : xy)
                if (regs.count(p[0]) && !regs.count(p[1])) {
                    regs.insert(p[1]);
                    changed = true;
                }
        }
    }
    return std::vector<int>(regs.begin(), regs.end());
}

void Module::set_index(Emu &m, const std::vector<int> &regs, uint64_t i) {
    for (int r : regs) m.reg_write(r < 29 ? Emu::X0 + r : Emu::X29, i);
}

static bool step_to(Emu &m, uint64_t frm, uint64_t to) {
    uint64_t pc = frm;
    for (int k = 0; k < 64; k++) {
        if (pc == to) return true;
        m.emu_start(pc, 0, 1);
        pc = m.reg_read(Emu::PC);
    }
    return false;
}

static int rn_reg(int rn) { return rn < 29 ? Emu::X0 + rn : (rn == 29 ? Emu::X29 : Emu::X30); }

// gen.Module._emulate_table: run start..br for each index value (set at address set_at), collect targets
bool Module::emulate_table(uint64_t br_pc, uint64_t entry, uint64_t end, uint64_t start, int idx, long count,
                           uint64_t set_at, std::vector<uint64_t> &out) {
    Emu &m = emu();
    int rn = (int)bits(word(br_pc), 5, 5);
    std::vector<uint64_t> targets;
    try {
        for (long i = 0; i < count; i++) {
            for (int r = 0; r < 29; r++) m.reg_write(Emu::X0 + r, SCRATCH_MEM + 0x80000);
            m.reg_write(Emu::SP, SCRATCH_MEM + 0x80000);
            for (uint64_t a2 = entry; a2 < start; a2 += 4) {
                uint32_t w2 = word(a2);
                if ((w2 & 0x1F000000) == 0x10000000 || (w2 & 0xFF800000) == 0x91000000) m.emu_start(a2, 0, 1);
            }
            if (set_at != start && !step_to(m, start, set_at)) return false;
            set_index(m, {idx}, (uint64_t)i);
            if (!step_to(m, set_at, br_pc)) return false;
            uint64_t t = m.reg_read(rn_reg(rn));
            if (!(entry <= t && t < end) || t % 4) return false;
            targets.push_back(t);
        }
    } catch (const EmuError &e) {
        if (JT_LOG) fprintf(JT_LOG, "#err %llx %s\n", (unsigned long long)br_pc, e.what());
        return false;
    }
    sort_unique(targets);
    out = targets;
    return true;
}

// gen.Module._jump_table_taken: cmp idx, #N ; b.ls/b.lo table ... table: <address math> ; br
bool Module::jump_table_taken(uint64_t br_pc, uint64_t entry, uint64_t end, std::vector<uint64_t> &out) {
    uint64_t s = br_pc;  // start of the block holding the br
    while (s - 4 >= entry && br_pc - (s - 4) <= 4 * 12 && is_kind(kind(s - 4), {Kind::op, Kind::asm_})) s -= 4;
    for (uint64_t g = entry; g < end; g += 4) {
        uint32_t w = word(g);
        if ((w & 0xFF000010) != 0x54000000 || (bits(w, 0, 4) != 9 && bits(w, 0, 4) != 3)) continue;
        uint64_t t = g + (uint64_t)(sext(bits(w, 5, 19), 19) * 4);
        if (t != s) continue;
        uint32_t cw = g - 4 >= entry ? word(g - 4) : 0;
        if ((cw & 0x7F80001F) != 0x7100001F || bits(cw, 22, 1)) continue;
        long limit = (long)bits(cw, 10, 12);
        long count = bits(w, 0, 4) == 9 ? limit + 1 : limit;
        if (count <= 0 || count > 4096) continue;
        return emulate_table(br_pc, entry, end, s, (int)bits(cw, 5, 5), count, s, out);
    }
    return false;
}

bool Module::jump_table_fallthrough(uint64_t br_pc, uint64_t entry, uint64_t end, std::vector<uint64_t> &out) {
    int rn = (int)bits(word(br_pc), 5, 5);
    // find the guarding b.hi / b.hs and its cmp, scanning backwards (window jt_window)
    uint64_t a = br_pc - 4;
    bool has_guard = false, has_cmp = false;
    uint64_t guard = 0, cmp = 0;
    while (a >= entry && br_pc - a <= (uint64_t)(4 * jt_window)) {
        uint32_t w = word(a);
        if ((w & 0xFF000010) == 0x54000000 && (bits(w, 0, 4) == 8 || bits(w, 0, 4) == 2)) {
            guard = a, has_guard = true;
            jt_far = br_pc - a > 4 * 16;
            break;
        }
        if (is_kind(kind(a), {Kind::b, Kind::bl, Kind::blr, Kind::br, Kind::ret, Kind::trap})) return false;
        a -= 4;
    }
    if (!has_guard) return false;
    a = guard - 4;
    while (a >= entry && guard - a <= 4 * 8) {
        uint32_t w = word(a);
        if ((w & 0x7F80001F) == 0x7100001F) {  // SUBS (imm) with Rd = zr, i.e. CMP #imm
            cmp = a, has_cmp = true;
            break;
        }
        // (op or asm_: with --simd asm an FP/SIMD load between the cmp and its guard is Kind::asm_; refusing it made the
        // a64 lift miss tables the x86 lift resolves, and the br then left the function through GL_IC_TAIL)
        if (!is_kind(kind(a), {Kind::op, Kind::asm_})) return false;
        a -= 4;
    }
    if (!has_cmp) return false;
    uint32_t w = word(cmp);
    if (bits(w, 22, 1)) return false;
    long limit = (long)bits(w, 10, 12);
    long count = bits(word(guard), 0, 4) == 8 ? limit + 1 : limit;
    if (count <= 0 || count > 4096) return false;
    int idx = (int)bits(w, 5, 5);
    // window start: back from cmp to the first control-flow instruction
    uint64_t start = cmp;
    while (start - 4 >= entry && cmp - (start - 4) <= 4 * 12 && is_kind(kind(start - 4), {Kind::op, Kind::asm_})) start -= 4;
    std::vector<int> idx_regs = index_regs(start, cmp, idx);
    Emu &m = emu();
    std::vector<uint64_t> targets;
    try {
        for (long i = 0; i < count; i++) {
            for (int r = 0; r < 29; r++) m.reg_write(Emu::X0 + r, SCRATCH_MEM + 0x80000);
            m.reg_write(Emu::SP, SCRATCH_MEM + 0x80000);
            // replay address materialization (ADRP/ADR/ADD-imm) from the function entry
            for (uint64_t a2 = entry; a2 < start; a2 += 4) {
                uint32_t w2 = word(a2);
                if ((w2 & 0x1F000000) == 0x10000000 || (w2 & 0xFF800000) == 0x91000000) m.emu_start(a2, 0, 1);
            }
            if (!step_to(m, start, cmp)) return false;
            set_index(m, idx_regs, (uint64_t)i);
            if (!step_to(m, cmp, br_pc)) return false;
            uint64_t t = m.reg_read(rn_reg(rn));
            if (!(entry <= t && t < end) || t % 4) return false;
            targets.push_back(t);
        }
    } catch (const EmuError &e) {
        if (JT_LOG) fprintf(JT_LOG, "#err %llx %s\n", (unsigned long long)br_pc, e.what());
        return false;
    }
    sort_unique(targets);
    out = targets;
    return true;
}

// ------------------------------------------------------------ functions

// gen.Module.computed_target: the br register comes from address arithmetic (a table) rather than a load
bool Module::computed_target(uint64_t br_pc, uint64_t entry) {
    int rn = (int)bits(word(br_pc), 5, 5);
    uint64_t a = br_pc - 4;
    while (a >= entry && br_pc - a <= 4 * 16) {
        uint32_t w = word(a);
        if (!is_kind(kind(a), {Kind::op, Kind::asm_})) return false;
        if ((int)(w & 31) == rn) {
            if ((w & 0x1F000000) == 0x0B000000) return true;  // ADD/SUB (shifted or extended register)
            if ((w & 0x9F000000) == 0x10000000) return true;  // ADR
            return false;
        }
        a -= 4;
    }
    return false;
}

// gen.Module.scan: labels and external entries referenced by a function
ScanResult Module::scan(uint64_t entry, uint64_t end) {
    ScanResult r;
    r.labels.push_back(entry);
    bool terminated = false;
    for (uint64_t a = entry; a < end; a += 4) {
        Brief ins = brief(a);
        if (ins.kind == Kind::b || ins.kind == Kind::bcond) {
            uint64_t t = ins.target;
            if (entry <= t && t < end) r.labels.push_back(t);
            else if (in_text(t)) r.ext.push_back(t);
        } else if (ins.kind == Kind::bl) {
            if (in_text(ins.target)) r.ext.push_back(ins.target);
        } else if (ins.kind == Kind::br) {
            std::vector<uint64_t> jt;
            if (jump_table(a, entry, end, jt) && !jt.empty()) {
                r.labels.insert(r.labels.end(), jt.begin(), jt.end());
                r.tables[a].targets = jt;
                stats.add("jumptables");
            } else if (jt_suspect.count(a) || computed_target(a, entry)) {
                r.tables[a].all = true;  // unresolved table jump: allow jumping to any instruction of the function
                stats.add("br_all_labels");
            } else {
                stats.add("br_dispatch");
            }
        }
        terminated = is_kind(ins.kind, {Kind::b, Kind::br, Kind::ret, Kind::trap});
    }
    if (!terminated && end < hi) r.ext.push_back(end);
    sort_unique(r.labels);
    sort_unique(r.ext);
    return r;
}

// gen.PATCH_GOTO.findall (\bgoto L_([0-9a-f]+);): the targets of a patch's jumps. [0-9a-f]+ then ';': a hex digit
// is no ';', so backtracking cannot change a match; the run of digits is maximal.
std::vector<uint64_t> patch_gotos(const std::string &t) {
    std::vector<uint64_t> out;
    size_t p = 0;
    while ((p = t.find("goto L_", p)) != std::string::npos) {
        size_t q = p + 7, d = q;
        while (d < t.size() && ((t[d] >= '0' && t[d] <= '9') || (t[d] >= 'a' && t[d] <= 'f'))) d++;
        if ((p == 0 || !py_word((unsigned char)t[p - 1])) && d > q && d < t.size() && t[d] == ';') {
            if (d - q > 16) die("patch: a goto label of more than 64 bits");
            out.push_back(strtoull(t.substr(q, d - q).c_str(), nullptr, 16));
            p = d + 1;
        } else {
            p++;
        }
    }
    return out;
}

// gen.Module.emit_function (the baseline, Cpu-struct form)
std::vector<std::string> Module::emit_function(uint64_t entry, uint64_t end, const std::vector<uint64_t> &labels_in,
                                               const std::map<uint64_t, Table> &tables,
                                               const std::map<uint64_t, std::string> &hle,
                                               std::vector<uint64_t> &refs_out, int &nbase, RlStats &rst,
                                               bool force_mem) const {
    std::vector<std::string> out = {"void " + fname(entry) + "(Cpu *c) {"};
    auto h = hle.find(entry);
    if (h != hle.end()) {
        out.push_back("    " + sanitize(h->second) + "(c);");
        out.push_back("}");
        if (hle_keep.count(entry)) {  // (--hle-keep, CONTRACTS r9: the lifted body too, as hle_<symbol>__lifted)
            std::vector<std::string> twin = emit_function(entry, end, labels_in, tables, {}, refs_out, nbase, rst, true);
            out.push_back("void " + sanitize(h->second) + "__lifted(Cpu *c) {");
            out.insert(out.end(), twin.begin() + 1, twin.end());
        }
        return out;
    }
    // --regs lazy|strict (reglocal.cpp): guest registers as C locals. Stay in the Cpu struct: fragments and functions
    // that break AAPCS64 (nonabi), functions with a jump table, and functions holding a hand-written patch
    if (!force_mem && is_local(entry, end, tables)) {
        auto it = funcs.find(entry);
        if (it == funcs.end() || !it->second) {  // (no Func kept for it: lift-block, or written once already)
            const ir::Func f = ir::build_func(rl, rlo, entry, end, tables);
            return rl_emit(rl, rlo, f, labels_in, tables, regs == "strict", nonabi, ipa, refs_out, rst);
        }
        std::vector<std::string> r = rl_emit(rl, rlo, *it->second, labels_in, tables, regs == "strict", nonabi, ipa, refs_out, rst);
        it->second.reset();
        return r;
    }
    nbase++;
    out.push_back("    FN_ENTER(" + hx(entry) + ");");
    std::vector<AsmInsn> batch;
    AsmScratch scratch;  // (the batch's scratch registers: whether the next instruction still fits)
    std::vector<uint64_t> refs;
    auto flush = [&]() {
        if (!batch.empty()) {
            std::vector<const AsmInsn *> p;
            for (auto &b : batch) p.push_back(&b);
            out.push_back("    " + emit_asm_batch(p));
            batch.clear();
        }
        scratch = {};
    };
    auto jump = [&](uint64_t t) -> std::string {
        if (entry <= t && t < end) return "goto L_" + hexs(t) + ";";
        if (!in_text(t)) return "c->pc = " + hx(t) + "; __attribute__((musttail)) return rt_dispatch(c);";
        refs.push_back(t);
        return "__attribute__((musttail)) return " + fname(t) + "(c);";
    };
    // Functions with jump tables also get the all-instruction fallback
    bool all_labels = !tables.empty();
    const std::vector<uint64_t> *labels = &labels_in;
    std::vector<uint64_t> every;
    if (all_labels) {
        for (uint64_t a = entry; a < end; a += 4) every.push_back(a);
        labels = &every;
    }
    // a hand-written patch may jump within its function (`goto L_<addr>;`): those targets need their labels. Each
    // patch is applied once; its text is kept.
    std::map<uint64_t, std::string> texts;
    std::vector<uint64_t> with_goto;
    if (patched(entry, end)) {
        for (auto it = patches.lower_bound(entry); it != patches.end() && it->first < end; ++it) {
            if ((it->first - entry) % 4) continue;
            uint64_t pa = it->first;
            texts[pa] = apply_patch(it->second, pa, [this](uint64_t x) { return word(x); },
                                    [this](uint64_t x) { return lift(x); });
        }
        std::vector<uint64_t> extra;
        for (auto &kv : texts)
            for (uint64_t t : patch_gotos(kv.second)) {
                if (!(entry <= t && t < end))
                    die("patch 0x" + hexs(kv.first) + ": goto 0x" + hexs(t) + " is outside its function 0x" +
                        hexs(entry) + "..0x" + hexs(end));
                extra.push_back(t);
            }
        if (!extra.empty()) {
            with_goto = *labels;
            with_goto.insert(with_goto.end(), extra.begin(), extra.end());
            std::sort(with_goto.begin(), with_goto.end());
            with_goto.erase(std::unique(with_goto.begin(), with_goto.end()), with_goto.end());
            labels = &with_goto;
        }
    }
    enum { L_NONE = -1 };
    int last = L_NONE;
    for (uint64_t a = entry; a < end; a += 4) {
        Insn ins = lift(a);
        if (has(*labels, a)) {
            flush();
            out.push_back("L_" + hexs(a) + ":;");
        }
        auto pt = texts.find(a);
        if (pt != texts.end()) {  // hand-written replacement for one instruction
            flush();
            out.push_back("    " + pt->second);
            last = (int)Kind::op;
            continue;
        }
        // L2a dead tails: no label, after a b / br / ret / trap: nothing reaches it (every jump target has a label;
        // all_labels functions keep every instruction)
        if (!all_labels && !has(*labels, a) &&
            (last == (int)Kind::b || last == (int)Kind::br || last == (int)Kind::ret || last == (int)Kind::trap)) {
            rst.dead_insns++;
            continue;
        }
        Kind k = ins.kind;
        if (k == Kind::asm_) {
            if (batch.size() >= 24) flush();
            if (!scratch.add(ins.asm_)) {
                flush();
                scratch.add(ins.asm_);
            }
            batch.push_back(ins.asm_);
            last = (int)k;
            continue;
        }
        flush();
        if (k == Kind::op || k == Kind::trap) {
            out.push_back("    " + ins.code);
        } else if (k == Kind::b) {
            out.push_back("    " + jump(ins.target));
        } else if (k == Kind::bcond) {
            out.push_back("    if (" + ins.cond + ") { " + jump(ins.target) + " }");
        } else if (k == Kind::bl) {
            uint64_t t = ins.target;
            if (in_text(t)) {
                refs.push_back(t);
                out.push_back("    c->x[30] = " + hx(a + 4) + "; " + fname(t) + "(c);" +
                              (is_setjmp_fn(t) ? (rst.sj_sites++, " (void)GL_SJ_SET(rt_sj_begin(c, " + hx(a + 4) + ", c->sp, __builtin_frame_address(0)));/* (CONTRACTS r20) */") : ""));
            } else {
                out.push_back("    c->x[30] = " + hx(a + 4) + "; c->pc = " + hx(t) + "; rt_dispatch(c);");
            }
        } else if (k == Kind::blr) {
            out.push_back("    c->pc = " + ins.target_text() + "; c->x[30] = " + hx(a + 4) + "; GL_IC_CALL(c);");
        } else if (k == Kind::br) {
            auto jt = tables.find(a);
            if (jt != tables.end() && jt->second.all) {
                out.push_back("    c->pc = " + ins.target_text() + "; goto L_dispatch;");
                continue;
            }
            if (jt != tables.end() && !jt->second.targets.empty()) {
                std::string cases;
                for (size_t i = 0; i < jt->second.targets.size(); i++) {
                    uint64_t t = jt->second.targets[i];
                    cases += (i ? " case " : "case ") + hx(t) + ": goto L_" + hexs(t) + ";";
                }
                out.push_back("    switch (" + ins.target_text() + ") { " + cases + " default: break; }");
                out.push_back("    c->pc = " + ins.target_text() + "; goto L_dispatch;");
                continue;
            }
            out.push_back("    c->pc = " + ins.target_text() + "; GL_IC_TAIL(c)");
        } else if (k == Kind::ret) {
            out.push_back("    return;");
        }
        last = (int)k;
    }
    flush();
    if (!(last == (int)Kind::b || last == (int)Kind::br || last == (int)Kind::ret || last == (int)Kind::trap))
        out.push_back(end < hi ? "    " + jump(end) : "    rt_udf(c, " + hx(end) + ");");
    if (all_labels) {
        out.push_back("L_dispatch:");
        std::string cases;
        for (uint64_t t = entry; t < end; t += 4) cases += (t != entry ? " case " : "case ") + hx(t) + ": goto L_" + hexs(t) + ";";
        out.push_back("    switch (c->pc) { " + cases + " default: break; }");
        out.push_back("    __attribute__((musttail)) return rt_dispatch(c);");
    }
    out.push_back("}");
    refs_out = std::move(refs);
    return out;
}

// sum(len(mo.group(1)) + 2 for mo in _NAMED_REF.finditer(l)): _NAMED_REF = \bf_([A-Za-z0-9_]+)__[0-9a-f]+\b.
// A match is a word that starts with f_ and ends in __<hex>; group 1 is greedy, so it ends at the last '__' that only
// hex digits follow, and it is not empty. (\b after the hex: the word must end there.)
size_t named_ref_len(const std::string &l) {
    size_t n = l.size(), cut = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        if (l[i] != 'f' || l[i + 1] != '_' || (i && py_word((unsigned char)l[i - 1]))) continue;
        size_t e = i + 2;
        while (e < n && py_word((unsigned char)l[e])) e++;
        size_t ascii = i + 2;  // ([A-Za-z0-9_]+ and the hex are ASCII: a non-ASCII byte in the word ends the chance)
        while (ascii < e && (unsigned char)l[ascii] < 0x80) ascii++;
        if (ascii == e) {
            size_t h = e;
            while (h > i + 2 && ((l[h - 1] >= '0' && l[h - 1] <= '9') || (l[h - 1] >= 'a' && l[h - 1] <= 'f'))) h--;
            // the longest group 1: the last p with l[p..p+2) == "__" and only hex after it, p > i + 2
            for (size_t p = e - 3 + 1; p-- > i + 3;) {
                if (p + 2 >= e) continue;
                if (l[p] == '_' && l[p + 1] == '_' && p + 2 >= h) {
                    cut += (p - (i + 2)) + 2;
                    break;
                }
            }
        }
        i = e - 1;
    }
    return cut;
}

// gen.c_size: bytes of C in lines as written without --guest-syms (no comment line, f_<addr> names), so chunk files
// split at the same functions either way. len() counts code points.
size_t c_size(const std::vector<std::string> &lines) {
    size_t n = 0;
    bool named = !GUEST_NAMES.empty();
    for (auto &l : lines) {
        if (l.compare(0, 3, "/* ") == 0) continue;
        n += py_len(l) + 1;
        if (named && l.find("__") != std::string::npos) n -= named_ref_len(l);
    }
    return n;
}

// ------------------------------------------------------------ cold split (--cold-split N, tu-mem-cap 11-28)
// A cold-marked function (optnone) of more than N lines is emitted as pieces of about N lines, so that no single C
// function holds the whole body: clang's backend memory grows with the function (a port's 454k-line function,
// one function: 10.3 GB peak at -O2/optnone on aarch64). Each piece is a static optnone function on the same
// signature; the function itself only sets c->pc to its entry and tail-calls piece 1. A piece reloads every register
// local of the function from the Cpu struct, enters through a switch on c->pc (the labels other pieces jump to), and
// leaves for another piece by storing every local, setting c->pc to the label and tail-calling that piece. Every
// other exit (return, a musttail return to another function, rt_dispatch) stores every local first, so the state a
// piece leaves in the Cpu struct is a superset of what the unsplit function leaves. Functions with V-register locals,
// an L_dispatch fallback (jump tables) or an unknown header line are kept whole.
struct ColdSplit {
    std::vector<std::string> lines;
    long pieces = 0;
};
ColdSplit split_cold_fn(const std::vector<std::string> &in, const std::string &fn, uint64_t entry, long piece_lines,
                     const std::string &attr) {
    ColdSplit r;
    const std::string head = "void " + fn + "(Cpu *c) {";
    size_t h = 0;
    while (h < in.size() && in[h] != head) h++;
    if (h == in.size() || in.back() != "}") return r;
    size_t b = h + 1;
    std::string gate;
    std::vector<std::string> regs;  // (register locals: x<n> and sp_)
    bool nzcv_local = false;
    for (; b < in.size() && in[b].rfind("L_", 0) != 0; b++) {
        const std::string &l = in[b];
        if (l.rfind("    FN_ENTER", 0) == 0) gate = l;
        else if (l == "    uint64_t nzcv = c->nzcv; (void)nzcv;") nzcv_local = true;
        else if (l.rfind("    uint64_t ", 0) == 0 && l.back() == ';') {
            std::string d = l.substr(13, l.size() - 14);
            size_t p = 0;
            while (p < d.size()) {
                size_t q = d.find(", ", p);
                std::string e = d.substr(p, q == std::string::npos ? std::string::npos : q - p);
                std::string nm = e.substr(0, e.find(" = "));
                if (!(nm == "sp_" || (nm.size() >= 2 && nm[0] == 'x' && std::all_of(nm.begin() + 1, nm.end(), ::isdigit))))
                    return r;
                regs.push_back(nm);
                if (q == std::string::npos) break;
                p = q + 2;
            }
        } else return r;  // (V locals, a Cpu L_ copy, anything else: kept whole)
    }
    if (b >= in.size() - 1 || entry == 0) return r;
    for (size_t i = b; i + 1 < in.size(); i++)
        if (in[i].find("L_dispatch") != std::string::npos) return r;
    for (size_t i = b; i + 1 < in.size(); i++)  // (a setjmp site, CONTRACTS r20: its host setjmp is in this frame, which a piece's tail
        if (in[i].find("rt_sj_begin(") != std::string::npos) return r;  // call to the next piece would replace: kept whole)
    auto cref = [](const std::string &nm) { return nm == "sp_" ? std::string("c->sp") : "c->x[" + nm.substr(1) + "]"; };
    std::string loads, stores;
    for (auto &nm : regs) {
        loads += (loads.empty() ? "    uint64_t " : ", ") + nm + " = " + cref(nm);
        stores += cref(nm) + " = " + nm + "; ";
    }
    if (!loads.empty()) loads += ";";
    if (nzcv_local) stores += "c->nzcv = nzcv; ";
    // pieces: cut before a label once a piece holds piece_lines lines
    std::vector<size_t> cut = {b};
    long nl = 0;
    for (size_t i = b; i + 1 < in.size(); i++) {
        if (nl >= piece_lines && in[i].rfind("L_", 0) == 0 && in[i].size() > 4 && in[i].compare(in[i].size() - 2, 2, ":;") == 0) {
            cut.push_back(i);
            nl = 0;
        }
        nl += (long)std::count(in[i].begin(), in[i].end(), '\n') + 1;
    }
    cut.push_back(in.size() - 1);
    if (cut.size() < 3) return r;  // (one piece: nothing to split)
    size_t np = cut.size() - 1;
    std::map<std::string, size_t> piece_of;  // label hex -> piece
    for (size_t k = 0; k < np; k++)
        for (size_t i = cut[k]; i < cut[k + 1]; i++)
            if (in[i].rfind("L_", 0) == 0 && in[i].compare(in[i].size() - 2, 2, ":;") == 0) piece_of[in[i].substr(2, in[i].size() - 4)] = k;
    std::vector<std::set<std::string>> entries(np);
    char eh[32];
    snprintf(eh, sizeof eh, "%llx", (unsigned long long)entry);
    if (!piece_of.count(eh) || piece_of[eh] != 0) return r;
    entries[0].insert(eh);
    auto pname = [&](size_t k) { return fn + "__p" + std::to_string(k + 1); };
    auto leave = [&](const std::string &lbl, size_t k) {
        return "{ " + stores + "c->pc = 0x" + lbl + "ull; __attribute__((musttail)) return " + pname(k) + "(c); }";
    };
    std::vector<std::string> body;  // (the pieces' bodies, rewritten; headers added after the entry sets are known)
    std::vector<size_t> body_at(np + 1);
    for (size_t k = 0; k < np; k++) {
        body_at[k] = body.size();
        for (size_t i = cut[k]; i < cut[k + 1]; i++) {
            const std::string &l = in[i];
            std::string o;
            size_t p = 0;
            for (;;) {
                size_t g = l.find("goto L_", p);
                size_t rt = p;  // (the keyword alone: not noreturn, nce_return, ...)
                while ((rt = l.find("return", rt)) != std::string::npos &&
                       ((rt > 0 && (std::isalnum((unsigned char)l[rt - 1]) || l[rt - 1] == '_')) || (rt + 6 < l.size() && l[rt + 6] != ' ' && l[rt + 6] != ';')))
                    rt += 6;
                if (g == std::string::npos && rt == std::string::npos) break;
                if (g != std::string::npos && (rt == std::string::npos || g < rt)) {
                    size_t e = l.find(';', g);
                    if (e == std::string::npos) return ColdSplit{};
                    std::string lbl = l.substr(g + 7, e - g - 7);
                    auto it = piece_of.find(lbl);
                    if (it == piece_of.end()) return ColdSplit{};
                    o += l.substr(p, g - p);
                    if (it->second == k) o += l.substr(g, e + 1 - g);
                    else {
                        entries[it->second].insert(lbl);
                        o += leave(lbl, it->second);
                    }
                    p = e + 1;
                } else {
                    // an exit: "return;", "__attribute__((musttail)) return f(c);", "return rt_dispatch(c);". Braced with its
                    // stores, so an exit under an unbraced if stays one statement
                    size_t s = rt;
                    const std::string mt = "__attribute__((musttail)) ";
                    if (s >= mt.size() && l.compare(s - mt.size(), mt.size(), mt) == 0) s -= mt.size();
                    o += l.substr(p, s - p) + "{ " + stores;
                    size_t e = l.find(';', rt);
                    if (e == std::string::npos) return ColdSplit{};
                    o += l.substr(s, e + 1 - s) + " }";
                    p = e + 1;
                }
            }
            o += l.substr(p);
            body.push_back(std::move(o));
        }
        if (k + 1 < np) {  // (falls into the next piece: its first label is an entry of that piece)
            std::string lbl = in[cut[k + 1]].substr(2, in[cut[k + 1]].size() - 4);
            entries[k + 1].insert(lbl);
            body.push_back("    " + leave(lbl, k + 1));
        }
    }
    body_at[np] = body.size();
    for (size_t i = 0; i < h; i++) r.lines.push_back(in[i]);
    for (size_t k = 0; k < np; k++) r.lines.push_back("static void " + pname(k) + "(Cpu *c);");
    for (size_t k = 0; k < np; k++) {
        r.lines.push_back(attr + "static void " + pname(k) + "(Cpu *c) {");
        if (!loads.empty()) r.lines.push_back(loads);
        if (nzcv_local) r.lines.push_back("    uint64_t nzcv = c->nzcv; (void)nzcv;");
        std::string sw = "    switch (c->pc) {";
        for (auto &lbl : entries[k]) sw += " case 0x" + lbl + "ull: goto L_" + lbl + ";";
        r.lines.push_back(sw + " default: rt_udf(c, c->pc); }");
        for (size_t i = body_at[k]; i < body_at[k + 1]; i++) r.lines.push_back(std::move(body[i]));
        r.lines.push_back("}");
    }
    r.lines.push_back(head);
    if (!gate.empty()) r.lines.push_back(gate);
    r.lines.push_back("    c->pc = 0x" + std::string(eh) + "ull; __attribute__((musttail)) return " + pname(0) + "(c);");
    r.lines.push_back("}");
    r.pieces = (long)np;
    return r;
}

// ------------------------------------------------------------ arguments (gen.main's argparse)

void usage_error(const std::string &m) { die("usage: gen [options] name nso base outdir: " + m); }

// A command-line error (series G: the parse is a value; parse() prints it the way argparse did and exits 2)
struct UsageError {
    std::string msg;
};

Expected<long, UsageError> to_long(const std::string &s, const std::string &opt) {
    char *e;
    long v = strtol(s.c_str(), &e, 10);
    if (s.empty() || *e) return Unexpected(UsageError{"argument " + opt + ": invalid int value: '" + s + "'"});
    return v;
}

Expected<Opts, UsageError> parse_args(int argc, char **argv) {
    Opts o;
    auto bad = [](std::string m) { return Unexpected(UsageError{std::move(m)}); };
    std::vector<std::string> pos;
    const std::vector<std::string> valued = {"--hle", "--hle-keep", "--prune", "--prune-keep", "--chunk",
                                             "--chunk-bytes", "--cuts", "--big-fn", "--limit", "--cold-lines", "--cold-split", "--cold-keep", "--patches",
                                             "--jobs", "--regs", "--preempt", "--ipa-masks-drop", "--ret-regs",
                                             "--simd", "--llm-names", "--libsig-names", "--adr-window",
                                             "--jt-window", "--hot-list", "--decisions", "--census",
                                             "--excl", "--fp-exact", "--fp-list", "--regcall", "--regcall-abi",
                                             "--regcall-exact", "--regcall-only", "--regcall-skip", "--regcall-weights"};
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a.size() < 2 || a.compare(0, 2, "--") != 0) {
            pos.push_back(a);
            continue;
        }
        std::string key = a, val;
        bool has_val = false;
        size_t eq = a.find('=');
        if (eq != std::string::npos) key = a.substr(0, eq), val = a.substr(eq + 1), has_val = true;
        if (std::find(valued.begin(), valued.end(), key) != valued.end()) {
            if (!has_val) {
                if (i + 1 >= argc) return bad("argument " + key + ": expected one argument");
                val = argv[++i];
            }
            if (key == "--hle") o.hle.push_back(val);
            else if (key == "--hle-keep") o.hle_keep.push_back(val);
            else if (key == "--prune") o.prune = val;
            else if (key == "--prune-keep") o.prune_keep = val;
            else if (key == "--chunk") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.chunk = *v; }
            else if (key == "--chunk-bytes") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.chunk_bytes = *v; }
            else if (key == "--cuts") {
                if (val != "size" && val != "stable") return bad("argument --cuts: invalid choice: '" + val + "' (choose from 'size', 'stable')");
                o.cuts = val;
            }
            else if (key == "--big-fn") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.big_fn = *v; }
            else if (key == "--limit") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.limit = *v; }
            else if (key == "--cold-lines") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.cold_lines = *v; }
            else if (key == "--cold-split") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.cold_split = *v; }
            else if (key == "--cold-keep") o.cold_keep = val;
            else if (key == "--patches") o.patches.push_back(val);
            else if (key == "--jobs") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.jobs = *v; }
            else if (key == "--regs") o.regs = val;
            else if (key == "--preempt") o.preempt = val;
            else if (key == "--ipa-masks-drop") o.ipa_masks_drop = val;
            else if (key == "--ret-regs") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.ret_regs = *v; }
            else if (key == "--simd") o.simd = val;
            else if (key == "--llm-names") o.llm_names = val;
            else if (key == "--libsig-names") o.libsig_names = val;
            else if (key == "--adr-window") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.adr_window = *v; }
            else if (key == "--jt-window") { auto v = to_long(val, key); if (!v) return Unexpected(v.error()); o.jt_window = *v; }
            else if (key == "--hot-list") o.hot_list = val;
            else if (key == "--decisions") o.decisions = val;
            else if (key == "--census") o.census = val;
            else if (key == "--excl") o.excl = val;
            else if (key == "--fp-exact") o.fp_exact = val;
            else if (key == "--fp-list") o.fp_list = val;
            else if (key == "--regcall") o.regcall = val;
            else if (key == "--regcall-abi") o.regcall_abi = val;
            else if (key == "--regcall-exact") o.regcall_exact = val;
            else if (key == "--regcall-only") o.regcall_only = val;
            else if (key == "--regcall-skip") o.regcall_skip = val;
            else if (key == "--regcall-weights") o.regcall_weights = val;
            continue;
        }
        if (has_val) return bad("argument " + key + ": ignored explicit argument");
        if (key == "--vlocal") o.vlocal = true;
        else if (key == "--fnprof") o.fnprof = true;
        else if (key == "--fp-count") o.fp_count = true;
        else if (key == "--ipa-masks") o.ipa_masks = true;
        else if (key == "--guest-syms") o.guest_syms = true;
        else if (key == "--no-guest-syms") o.guest_syms = false;
        else if (key == "--mod0-seeds") o.mod0_seeds = true;
        else if (key == "--adr-table") o.adr_table = true;
        else if (key == "--no-adr-table") o.adr_table = false;
        else if (key == "--nce-table") o.nce_table = true;
        else if (key == "--no-patches") o.no_patches = true;  // (glgen's option: no patch file, said on purpose)
        else return bad("unrecognized arguments: " + a);
    }
    if (pos.size() != 4) return bad("needs name nso base outdir");
    o.name = pos[0], o.nso = pos[1], o.outdir = pos[3];
    char *e;
    o.base = strtoull(pos[2].c_str(), &e, 0);
    if (*e) return bad("argument base: invalid value");
    if (o.regs != "mem" && o.regs != "lazy" && o.regs != "strict") return bad("argument --regs: invalid choice");
    if (o.preempt != "entry" && o.preempt != "lean" && o.preempt != "loop_edge") return bad("argument --preempt: invalid choice");
    if (o.excl != "exact" && o.excl != "idiom") return bad("argument --excl: invalid choice");
    if (o.simd.empty()) {
#if defined(__aarch64__)
        o.simd = "asm";
#else
        o.simd = "c";
#endif
    }
    if (o.simd != "asm" && o.simd != "c") return bad("argument --simd: invalid choice");
    if (o.fp_exact != "exact" && o.fp_exact != "relaxed") return bad("argument --fp-exact: invalid choice (exact, relaxed)");
    if (o.fp_count && (o.fp_exact != "exact" || !o.fp_list.empty())) return bad("--fp-count counts the exact build: no --fp-exact relaxed / --fp-list");
    // not ported yet (P2): refuse rather than write different output
    auto p2 = [](const std::string &what) { die(what + ": not in the C++ generator yet (P2); use guestlifter/gen.py"); };
    if (o.ipa_masks && o.regs == "mem") return bad("--ipa-masks needs --regs lazy|strict");
    if (o.no_patches && !o.patches.empty()) return bad("--patches and --no-patches");
    if (o.regcall == "c" || o.regcall == "check")
        return bad("--regcall " + o.regcall + ": the register-call emission is stage B (not in this glgen); --regcall plan prints the analysis");
    if (o.regcall != "off" && o.regcall != "plan") return bad("argument --regcall: invalid choice: '" + o.regcall + "' (choose from 'off', 'plan')");
    if (o.regcall_abi != "trust" && o.regcall_abi != "exact") return bad("argument --regcall-abi: invalid choice (trust, exact)");
    if (o.regcall == "plan" && o.regs == "mem") return bad("--regcall needs --regs lazy|strict");
    if (o.regcall == "off" && (!o.regcall_exact.empty() || !o.regcall_only.empty() || !o.regcall_skip.empty() || !o.regcall_weights.empty()))
        return bad("--regcall-exact/-only/-skip/-weights need --regcall");
    for (auto &p : o.patches)
        if (p.size() >= 3 && p.compare(p.size() - 3, 3, ".py") == 0)
            die("--patches " + p + ": a Python patch table; give its data form (game_patches.tsv, guestlifter/patchdata.py)");
    if (!o.llm_names.empty()) p2("--llm-names");
    if (!o.hot_list.empty()) p2("--hot-list");
    return o;
}

Opts parse(int argc, char **argv) {
    auto r = parse_args(argc, argv);
    if (!r) usage_error(r.error().msg);
    return std::move(*r);
}

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

// gen.main
// --decisions FILE: the analysis decisions as data (schema guest-lifter-decisions/1, the one tools/oracle_decisions.py
// reads and compares as sets and maps: a boundary that moved, a jump table not found, a function out of the local form).
// Layout: sorted keys, one value per line (the form Python's json.dump(sort_keys=True, indent=0) writes). Addresses are
// lower-case hex without 0x. Never commit a dump of a game module: it holds the game's addresses.
struct Json {
    std::string s;
    void str(const std::string &v) {
        s += '"';
        for (unsigned char ch : v) {
            if (ch == '"' || ch == '\\') s += '\\', s += (char)ch;
            else if (ch < 0x20 || ch >= 0x7f) {
                char b[8];
                snprintf(b, sizeof b, "\\u%04x", ch);
                s += b;
            } else s += (char)ch;
        }
        s += '"';
    }
    void addrs(const std::vector<uint64_t> &v) {  // sorted, unique
        std::vector<uint64_t> a(v);
        std::sort(a.begin(), a.end());
        a.erase(std::unique(a.begin(), a.end()), a.end());
        if (a.empty()) { s += "[]"; return; }
        s += "[\n";
        for (size_t i = 0; i < a.size(); i++) s += (i ? ",\n\"" : "\"") + hexs(a[i]) + "\"";
        s += "\n]";
    }
};

void write_decisions(const std::string &path, const Opts &args, const std::map<uint64_t, std::string> &hle,
                     const std::vector<std::pair<uint64_t, uint64_t>> &functions, const std::map<uint64_t, Table> &tables,
                     const std::vector<uint64_t> &emitted, const std::vector<uint64_t> &abi, const std::vector<uint64_t> &jt_suspect,
                     const std::vector<uint64_t> &nonabi, const std::vector<uint64_t> &local, const std::vector<uint64_t> *vlocal,
                     const IpaMap *ipa, const std::vector<uint64_t> &cold, const Counter &stats, const RegcallPlan *rc) {
    Json j;
    std::vector<std::pair<std::string, std::string>> kv;  // key -> value text; sorted below
    auto put = [&](const std::string &k, const std::string &v) { kv.push_back({k, v}); };
    auto addrs = [](const std::vector<uint64_t> &v) { Json t; t.addrs(v); return t.s; };
    auto qs = [](const std::string &v) { Json t; t.str(v); return t.s; };
    put("abi_entries", addrs(abi));
    put("arch", "\"a64\"");
    put("base", qs(hexs(args.base)));
    put("cold", addrs(cold));
    put("emitted", addrs(emitted));
    {
        std::string t;
        for (auto &f : functions) t += (t.empty() ? "{\n" : ",\n") + qs(hexs(f.first)) + ": " + qs(hexs(f.second));
        put("functions", t.empty() ? "{}" : t + "\n}");
    }
    {
        std::string t;
        for (auto &h : hle) t += (t.empty() ? "{\n" : ",\n") + qs(hexs(h.first)) + ": " + qs(h.second);
        put("hle", t.empty() ? "{}" : t + "\n}");
    }
    put("hot", "null");
    if (!ipa) put("ipa", "null");
    else {
        std::vector<uint64_t> keys;
        for (auto &e : *ipa) keys.push_back(e.first);
        std::sort(keys.begin(), keys.end());
        std::string t;
        for (uint64_t a : keys) {
            const Mask3 &m = ipa->at(a);
            t += (t.empty() ? "{\n" : ",\n") + qs(hexs(a)) + ": [\n" + qs(hexs(m.r)) + ",\n" + qs(hexs(m.w)) + ",\n" + qs(hexs(m.mw)) + "\n]";
        }
        put("ipa", t.empty() ? "{}" : t + "\n}");
    }
    put("jt_suspect", addrs(jt_suspect));
    if (rc) {  // (--regcall plan only: the default output is unchanged) entry -> [state, A, RD, R exact, R trust, RD exact, RD trust, forced exact]
        std::string t;
        for (auto &e : rc->fns) {
            const RegcallFn &r = e.second;
            t += (t.empty() ? "{\n" : ",\n") + qs(hexs(e.first)) + ": [\n" + qs(r.state) + ",\n" + qs(hexs(r.a)) + ",\n" + qs(hexs(r.rd)) + ",\n" +
                 qs(hexs(r.r_exact)) + ",\n" + qs(hexs(r.r_trust)) + ",\n" + qs(hexs(r.rd_exact)) + ",\n" + qs(hexs(r.rd_trust)) + ",\n" +
                 (r.forced_exact ? "true" : "false") + "\n]";
        }
        put("regcall", t.empty() ? "{}" : t + "\n}");
        put("regcall_wide_ind", qs(hexs(rc->wide_ind)));
    }
    put("local", addrs(local));
    put("name", qs(args.name));
    put("nonabi", addrs(nonabi));
    {
        auto b = [](bool v) { return std::string(v ? "true" : "false"); };
        auto n = [](long v) { return std::to_string(v); };
        std::vector<std::pair<std::string, std::string>> o = {
            {"adr_table", b(args.adr_table)}, {"adr_window", n(args.adr_window)}, {"cold_lines", n(args.cold_lines)}};
        if (args.fnprof) o.push_back({"fnprof", "true"});  // (only when on: the default output is unchanged)
        for (auto &e : std::vector<std::pair<std::string, std::string>>{
            {"ipa_masks", b(args.ipa_masks)}, {"jt_window", n(args.jt_window)}, {"limit", args.limit ? n(args.limit) : "null"},
            {"mod0_seeds", b(args.mod0_seeds)}, {"preempt", qs(args.preempt)}})
            o.push_back(e);
        if (args.regcall != "off") o.push_back({"regcall", qs(args.regcall)}), o.push_back({"regcall_abi", qs(args.regcall_abi)});  // (only when on)
        for (auto &e : std::vector<std::pair<std::string, std::string>>{
            {"regs", qs(args.regs)}, {"ret_regs", n(args.ret_regs)}, {"simd", qs(args.simd)}, {"vlocal", b(args.vlocal)}})
            o.push_back(e);
        std::string t;
        for (auto &e : o) t += (t.empty() ? "{\n" : ",\n") + qs(e.first) + ": " + e.second;
        put("options", t + "\n}");
    }
    put("schema", "\"guest-lifter-decisions/1\"");
    {
        std::vector<std::pair<std::string, long>> st(stats.v);
        std::sort(st.begin(), st.end());
        std::string t;
        for (auto &e : st) t += (t.empty() ? "{\n" : ",\n") + qs(e.first) + ": " + std::to_string(e.second);
        put("stats", t.empty() ? "{}" : t + "\n}");
    }
    {
        std::string t;
        for (auto &e : tables) {
            std::string v;
            if (e.second.all) v = "\"all\"";
            else v = addrs(e.second.targets);
            t += (t.empty() ? "{\n" : ",\n") + qs(hexs(e.first)) + ": " + v;
        }
        put("tables", t.empty() ? "{}" : t + "\n}");
    }
    if (!vlocal) put("vlocal", "null");
    else put("vlocal", addrs(*vlocal));
    std::sort(kv.begin(), kv.end());
    std::string out = "{\n";
    for (size_t i = 0; i < kv.size(); i++) out += (i ? ",\n" : "") + qs(kv[i].first) + ": " + kv[i].second;
    out += "\n}\n";
    FILE *f = fopen(path.c_str(), "w");
    if (!f || fwrite(out.data(), 1, out.size(), f) != out.size() || fclose(f) != 0) die("--decisions: cannot write " + path);
}

namespace {

// gen._nce_site: the NCE site kind of an instruction word (src/nce/nce.c classify(), DC ZVA / DCZID always), or null
const char *nce_site(uint32_t w) {
    if ((w & 0xFFE0001Fu) == 0xD4000001u) return "svc";
    switch (w & ~0x1Fu) {
    case 0xD53BD060u: return "tpidrro";
    case 0xD53BD040u: return "tpidr";
    case 0xD51BD040u: return "msr_tpidr";
    case 0xD53BE020u: return "cntpct";
    case 0xD53BE040u: return "cntvct";
    case 0xD53BE000u: return "cntfrq";
    case 0xD50B7420u: return "dczva";
    case 0xD53B00E0u: return "dczid";
    default: return nullptr;
    }
}

std::string hex0x(uint64_t v) {  // (Python f'{v:#x}')
    char b[24];
    snprintf(b, sizeof b, "%#llx", (unsigned long long)v);
    return v ? b : "0x0";
}

// --census FILE (S0 item 6, research/lift-overhead-20261127.md 4.6): what the relaxation keys must know per function,
// from the guest words (encoding classes, no lifting): LR read as data (x30 a source of anything but ret, a save to
// the stack or a frame pair), sp escapes (add/sub xN, sp, #k with xN not sp or x29), variable frames (sp from a
// register: sub/add sp, sp, xN (ext) or mov sp, xN), msr/mrs fpcr sites, exclusive loads/stores (ldxr-family vs
// stxr-family counts; unequal = an unmatched shape) and, per module, imported unwinder/throw symbols (_Unwind_*,
// __cxa_throw, __cxa_rethrow, __gxx_personality_*; imported, not proven reachable). The output is game-derived:
// local only, never committed. A relaxation may be switched on for a port only when its census row is clean.
// Encoding-level, conservative by construction for the R1-R4 guards (a reader it misses is a guard gap: UNVERIFIED
// completeness, the tripwire flavour is the run-time net). Lifted output is unchanged.
template <class Entries>
void census(Module &m, const Entries &entries, const std::string &name, const std::string &path) {
    struct Row { long lr = 0, spx = 0, varf = 0, msr_fpcr = 0, mrs_fpcr = 0, ldx = 0, stx = 0; };
    auto lr_reader = [](uint32_t w) {
        const unsigned rd = w & 31, rn = (w >> 5) & 31, rm = (w >> 16) & 31, rt2 = (w >> 10) & 31;
        if ((w & 0xFF000000u) == 0xAA000000u && rm == 30) return true;  // orr/mov xd, ..., x30 (shifted register)
        if ((w & 0x9F000000u) == 0x91000000u && rn == 30) return true;  // add/sub(s) #imm from x30
        if ((w & 0x9F000000u) == 0x8B000000u && (rn == 30 || rm == 30)) return true;  // add/sub(s) shifted/ext with x30
        if ((w & 0x9F000000u) == 0x8A000000u && (rn == 30 || rm == 30)) return true;  // and/orr/eor/bic... with x30
        if ((w & 0xFFC00000u) == 0xF9000000u && rd == 30 && rn != 31) return true;  // str x30, [xN] (not the stack)
        if ((w & 0xFFE00C00u) == 0xF8000000u && rd == 30 && rn != 31) return true;  // stur x30, [xN]
        if (((w & 0xFFC00000u) == 0xA9000000u || (w & 0xFFC00000u) == 0xA9800000u || (w & 0xFFC00000u) == 0xA8800000u) &&
            (rd == 30 || rt2 == 30) && rn != 31) return true;  // stp with x30, not to the stack
        if ((w & 0xFFFFFC1Fu) == 0xD61F0000u && rn == 30) return true;  // br x30 (a jump through LR, not ret)
        if ((w & 0xFFFFFC1Fu) == 0xD63F0000u && rn == 30) return true;  // blr x30
        if ((w & 0x7F000000u) == 0x34000000u && rd == 30 && (w >> 31)) return true;  // cbz/cbnz x30
        return false;
    };
    std::map<uint64_t, Row> rows;
    Row tot;
    long nfn = 0;
    for (auto &kv : entries) {
        Row r;
        nfn++;
        for (uint64_t p = kv.first; p < kv.second.end && p >= m.lo && p < m.hi; p += 4) {
            const uint32_t w = m.words[(p - m.lo) / 4];
            const unsigned rd = w & 31, rn = (w >> 5) & 31;
            r.lr += lr_reader(w);
            if ((w & 0xBF800000u) == 0x91000000u && rn == 31 && rd != 31 && rd != 29) r.spx++;  // add/sub xd, sp, #k
            if (((w & 0xFFE0001Fu) == 0xCB20001Fu || (w & 0xFFE0001Fu) == 0x8B20001Fu) && rn == 31) r.varf++;
            if ((w & 0xFFFFFC1Fu) == 0x9100001Fu && rn != 31) r.varf++;  // mov sp, xN
            if ((w & 0xFFFFFFE0u) == 0xD51B4400u) r.msr_fpcr++;
            if ((w & 0xFFFFFFE0u) == 0xD53B4400u) r.mrs_fpcr++;
            if ((w & 0x3FC00000u) == 0x08400000u) r.ldx++;
            if ((w & 0x3FC00000u) == 0x08000000u) r.stx++;
        }
        tot.lr += r.lr, tot.spx += r.spx, tot.varf += r.varf, tot.msr_fpcr += r.msr_fpcr, tot.mrs_fpcr += r.mrs_fpcr;
        tot.ldx += r.ldx, tot.stx += r.stx;
        if (r.lr || r.spx || r.varf || r.msr_fpcr || r.mrs_fpcr || r.ldx || r.stx) rows[kv.first] = r;
    }
    std::string unw;
    for (auto &sy : m.nso.syms) {
        const std::string &n = sy.name;
        if (sy.shndx == 0 && (n.rfind("_Unwind_", 0) == 0 || n == "__cxa_throw" || n == "__cxa_rethrow" ||
                              n.rfind("__gxx_personality", 0) == 0))
            unw += (unw.empty() ? "" : ",") + n;
    }
    long exc_fn = 0;
    for (auto &r : rows) exc_fn += r.second.ldx != r.second.stx;
    std::string out = "# glgen census (game-derived: local only, never commit). module " + name +
                      "\n# fn\tlr_data\tsp_escape\tvar_frame\tmsr_fpcr\tmrs_fpcr\tldx\tstx\n";
    auto line = [](const std::string &k, const Row &r) {
        char b[256];
        snprintf(b, sizeof b, "%s\t%ld\t%ld\t%ld\t%ld\t%ld\t%ld\t%ld\n", k.c_str(), r.lr, r.spx, r.varf, r.msr_fpcr,
                 r.mrs_fpcr, r.ldx, r.stx);
        return std::string(b);
    };
    for (auto &r : rows) out += line(hex0x(r.first), r.second);
    out += line("#total", tot);
    out += "#functions\t" + std::to_string(nfn) + "\n#unwind_imports\t" + (unw.empty() ? "-" : unw) + "\n";
    std::ofstream f(path, std::ios::binary);
    if (!f) die("--census: cannot write " + path);
    f << out;
    fprintf(stderr, "%s: census: %ld functions; lr_data %ld, sp_escape %ld, var_frame %ld, msr_fpcr %ld, mrs_fpcr %ld, "
                    "ldx %ld / stx %ld (%ld functions unequal); unwind imports %s\n",
            name.c_str(), nfn, tot.lr, tot.spx, tot.varf, tot.msr_fpcr, tot.mrs_fpcr, tot.ldx, tot.stx, exc_fn,
            unw.empty() ? "none" : unw.c_str());
}

// gen.nce_table (--nce-table, NCE M17 step 2b): <name>_nce.c, the site table src/nce patches the module's text by.
// Each word of text is code (reached by control flow from a function's entry or one of its labels; a function with an
// 'all' jump table is code throughout), data (the module header before the first function, and unreached words that
// do not decode: literal pools, padding) or unknown (unreached words that decode). Written: the code and data ranges
// ([lo, hi) pairs, sorted) and the replace hooks ({address, hle_<symbol>}: --hle functions with an entry). The census
// on stderr lists site-like words outside code. Same output as gen.py --nce-table; the lifted output is unchanged.
template <class Entries>
void nce_table(Module &m, const Entries &entries, const std::map<uint64_t, std::string> &hle, const std::string &name,
               const std::string &outdir) {
    const size_t n = m.words.size();
    enum : uint8_t { UNK = 0, CODE = 1, DATA = 2 };
    std::vector<uint8_t> cls(n, UNK);
    const uint64_t first = entries.empty() ? m.hi : entries.begin()->first;
    for (size_t i = 0; i < (first - m.lo) / 4; i++) cls[i] = DATA;
    for (auto &kv : entries) {
        const uint64_t a = kv.first, end = kv.second.end;
        bool all = false;
        for (auto &t : kv.second.s.tables) all = all || t.second.all;
        if (all) {
            for (size_t i = (a - m.lo) / 4; i < (end - m.lo) / 4; i++) cls[i] = CODE;
            continue;
        }
        std::vector<uint64_t> work;
        for (uint64_t x : kv.second.s.labels)
            if (a <= x && x < end) work.push_back(x);
        while (!work.empty()) {
            uint64_t p = work.back();
            work.pop_back();
            while (a <= p && p < end) {
                size_t i = (p - m.lo) / 4;
                if (cls[i] == CODE) break;
                cls[i] = CODE;
                const Brief &b = m.brief(p);
                if ((b.kind == Kind::b || b.kind == Kind::bcond) && a <= b.target && b.target < end) work.push_back(b.target);
                if (b.kind == Kind::b || b.kind == Kind::br || b.kind == Kind::ret || b.kind == Kind::trap) break;
                p += 4;
            }
        }
    }
    for (auto &kv : entries)
        for (size_t i = (kv.first - m.lo) / 4; i < (kv.second.end - m.lo) / 4; i++)
            if (cls[i] == UNK && m.brief(m.lo + 4 * i).kind == Kind::trap) cls[i] = DATA;
    auto runs = [&](uint8_t k) {
        std::vector<std::pair<uint64_t, uint64_t>> out;
        for (size_t i = 0; i < n;) {
            if (cls[i] != k) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < n && cls[j] == k) j++;
            out.emplace_back(m.lo + 4 * i, m.lo + 4 * j);
            i = j;
        }
        return out;
    };
    const auto code = runs(CODE), data = runs(DATA);
    std::map<std::string, long> sites;
    std::vector<std::pair<uint64_t, const char *>> odd_data, odd_unk;
    size_t ncode = 0, ndata = 0;
    for (size_t i = 0; i < n; i++) {
        ncode += cls[i] == CODE, ndata += cls[i] == DATA;
        if (const char *k = nce_site(m.words[i])) {
            if (cls[i] == CODE) sites[k]++;
            else (cls[i] == DATA ? odd_data : odd_unk).emplace_back(m.lo + 4 * i, k);
        }
    }
    std::vector<uint64_t> hooks;
    for (auto &h : hle)
        if (entries.count(h.first)) hooks.push_back(h.first);
    std::string sd;
    for (auto &s : sites) sd += (sd.empty() ? "" : ", ") + ("'" + s.first + "': ") + std::to_string(s.second);
    fprintf(stderr,
            "%s: nce-table: %zu code runs (%zu words), %zu data runs (%zu words), %zu unknown words; sites in code {%s}; "
            "site-like in data %zu, in unknown %zu; %zu replace hooks\n",
            name.c_str(), code.size(), ncode, data.size(), ndata, n - ncode - ndata, sd.c_str(), odd_data.size(),
            odd_unk.size(), hooks.size());
    for (auto *odd : {&odd_data, &odd_unk})
        for (size_t i = 0; i < odd->size() && i < 32; i++)
            fprintf(stderr, "%s: nce-table: site-like word in %s at %s (+%s): %s\n", name.c_str(),
                    odd == &odd_data ? "data" : "unknown", hex0x((*odd)[i].first).c_str(),
                    hex0x((*odd)[i].first - m.base).c_str(), (*odd)[i].second);
    auto pairs = [](const std::vector<std::pair<uint64_t, uint64_t>> &rs) {
        std::string s;
        for (auto &r : rs) s += (s.empty() ? "" : ",\n") + hx(r.first) + ", " + hx(r.second);
        return s.empty() ? std::string("0") : s;
    };
    std::string t = "// " + name + "_nce.c: NCE site table (gen.py --nce-table; src/nce/nce.h NceRange pairs). Generated.\n";
    t += "#include \"cpu.h\"\n";
    t += "const uint64_t " + name + "_nce_code[] = {\n" + pairs(code) + "};\n";
    t += "const uint64_t " + name + "_nce_ncode = " + std::to_string(code.size()) + ";\n";
    t += "const uint64_t " + name + "_nce_data[] = {\n" + pairs(data) + "};\n";
    t += "const uint64_t " + name + "_nce_ndata = " + std::to_string(data.size()) + ";\n";
    std::string ha, hf;
    for (uint64_t a : hooks) {
        t += "void " + sanitize(hle.at(a)) + "(Cpu *c);\n";
        ha += (ha.empty() ? "" : ", ") + hx(a);
        hf += (hf.empty() ? "" : ", ") + sanitize(hle.at(a));
    }
    t += "const uint64_t " + name + "_nce_hook_addrs[] = {" + (ha.empty() ? "0" : ha) + "};\n";
    t += "const GuestFn " + name + "_nce_hook_fns[] = {" + (hf.empty() ? "0" : hf) + "};\n";
    t += "const uint64_t " + name + "_nce_nhook = " + std::to_string(hooks.size()) + ";\n";
    write_if_changed(outdir + "/" + name + "_nce.c", t);
}

}  // namespace

int gen_main(int argc, char **argv) {
    Opts args = parse(argc, argv);
    if (const char *p = getenv("GEN_JT_LOG"))
        if (*p) JT_LOG = fopen(p, "a");
    { const char *t = getenv("GLGEN_TIMES"); TIMES = t && *t && strcmp(t, "0") && strcasecmp(t, "off") && strcasecmp(t, "false") && strcasecmp(t, "no"); }
    double t0 = now();
    Module m(args.name, args.nso, args.base, args.simd, load_patches(args.patches));
    m.jt_window = args.jt_window;
    m.mod0_seeds = args.mod0_seeds;
    phase("nso", t0);
    std::vector<uint64_t> starts = m.boundaries();
    phase("boundaries", t0);
    std::map<uint64_t, std::string> hle;
    std::set<std::string> want;
    for (auto &p : args.hle)
        if (file_exists(p)) {
            auto s = read_names(p);
            want.insert(s.begin(), s.end());
        }
    if (!want.empty())
        for (auto &s : m.nso.syms)
            if (s.shndx && want.count(s.name)) hle[args.base + s.value] = s.name;
    if (!args.hle_keep.empty()) {
        std::set<std::string> keep;
        for (auto &p : args.hle_keep) keep.merge(read_names(p));
        for (auto &kv : hle)
            if (keep.count(kv.second)) m.hle_keep.insert(kv.first);
        fprintf(stderr, "%s: --hle-keep: %zu bound function(s) keep their lifted body\n", args.name.c_str(), m.hle_keep.size());
    }
    if (!args.prune.empty() || !args.prune_keep.empty())
        fprintf(stderr, "%s: --prune: reserved for step S3; nothing is pruned (every function is emitted)\n", args.name.c_str());

    // Partition text into functions; any branch/call target outside its function becomes a new boundary
    std::set<uint64_t> start_set(starts.begin(), starts.end());
    const auto &W = m.words;
    for (size_t i = 0; i < W.size(); i++) {
        uint32_t w = W[i];
        if ((w & 0xFC000000) == 0x94000000) {
            int64_t v = w & 0x03FFFFFF;
            if (v & 0x02000000) v -= 0x04000000;
            uint64_t t = m.lo + i * 4 + (uint64_t)(v * 4);
            if (m.in_text(t)) start_set.insert(t);
        }
    }
    // (real entries: unwind table, symbols, relocations, call targets; not addresses only materialized by ADR/ADRP)
    const std::set<uint64_t> abi_starts(start_set);
    // Code addresses materialized in registers (callbacks, vtables built at runtime): ADR, or ADRP + ADD
    auto adr_is_table_base = [&](size_t i, int rd) -> bool {
        if (!args.adr_table) return false;
        for (size_t j = i + 1; (long)j < std::min<long>((long)i + args.adr_window, (long)W.size()); j++) {
            uint32_t w2 = W[j];
            if ((w2 & 0x7F200000) == 0x0B000000 && (int)((w2 >> 5) & 31) == rd) {  // ADD (shifted register), Rn = rd
                int rd2 = (int)(w2 & 31);
                for (size_t k = j + 1; (long)k < std::min<long>((long)j + args.adr_window, (long)W.size()); k++) {
                    uint32_t w3 = W[k];
                    if ((w3 & 0xFFFFFC1F) == 0xD61F0000 && (int)((w3 >> 5) & 31) == rd2) return true;  // BR rd2
                }
                return false;
            }
        }
        return false;
    };
    std::map<int, std::pair<uint64_t, size_t>> adrp_regs;
    for (size_t i = 0; i < W.size(); i++) {
        uint32_t w = W[i];
        uint64_t pc = m.lo + i * 4;
        if ((w & 0x9F000000) == 0x10000000) {  // ADR
            int64_t imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3);
            if (imm & (1 << 20)) imm -= 1 << 21;
            if (m.in_text(pc + (uint64_t)imm) && !adr_is_table_base(i, (int)(w & 31))) start_set.insert(pc + (uint64_t)imm);
        } else if ((w & 0x9F000000) == 0x90000000) {  // ADRP
            int64_t imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3);
            if (imm & (1 << 20)) imm -= 1 << 21;
            adrp_regs[(int)(w & 31)] = {(pc & ~0xFFFull) + ((uint64_t)imm << 12), i};
        } else if ((w & 0xFFC00000) == 0x91000000) {  // ADD (imm, 64-bit, no shift)
            int rn = (int)((w >> 5) & 31);
            auto it = adrp_regs.find(rn);
            if (it != adrp_regs.end() && i - it->second.second <= 8) {
                uint64_t t = it->second.first + ((w >> 10) & 0xFFF);
                if (m.in_text(t)) start_set.insert(t);
            }
        }
    }
    phase("seeds", t0);
    std::map<std::pair<uint64_t, uint64_t>, ScanResult> scanned;
    int rounds = 0;
    std::vector<uint64_t> order;
    for (;;) {
        rounds++;
        order.assign(start_set.begin(), start_set.end());
        std::set<uint64_t> fresh;
        std::map<std::pair<uint64_t, uint64_t>, ScanResult> keep;  // (keys of this partition: an earlier round's
        for (size_t i = 0; i < order.size(); i++) {                //  split function never comes back)
            uint64_t a = order[i], end = i + 1 < order.size() ? order[i + 1] : m.hi;
            auto key = std::make_pair(a, end);
            auto it = scanned.find(key);
            if (it == scanned.end()) it = scanned.emplace(key, m.scan(a, end)).first;
            for (uint64_t t : it->second.ext)
                if (!start_set.count(t)) fresh.insert(t);
            keep.emplace(key, std::move(it->second));
            scanned.erase(it);
        }
        scanned = std::move(keep);
        if (fresh.empty()) break;
        start_set.insert(fresh.begin(), fresh.end());
    }
    struct Entry {
        uint64_t end;
        ScanResult s;
    };
    std::map<uint64_t, Entry> entries;
    for (size_t i = 0; i < order.size(); i++) {
        uint64_t a = order[i], end = i + 1 < order.size() ? order[i + 1] : m.hi;
        auto it = scanned.find({a, end});
        entries[a] = Entry{end, std::move(it->second)};
    }
    scanned.clear();
    fprintf(stderr, "%s: %zu boundaries, %zu functions, %d rounds, %s, %.0fs\n", args.name.c_str(), starts.size(),
            entries.size(), rounds, m.stats.text().c_str(), now() - t0);

    phase("scan", t0);
    // run fn(k) for k in [0, n) on up to `jobs` threads (each k independent; the caller merges in order)
    const size_t jobs = (size_t)std::max<long>(1, args.jobs);
    auto parallel = [&](size_t n, const std::function<void(size_t)> &fn) {
        if (jobs == 1 || n < 2) {
            for (size_t k = 0; k < n; k++) fn(k);
            return;
        }
        std::atomic<size_t> next{0};
        std::vector<std::thread> th;
        for (size_t t = 0; t < std::min(jobs, n); t++)
            th.emplace_back([&]() {
                for (size_t k; (k = next++) < n;) fn(k);
            });
        for (auto &t : th) t.join();
    };
    // (R6) --excl idiom: the matched exclusive loops of functions without jump tables or patches, no label inside
    // the loop but its head (the CBNZ's target). Before every lift of the function bodies (rl_abi included).
    if (args.excl == "idiom") {
        long nldx = 0;
        for (auto &kv : entries) {
            const Entry &en = kv.second;
            if (hle.count(kv.first) || !en.s.tables.empty() || m.patched(kv.first, en.end)) continue;
            const std::vector<uint64_t> &lb = en.s.labels;
            for (uint64_t a = kv.first; a + 8 <= en.end; a += 4) {
                ir::Inst d = a64::decode(m.word(a), a);
                if (d.op != ir::Op::Excl || d.sub != ir::Ldx) continue;
                nldx++;
                int len = m.excl_match(a);
                if (!len || a + 4 * (uint64_t)len > en.end) continue;
                auto in = std::upper_bound(lb.begin(), lb.end(), a);
                if (in != lb.end() && *in < a + 4 * (uint64_t)len) continue;
                m.excl_loops[a] = len;
                for (int k = 1; k < len; k++) m.excl_inner[a + 4 * k] = k == len - 1 ? 2 : 1;
            }
        }
        fprintf(stderr, "%s: excl idiom %zu loops fused (of %ld exclusive loads)\n", args.name.c_str(), m.excl_loops.size(), nldx);
    }
    IpaMap ipa;
    RegcallPlan rcplan;  // (--regcall plan)
    if (args.regs != "mem") {
        m.regs = args.regs;
        m.rlo.ret_x = (int)args.ret_regs;
        m.rlo.preempt = args.preempt;
        m.rlo.fnprof = args.fnprof;
        m.rlo.vlocal = args.vlocal;
        std::vector<uint64_t> fl;
        for (auto &kv : entries)
            if (!hle.count(kv.first)) fl.push_back(kv.first);
        std::vector<RlAbi> res(fl.size());
        // Each function's block IR is built once here (S3.1). The local functions keep it for the IPA, the regcall plan and
        // the emit when an IPA pass reads it; without one, holding every Func until the emit would only raise the peak RSS
        // (default form, S3.1 measure: +56..132 % on ctoad / flan / reves main), so each is dropped at once and the emit
        // builds it again, as before.
        const bool keep = args.ipa_masks || args.regcall == "plan";
        std::vector<std::unique_ptr<ir::Func>> fv(fl.size());
        parallel(fl.size(), [&](size_t k) {
            const Entry &en = entries.at(fl[k]);
            auto f = std::make_unique<ir::Func>(ir::build_func(m.rl, m.rlo, fl[k], en.end, en.s.tables));
            res[k] = rl_abi(*f);
            if (keep && abi_starts.count(fl[k]) && en.s.tables.empty() && !m.patched(fl[k], en.end)) fv[k] = std::move(f);
        });
        std::set<uint64_t> result_callees;
        long ncw = 0, nrt = 0;
        for (size_t k = 0; k < fl.size(); k++) {
            uint64_t a = fl[k];
            result_callees.insert(res[k].result_callees.begin(), res[k].result_callees.end());
            if (!abi_starts.count(a)) {
                m.nonabi.insert(a);
                continue;
            }
            if (res[k].exposed) {
                m.nonabi.insert(a);
            } else if (res[k].clobbered) {  // (an outlined body that writes x19-x28 / v8-v15 for its caller)
                m.nonabi.insert(a);
                ncw++;
            }
        }
        for (uint64_t t : result_callees)  // (an outlined body that hands back x8-x17 or the flags)
            if (entries.count(t) && !hle.count(t) && !m.nonabi.count(t)) {
                m.nonabi.insert(t);
                nrt++;
            }
        for (size_t k = 0; k < fl.size() && keep; k++) {  // (the local ones: no jump table, not patched, not nonabi)
            const Entry &en = entries.at(fl[k]);
            if (fv[k] && m.is_local(fl[k], en.end, en.s.tables)) m.funcs.emplace(fl[k], std::move(fv[k]));
            else fv[k].reset();
        }
        fv.clear();
        if (ncw) m.stats.add("nonabi_callee_write", ncw);
        if (nrt) m.stats.add("nonabi_result_temp", nrt);
        fprintf(stderr,
                "%s: --regs %s: %zu of %zu functions are fragments, read a temporary before writing it or write x19-x28 / "
                "v8-v15 without saving them (%ld) or hand back x8-x17 / flags (%ld) (kept in the Cpu struct)\n",
                args.name.c_str(), args.regs.c_str(), m.nonabi.size(), entries.size(), ncw, nrt);
        phase("nonabi", t0);
        auto func_of = [&](uint64_t a) -> const ir::Func & { return *m.funcs.at(a); };
        if (args.ipa_masks) {
            double t1 = now();
            std::vector<uint64_t> local;
            size_t lim = args.limit ? (size_t)args.limit : entries.size();
            size_t k = 0;
            for (auto &kv : entries) {
                if (k++ >= lim) break;  // (a mask holds only for code this run writes)
                if (!hle.count(kv.first) && m.is_local(kv.first, kv.second.end, kv.second.s.tables)) local.push_back(kv.first);
            }
            std::vector<std::string> dl, names;
            {
                size_t s = 0;
                const std::string &d = args.ipa_masks_drop;
                while (s <= d.size()) {
                    size_t e = d.find(',', s);
                    if (e == std::string::npos) e = d.size();
                    if (e > s) dl.push_back(d.substr(s, e - s));
                    s = e + 1;
                }
            }
            for (auto &r : dl)
                if (r != "mw") names.push_back(r);
            long steps = 0;
            ipa = ipa_masks(m.rl, m.rlo, local, func_of, mbits_names(names), steps);
            if (std::find(dl.begin(), dl.end(), "mw") != dl.end())  // (tests only: every may-written x0-x7 always written)
                for (auto &kv : ipa) kv.second.mw = kv.second.w & 0xff;
            long nr = 0, nw = 0, nmw = 0;
            for (auto &kv : ipa) nr += kv.second.r == MALL, nw += kv.second.w == MALL, nmw += kv.second.mw != 0;
            fprintf(stderr, "%s: --ipa-masks: %zu functions masked, may-read all %ld, may-write all %ld, some must-write %ld, "
                            "%ld solver steps, %.0fs\n",
                    args.name.c_str(), local.size(), nr, nw, nmw, steps, now() - t1);
            m.ipa = &ipa;
            phase("ipa", t0);
        }
        if (args.regcall == "plan") {  // (regcall stage A: analysis only; the emitted C does not change)
            double t1 = now();
            IpaMap own;  // (without --ipa-masks the plan computes its masks for itself; the emit does not see them)
            if (!args.ipa_masks) {
                std::vector<uint64_t> local;
                for (auto &kv : entries)
                    if (!hle.count(kv.first) && m.is_local(kv.first, kv.second.end, kv.second.s.tables)) local.push_back(kv.first);
                long steps = 0;
                own = ipa_masks(m.rl, m.rlo, local, func_of, 0, steps);
            }
            RegcallCfg cfg;
            cfg.trust = args.regcall_abi == "trust";
            auto addr_list = [&](const std::string &path, const char *opt, std::set<uint64_t> &out) {
                if (path.empty()) return;
                std::ifstream lf(path);
                if (!lf) die(std::string(opt) + " " + path + ": cannot read");
                std::string line;
                long nin = 0, nother = 0;
                while (std::getline(lf, line)) {  // one guest entry per line: 0x<addr> or f_[<name>__]<addr>; '#' comments
                    size_t h = line.find('#');
                    if (h != std::string::npos) line.resize(h);
                    size_t b0 = line.find_first_not_of(" \t\r"), b1 = line.find_last_not_of(" \t\r");
                    if (b0 == std::string::npos) continue;
                    std::string w = line.substr(b0, b1 - b0 + 1), hx;
                    if (w.size() > 2 && w[0] == '0' && (w[1] == 'x' || w[1] == 'X')) hx = w.substr(2);
                    else if (w.compare(0, 2, "f_") == 0) {
                        size_t u = w.rfind("__");
                        hx = u == std::string::npos ? w.substr(2) : w.substr(u + 2);
                    }
                    if (hx.empty() || hx.size() > 16 || hx.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
                        die(std::string(opt) + " " + path + ": not a guest address: " + w);
                    uint64_t a = std::stoull(hx, nullptr, 16);
                    if (entries.count(a)) out.insert(a), nin++;
                    else nother++;  // (a port-wide list: another module's function, or not a function start here)
                }
                fprintf(stderr, "%s: %s: %ld function(s) of this module, %ld other line(s)\n", args.name.c_str(), opt, nin, nother);
            };
            addr_list(args.regcall_exact, "--regcall-exact", cfg.exact);
            addr_list(args.regcall_only, "--regcall-only", cfg.only);
            addr_list(args.regcall_skip, "--regcall-skip", cfg.skip);
            cfg.only_set = !args.regcall_only.empty();
            if (!args.regcall_weights.empty()) {
                std::ifstream wf(args.regcall_weights);
                if (!wf) die("--regcall-weights " + args.regcall_weights + ": cannot read");
                std::string a;
                uint64_t c;
                while (wf >> a >> c) cfg.weights[std::stoull(a, nullptr, 16)] = c;
            }
            std::vector<RegcallIn> rf;
            for (auto &kv : entries)
                {
                auto fi = m.funcs.find(kv.first);
                rf.push_back(RegcallIn{kv.first, kv.second.end, fi == m.funcs.end() ? nullptr : fi->second.get(), hle.count(kv.first) != 0,
                                       m.nonabi.count(kv.first) != 0, !kv.second.s.tables.empty(), m.patched(kv.first, kv.second.end)});
            }
            rcplan = regcall_plan(m.rl, m.rlo, rf, args.ipa_masks ? ipa : own, cfg, args.name);
            fprintf(stderr, "%s: --regcall plan: %ld of %ld local functions v2, %.0fs\n", args.name.c_str(), rcplan.n_v2, rcplan.n_local, now() - t1);
            phase("regcall", t0);
        }
    }
    {  // os.makedirs(outdir, exist_ok=True)
        const std::string &p = args.outdir;
        for (size_t i = 1; i <= p.size(); i++)
            if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0777);
    }
    std::string od = args.outdir + "/";
    if (args.nce_table) {
        nce_table(m, entries, hle, args.name, args.outdir);
        phase("nce", t0);
    } else {
        remove_if_exists(od + args.name + "_nce.c");  // (an earlier --nce-table run's table: never in a lifted-only build)
    }
    if (!args.census.empty()) {
        census(m, entries, args.name, args.census);
        phase("census", t0);
    }
    order.clear();
    for (auto &kv : entries) order.push_back(kv.first);
    if (args.guest_syms) {
        guest_syms(m.nso, m.rl.text, args.base, order, args.outdir, args.name, args.libsig_names);
        phase("names", t0);
    }
    // --fp-exact / --fp-list (owner 11-28): the module default and the functions lifted the other way. The list is
    // the player's local table (never committed): one function per line, a guest address (0x...), an f_<addr> /
    // f_<name>__<addr> C name, or a symbol / guest name from the dump; '#' starts a comment. Needs --vlocal (the
    // relaxed form lives in the function-local L_.fpcr); other functions stay exact.
    if (args.fp_exact == "relaxed" || !args.fp_list.empty()) {
        if (!(args.vlocal && args.regs != "mem" && m.lifter.simd_c()))
            fprintf(stderr, "%s: --fp-exact/--fp-list: no effect without --simd c --regs lazy|strict --vlocal (every function exact)\n", args.name.c_str());
        else {
            m.rlo.fp_any = true;
            m.rlo.fp_relaxed = args.fp_exact == "relaxed";
        }
        if (!args.fp_list.empty()) {
            std::ifstream lf(args.fp_list);
            if (!lf) die("--fp-list " + args.fp_list + ": cannot read");
            std::unordered_map<std::string, uint64_t> byname;
            for (auto &kv : GUEST_NAMES) byname.emplace(kv.second, kv.first);
            for (auto &sy : m.nso.syms)
                if (sy.shndx) byname.emplace(sy.name, args.base + sy.value);
            std::string line;
            long nl = 0, unknown = 0;
            while (std::getline(lf, line)) {
                size_t h = line.find('#');
                if (h != std::string::npos) line.resize(h);
                size_t b0 = line.find_first_not_of(" \t\r"), b1 = line.find_last_not_of(" \t\r");
                if (b0 == std::string::npos) continue;
                std::string w = line.substr(b0, b1 - b0 + 1);
                uint64_t a = 0;
                bool ok = false;
                auto hexv = [&](const std::string &t) {
                    if (t.empty() || t.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
                    a = std::stoull(t, nullptr, 16);
                    return true;
                };
                if (w.size() > 2 && w[0] == '0' && (w[1] == 'x' || w[1] == 'X')) ok = hexv(w.substr(2));
                else if (w.compare(0, 2, "f_") == 0) {
                    size_t u = w.rfind("__");
                    ok = hexv(u == std::string::npos ? w.substr(2) : w.substr(u + 2));
                }
                if (!ok) {
                    auto it = byname.find(w);
                    if (it != byname.end()) a = it->second, ok = true;
                }
                if (!ok || !entries.count(a)) {
                    unknown++;
                    fprintf(stderr, "%s: --fp-list: no function %s\n", args.name.c_str(), w.c_str());
                    continue;
                }
                m.rlo.fp_flip.insert(a), nl++;
            }
            fprintf(stderr, "%s: --fp-list: %ld function(s) lifted %s, %ld unknown\n", args.name.c_str(), nl,
                    args.fp_exact == "relaxed" ? "exact" : "relaxed", unknown);
        }
    }
    const std::string fp_def = std::string(m.rlo.fp_any ? "#define GL_FP_RELAX 1\n" : "") + (args.fp_count ? "#define GL_FP_COUNT 1\n" : "");
    if (args.limit && (size_t)args.limit < order.size()) order.resize((size_t)args.limit);
    long ncold = 0, nsplit = 0, npieces = 0;
    std::vector<uint64_t> vl_fns, cold_all;  // (--decisions)
    const std::set<uint64_t> cold_keep = args.cold_lines ? load_keep(args.cold_keep) : std::set<uint64_t>{};
    int nchunks = 0;
    size_t ci = 0;
    struct Pending {
        bool set = false;
        uint64_t a;
        std::vector<std::string> lines;
        std::vector<uint64_t> r;
    } pending;
    const std::string ATTR = "__attribute__((optnone, noinline)) ";
    // --cuts stable (stable-chunk-cuts): a chunk also ends before a function whose entry address hashes to 0 mod 128, once it holds
    // chunk_bytes/4 bytes of C; --chunk, --chunk-bytes and --big-fn still end a chunk as before. The cut depends on the addresses
    // only, so a change that resizes a function moves the cuts of its own chunk until the next hash cut, no further.
    const bool stable_cuts = args.cuts == "stable";
    const long cut_min_bytes = args.chunk_bytes / 4;
    auto cut_here = [](uint64_t a) {  // splitmix64 finaliser of the entry address
        a += 0x9e3779b97f4a7c15ull;
        a = (a ^ (a >> 30)) * 0xbf58476d1ce4e5b9ull;
        a = (a ^ (a >> 27)) * 0x94d049bb133111ebull;
        a ^= a >> 31;
        return (a & 127) == 0;
    };
    // --jobs N: functions are emitted by N threads a batch ahead of the chunking, which consumes them in order (the
    // output is the same for every N, as gen.py's forked workers)
    struct Emitted {
        std::vector<std::string> lines;
        std::vector<uint64_t> r;
        int nbase = 0;
        RlStats rst;
    };
    std::vector<Emitted> ebuf;
    size_t ebuf_lo = 0;
    long nbase_total = 0;
    RlStats rl_total;
    auto emit_one = [&](uint64_t a, Emitted &e) {
        const Entry &en = entries.at(a);
        e.lines = m.emit_function(a, en.end, en.s.labels, en.s.tables, hle, e.r, e.nbase, e.rst);
        auto gc = GUEST_COMMENTS.find(a);
        if (gc != GUEST_COMMENTS.end()) e.lines.insert(e.lines.begin(), "/* " + gc->second + " */");
        for (auto &l : e.lines) fn_refs(l, e.r);
    };
    auto fetch = [&](size_t idx) -> Emitted & {
        if (idx >= ebuf_lo + ebuf.size()) {
            size_t n = std::min(order.size() - idx, jobs == 1 ? (size_t)1 : jobs * 256);
            ebuf.assign(n, Emitted());
            ebuf_lo = idx;
            if (jobs == 1) {
                emit_one(order[idx], ebuf[0]);
            } else {
                std::atomic<size_t> next{0};
                std::vector<std::thread> th;
                for (size_t t = 0; t < jobs; t++)
                    th.emplace_back([&]() {
                        for (size_t k; (k = next++) < n;) emit_one(order[idx + k], ebuf[k]);
                    });
                for (auto &t : th) t.join();
            }
        }
        return ebuf[idx - ebuf_lo];
    };
    while (ci < order.size() || pending.set) {
        std::vector<std::string> body;
        std::set<uint64_t> refs;
        size_t size = 0;
        std::vector<uint64_t> fns, cold;
        while ((pending.set || ci < order.size()) && (long)fns.size() < args.chunk && (long)size < args.chunk_bytes) {
            if (stable_cuts && !fns.empty() && (long)size >= cut_min_bytes && cut_here(pending.set ? pending.a : order[ci])) break;
            uint64_t a;
            std::vector<std::string> lines;
            std::vector<uint64_t> r;
            if (pending.set) {
                a = pending.a, lines = std::move(pending.lines), r = std::move(pending.r);
                pending.set = false;
            } else {
                Emitted &e = fetch(ci);
                a = order[ci++];
                lines = std::move(e.lines), r = std::move(e.r);
                nbase_total += e.nbase;
                RlStats &s = e.rst;
                if (s.vlocal) vl_fns.push_back(a);  // (--decisions: emitted with function-local V registers)
                rl_total.vlocal += s.vlocal, rl_total.vlocal_off += s.vlocal_off, rl_total.vlocal_none += s.vlocal_none;
                rl_total.local_strict += s.local_strict, rl_total.local_lazy += s.local_lazy;
                rl_total.ipa_store_cut += s.ipa_store_cut, rl_total.ipa_reload_cut += s.ipa_reload_cut;
                rl_total.dead_insns += s.dead_insns, rl_total.leaf_noentry += s.leaf_noentry; rl_total.entry_edge += s.entry_edge; rl_total.sj_sites += s.sj_sites;
                rl_total.ipa_ret_add += s.ipa_ret_add;
                rl_total.fp_relaxed += s.fp_relaxed, rl_total.fp_exact += s.fp_exact;
            }
            size_t n = c_size(lines);
            if ((long)n > args.big_fn && !fns.empty()) {  // (a big function gets a file of its own)
                pending.set = true, pending.a = a, pending.lines = std::move(lines), pending.r = std::move(r);
                break;
            }
            if (args.cold_lines) {  // coldmark.is_cold
                long nl = 0;
                for (auto &l : lines) nl += (long)std::count(l.begin(), l.end(), '\n') + 1;
                if (nl > args.cold_lines && !cold_keep.count(a)) {
                    cold.push_back(a);
                    if (args.cold_split > 0 && nl > args.cold_split) {  // (--cold-split: pieces, see split_cold_fn)
                        ColdSplit s = split_cold_fn(lines, fname(a), a, args.cold_split, ATTR);
                        if (s.pieces) lines = std::move(s.lines), nsplit++, npieces += s.pieces;
                    }
                }
            }
            body.insert(body.end(), std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));
            size += n;
            fns.push_back(a);
            refs.insert(r.begin(), r.end());
            if ((long)n > args.big_fn) break;
        }
        if (m.rlo.fp_any) {  // (relaxed FZ, owner 11-29; simd.h GL_FPCR_HOST) a guest MSR FPCR also sets the host flush-to-zero
            static const std::string msr = " & 0x7c00000ull;", host = " GL_FPCR_HOST(c->fpcr);";
            for (auto &l : body)
                if (l.find("c->fpcr = ") != std::string::npos)
                    for (size_t p = l.find(msr); p != std::string::npos; p = l.find(msr, p + msr.size() + host.size()))
                        l.insert(p + msr.size(), host);
        }
        char nb[32];
        snprintf(nb, sizeof nb, "_%03d.c", nchunks);
        std::string path = od + args.name + nb;
        std::string text = fp_def + std::string(m.regs.empty() ? "" : "#include \"cpu_local.h\"\n") + "#include \"cpu.h\"\n" + (m.lifter.simd_c() ? "#include \"simd.h\"\n" : "");
        if (m.rlo.fp_relaxed) text += "#ifdef __clang__\n#pragma clang fp contract(fast)\n#endif\n";  // (owner 11-28: relaxed = -ffp-contract=fast; GCC C defaults to fast)
        std::sort(cold.begin(), cold.end());
        for (uint64_t a : cold) text += ATTR + "void " + fname(a) + "(Cpu *c);\n";  // coldmark.cold_protos
        ncold += (long)cold.size();
        cold_all.insert(cold_all.end(), cold.begin(), cold.end());
        for (uint64_t r : refs) text += "void " + fname(r) + "(Cpu *c);\n";
        std::vector<uint64_t> sf(fns);
        std::sort(sf.begin(), sf.end());
        for (auto &kv : hle)
            if (std::binary_search(sf.begin(), sf.end(), kv.first)) text += "void " + sanitize(kv.second) + "(Cpu *c);\n";
        for (size_t i = 0; i < body.size(); i++) {
            if (i) text += '\n';
            text += body[i];
        }
        text += '\n';
        write_if_changed(path, text);
        nchunks++;
        fprintf(stderr, "%s: progress %zu/%zu files %d\n", args.name.c_str(), ci, order.size(), nchunks);
    }
    phase("emit+chunks", t0);
    if (nbase_total) m.stats.add("baseline_fns", nbase_total);
    for (auto &kv : std::vector<std::pair<const char *, long>>{
             {"vlocal", rl_total.vlocal}, {"vlocal_off", rl_total.vlocal_off}, {"vlocal_none", rl_total.vlocal_none},
             {"local_strict", rl_total.local_strict}, {"local_lazy", rl_total.local_lazy},
             {"ipa_store_cut", rl_total.ipa_store_cut}, {"ipa_reload_cut", rl_total.ipa_reload_cut},
             {"ipa_ret_add", rl_total.ipa_ret_add}, {"fp_relaxed_fns", rl_total.fp_relaxed}, {"fp_exact_fns", rl_total.fp_exact}, {"dead_insns", rl_total.dead_insns}, {"leaf_noentry", rl_total.leaf_noentry}, {"entry_edge", rl_total.entry_edge}, {"setjmp_sites", rl_total.sj_sites}})
        if (kv.second) m.stats.add(kv.first, kv.second);
    if (DIR *d = opendir(args.outdir.c_str())) {  // an earlier run's extra chunks
        std::vector<std::string> rm;
        while (struct dirent *de = readdir(d)) {
            std::string fn = de->d_name, pre = args.name + "_";
            if (fn.size() == pre.size() + 5 && fn.compare(0, pre.size(), pre) == 0 && fn.compare(fn.size() - 2, 2, ".c") == 0 &&
                isdigit((unsigned char)fn[pre.size()]) && isdigit((unsigned char)fn[pre.size() + 1]) &&
                isdigit((unsigned char)fn[pre.size() + 2]) && atoi(fn.substr(pre.size(), 3).c_str()) >= nchunks)
                rm.push_back(od + fn);
        }
        closedir(d);
        for (auto &p : rm) unlink(p.c_str());
    }
    {
        std::string t = "#include \"cpu.h\"\n";
        for (uint64_t a : order) t += "void " + fname(a) + "(Cpu *c);\n";
        t += "const uint64_t " + args.name + "_fn_addrs[] = {\n";
        for (size_t i = 0; i < order.size(); i++) t += (i ? ",\n" : "") + hx(order[i]);
        t += "};\n";
        t += "const GuestFn " + args.name + "_fn_ptrs[] = {\n";
        for (size_t i = 0; i < order.size(); i++) t += (i ? ",\n" : "") + fname(order[i]);
        t += "};\n";
        t += "const uint64_t " + args.name + "_fn_count = " + std::to_string(order.size()) + ";\n";
        write_if_changed(od + args.name + "_table.c", t);
    }
    write_if_changed(od + "regs.txt", args.regs + "\n");
    // (preempt.txt only when not the default: GAMELIB_ID, Makefile check)
    if (args.regs != "mem" && args.preempt != "entry") write_if_changed(od + "preempt.txt", args.preempt + "\n");
    else remove_if_exists(od + "preempt.txt");
    // (fnprof.txt only with --fnprof: GAMELIB_ID, like preempt.txt)
    if (args.regs != "mem" && args.fnprof) write_if_changed(od + "fnprof.txt", "on\n");
    else remove_if_exists(od + "fnprof.txt");
    if (m.ipa) {  // (--ipa-masks: R and W per function, to bisect a wrong mask)
        std::string t = "# address\tmay-read before write\tmay-write\tmust-write (guest registers, through direct calls; * = all)\n";
        std::vector<uint64_t> ks;
        for (auto &kv : ipa) ks.push_back(kv.first);
        std::sort(ks.begin(), ks.end());
        for (uint64_t a : ks) {
            const Mask3 &mk = ipa.at(a);
            t += hexs(a) + "\t" + mtext(mk.r) + "\t" + mtext(mk.w) + "\t" + mtext(mk.mw) + "\n";
        }
        write_if_changed(od + "ipa_masks.tsv", t);
    } else {
        remove_if_exists(od + "ipa_masks.tsv");
    }
    remove_if_exists(od + "hot_order.txt");  // hottext.clear_side
    remove_if_exists(od + "hot.txt");
    if (args.cold_lines)
        write_if_changed(od + "cold.txt", "cold-lines " + std::to_string(args.cold_lines) + " keep " + keep_tag(args.cold_keep) + " marked " +
                                              std::to_string(ncold) + (args.cold_split > 0 ? " split " + std::to_string(args.cold_split) + " functions " + std::to_string(nsplit) + " pieces " + std::to_string(npieces) : std::string()) + "\n");
    else
        remove_if_exists(od + "cold.txt");
    if (!args.decisions.empty()) {
        std::vector<std::pair<uint64_t, uint64_t>> functions;
        std::map<uint64_t, Table> tables;
        std::vector<uint64_t> abi, nonabi, local, jts(m.jt_suspect.begin(), m.jt_suspect.end());
        for (auto &kv : entries) {
            functions.push_back({kv.first, kv.second.end});
            for (auto &t : kv.second.s.tables) tables[t.first] = t.second;
            if (abi_starts.count(kv.first)) abi.push_back(kv.first);
            if (m.nonabi.count(kv.first)) nonabi.push_back(kv.first);
        }
        if (!m.regs.empty())
            for (uint64_t a : order)
                if (!hle.count(a) && m.is_local(a, entries.at(a).end, entries.at(a).s.tables)) local.push_back(a);
        std::vector<uint64_t> none;
        write_decisions(args.decisions, args, hle, functions, tables, order, abi, jts, nonabi, local,
                        args.vlocal && args.regs != "mem" ? &vl_fns : &none, args.ipa_masks ? &ipa : nullptr, cold_all, m.stats,
                        args.regcall != "off" ? &rcplan : nullptr);
    }
    fprintf(stderr, "%s: wrote %d chunks, %.0fs total, %s\n", args.name.c_str(), nchunks, now() - t0, m.stats.text().c_str());
    if (JT_LOG) fclose(JT_LOG);
    phase("end", t0);
    fflush(stdout);
    fflush(stderr);
    exit(0);  // (from here: the module's maps and caches are not freed one by one, a second or more on a big module)
}

}  // namespace glgen

namespace glgen {

// --lift-words SIMD BASE FILE: every little-endian word of FILE lifted at BASE + 4i, one line each (the per-word text
// check against tools/gen-cpp-liftdump.py; tools/gen-cpp-cmp.sh words). Kinds as gen.py names them.
// --lift-words0 SIMD BASE FILE: the same records with the code text unchanged (newlines kept), each ended by a NUL
// byte instead of a newline (tests/oracle/test_simd.py reads it: the C text is compiled, so '|' must stay '|').
int lift_words(const std::string &simd, uint64_t base, const std::string &path, bool nul = false) {
    std::ifstream f(path, std::ios::binary);
    if (!f) die("cannot open " + path);
    std::vector<char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Lifter lf(base, simd);
    static const char *names[] = {"op", "asm", "b", "bcond", "bl", "blr", "br", "ret", "trap"};
    std::string out;
    for (size_t i = 0; i + 4 <= raw.size(); i += 4) {
        uint32_t w;
        memcpy(&w, &raw[i], 4);
        uint64_t pc = base + i;
        std::string line = hexs(pc) + " ";
        try {
            Insn ins = lf.lift(w, pc);
            line += names[(int)ins.kind];
            if (ins.kind == Kind::asm_) {
                try {
                    line += " " + emit_asm_batch({&ins.asm_});
                } catch (const Unsupported &e) {
                    line += std::string(" batch-unsupported ") + e.what();
                }
            } else if (ins.kind == Kind::op || ins.kind == Kind::trap) {
                line += " " + ins.code;
            } else if (ins.kind != Kind::ret) {
                line += " " + ins.target_text() + (ins.cond.empty() ? "" : " " + ins.cond);
            }
        } catch (const Unsupported &e) {
            line += std::string("unsupported ") + e.what();
        } catch (const GenError &e) {  // (Python's KeyError etc. in the lifter: gen.py and glgen-cpp both stop on it)
            std::string w = e.what();
            size_t p = w.find(": ");
            line += "pyerror " + (p == std::string::npos ? w : w.substr(0, p) + " " + w.substr(p + 2));
        }
        if (!nul)
            for (char &c : line)
                if (c == '\n') c = '|';
        out += line;
        out += nul ? '\0' : '\n';
        if (out.size() > (1 << 20)) fwrite(out.data(), 1, out.size(), stdout), out.clear();
    }
    fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}

}  // namespace glgen

#ifndef GLGEN_BUILD
#define GLGEN_BUILD "glgen-cpp (source build)"
#endif

// glgen [a64|a32] [--patches FILE | --no-patches] <gen.py arguments> (CONTRACTS r8 glgen form; mk/guestlifter.mk,
// tools/gamebuild), glgen --version. a64 is the default; a32 runs glgen/a32 (the port of guestlifter/a32/gen32.py; vfp32 on the vendored capstone).
// The build's other two readers, so make runs no Python: glgen profile <profile> <query> (profile.cpp, =
// guestlifter/profile.py) and glgen modalias <alias nso> <target nso> (modalias.cpp, = guestlifter/modalias.py).
namespace glgen { int lift_block(int argc, char **argv); int lift_one_a64(int argc, char **argv); }  // (defined at the end of this file)
int glgen32_lift_one(int argc, char **argv);  // glgen/a32/gen32.cpp: lift-one --arch a32
int glgen32_main(int argc, char **argv);  // glgen/a32/gen32.cpp: the A32 lane (P4)

int main(int argc, char **argv) {
    std::vector<char *> av(argv, argv + argc);
    if (av.size() == 2 && std::string(av[1]) == "--version") {
        printf("%s\n", GLGEN_BUILD);
        return 0;
    }
    if (av.size() > 1 && std::string(av[1]) == "a32") return glgen32_main(argc - 1, argv + 1);  // glgen/a32 (gen32.py)
    if (av.size() > 1 && std::string(av[1]) == "a64") av.erase(av.begin() + 1);
    av.push_back(nullptr);
    argc = (int)av.size() - 1;
    argv = av.data();
    try {
        if (argc > 1 && std::string(argv[1]) == "profile") return glgen::profile_main(argc - 1, argv + 1);
        if (argc > 1 && std::string(argv[1]) == "modalias") return glgen::modalias_main(argc - 1, argv + 1);
        if (argc == 2 && std::string(argv[1]) == "--cxxfilt") return glgen::cxxfilt_main();
        if (argc > 1 && std::string(argv[1]) == "lift-block") return glgen::lift_block(argc - 1, argv + 1);
        if (argc > 1 && std::string(argv[1]) == "lift-one") {
            for (int i = 2; i + 1 < argc; i++)
                if (std::string(argv[i]) == "--arch" && std::string(argv[i + 1]) == "a32") return glgen32_lift_one(argc - 1, argv + 1);
            return glgen::lift_one_a64(argc - 1, argv + 1);
        }
        if (argc == 5 && std::string(argv[1]) == "--lift-words")
            return glgen::lift_words(argv[2], strtoull(argv[3], nullptr, 0), argv[4]);
        if (argc == 5 && std::string(argv[1]) == "--lift-words0")
            return glgen::lift_words(argv[2], strtoull(argv[3], nullptr, 0), argv[4], true);
        return glgen::gen_main(argc, argv);
    } catch (const std::exception &e) {
        fprintf(stderr, "glgen: %s\n", e.what());
        return 2;
    }
}

namespace glgen {

// glgen lift-block [--simd c|asm] [--form mem|lazy] [--vlocal] [--plant ge-gt|minnm-min]: the T0 oracle's lifted arm
// (tests/t0, docs/oracle.md). stdin: one block per line, `<name> <pc> <word>...` (hex, 1-8 words, straight-line
// guest code). Each block becomes one synthetic function through the generator's own path (Module::scan +
// emit_function): the block's words, then `svc #0x7e5` (the capture: every guest register is in the Cpu struct at
// an SVC, in both forms) and `ret`. --form lazy lifts the function in the register-local form (rl_emit, what
// `regs = lazy` ports get for ABI functions; reads of x9-x17 before a write load from the struct there, as the
// nonabi rule would otherwise keep the function in the struct form); mem is the Cpu struct form. --plant breaks the
// emitted text on purpose (the self-test: the harness must catch it). stdout: a C file with `void <name>(Cpu *c)`
// per block and the table `T0_FNS[]` / `T0_NFNS` in input order.
int lift_block(int argc, char **argv) {
    std::string simd = "c", form = "mem", plant;
    bool vlocal = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--simd" && i + 1 < argc) simd = argv[++i];
        else if (a == "--form" && i + 1 < argc) form = argv[++i];
        else if (a == "--plant" && i + 1 < argc) plant = argv[++i];
        else if (a == "--vlocal") vlocal = true;
        else die("usage: glgen lift-block [--simd c|asm] [--form mem|lazy] [--vlocal] [--plant ge-gt|minnm-min] < blocks");
    }
    if (form != "mem" && form != "lazy") die("lift-block: --form mem|lazy");
    if (!plant.empty() && plant != "ge-gt" && plant != "minnm-min") die("lift-block: --plant ge-gt|minnm-min");
    std::string out = std::string(form == "lazy" ? "#include \"cpu_local.h\"\n" : "") + "#include \"cpu.h\"\n" +
                      (simd == "c" ? "#include \"simd.h\"\n" : "");
    std::vector<std::string> names;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream is(line);
        std::string name, pcs, ws;
        if (!(is >> name >> pcs)) continue;
        if (name[0] == '#') continue;
        uint64_t pc = strtoull(pcs.c_str(), nullptr, 16);
        std::vector<uint32_t> w;
        while (is >> ws) w.push_back((uint32_t)strtoul(ws.c_str(), nullptr, 16));
        if (w.empty() || w.size() > 8) die("lift-block: " + name + ": 1-8 words");
        w.push_back(0xD400FCA1u);  // svc #0x7e5 (the capture)
        w.push_back(0xD65F03C0u);  // ret
        Module m(w, pc, simd);
        if (form == "lazy") {
            m.regs = "lazy";
            m.rlo.vlocal = vlocal;
        }
        uint64_t end = pc + 4 * w.size();
        ScanResult s = m.scan(pc, end);
        std::vector<uint64_t> refs;
        int nbase = 0;
        RlStats rst;
        std::vector<std::string> lines = m.emit_function(pc, end, s.labels, s.tables, {}, refs, nbase, rst);
        std::string fn = fname(pc);
        for (auto &l : lines) {
            size_t p;
            while ((p = l.find(fn)) != std::string::npos) l.replace(p, fn.size(), name);
            if (plant == "ge-gt") {  // GE emitted as GT (the condition table's N == V becomes Z == 0 && N == V)
                while ((p = l.find("COND_GE(")) != std::string::npos) l.replace(p, 8, "COND_GT(");
            } else if (plant == "minnm-min") {  // FMINNM as FMIN (differs on a quiet NaN input only)
                while ((p = l.find("FOP_MINNM")) != std::string::npos) l.replace(p, 9, "FOP_MIN");
            }
            out += l + "\n";
        }
        names.push_back(name);
    }
    out += "typedef void (*T0Fn)(Cpu *);\nconst T0Fn T0_FNS[] = {";
    for (size_t i = 0; i < names.size(); i++) out += (i ? ", " : "") + names[i];
    out += std::string(names.empty() ? "0" : "") + "};\nconst int T0_NFNS = " + std::to_string(names.size()) + ";\n";
    fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}

// ---------------------------------------------------------------- glgen lift-one (the oracle insn layer's lifter)
// glgen lift-one --arch a64|a32 [--simd c|asm]: the lift-one protocol of tools/lift_one.py (tests/oracle/idiff.py,
// docs/oracle.md "Layer 0"), served by glgen's own lifters instead of the Python ones. stdin:
// `<pc> <word>` lines (hex, 0x optional); stdout: one JSON object per input line, in order:
//   {"pc": "0x...", "word": "0x...", "ok": true, "c": "<C statements>"}   (the struct form, falling through)
//   {"pc": "0x...", "word": "0x...", "ok": false, "why": "<reason>"}       (branch, ret, trap, unsupported ...)
static std::string lift_one_json(const std::string &s) {  // json.dumps of a str (ensure_ascii for control bytes; text is ASCII)
    std::string o = "\"";
    for (unsigned char ch : s) {
        if (ch == '"') o += "\\\"";
        else if (ch == '\\') o += "\\\\";
        else if (ch == '\n') o += "\\n";
        else if (ch == '\t') o += "\\t";
        else if (ch == '\r') o += "\\r";
        else if (ch < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", ch);
            o += b;
        } else o += (char)ch;
    }
    return o + "\"";
}

static int lift_one(const std::string &simd, const std::function<std::pair<bool, std::string>(uint64_t, uint32_t)> &one) {
    (void)simd;
    std::string line, out;
    while (std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string p0, p1;
        if (!(ss >> p0)) continue;
        if (!(ss >> p1)) die("lift-one: `<pc> <word>` lines");
        uint64_t pc = strtoull(p0.c_str(), nullptr, 16);
        uint32_t w = (uint32_t)strtoull(p1.c_str(), nullptr, 16);
        std::pair<bool, std::string> r;
        try {
            r = one(pc, w);
        } catch (const std::exception &e) {  // (a lifter crash on one word is that word's answer)
            r = {false, std::string("error ") + e.what()};
        }
        char hd[80];
        snprintf(hd, sizeof hd, "{\"pc\": \"0x%llx\", \"word\": \"0x%08x\", \"ok\": %s, ", (unsigned long long)pc, w,
                 r.first ? "true" : "false");
        out += hd + std::string(r.first ? "\"c\": " : "\"why\": ") + lift_one_json(r.second) + "}\n";
        if (out.size() > (1 << 16)) fwrite(out.data(), 1, out.size(), stdout), out.clear();
    }
    fwrite(out.data(), 1, out.size(), stdout);
    return 0;
}

int lift_one_a64(int argc, char **argv) {
    std::string simd = "c";
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--simd" && i + 1 < argc) simd = argv[++i];
        else if (a == "--arch" && i + 1 < argc) ++i;  // (a64 here; a32 goes to glgen a32 lift-one)
        else die("usage: glgen lift-one --arch a64|a32 [--simd c|asm] < 'pc word' lines");
    }
    if (simd != "c" && simd != "asm") die("lift-one: --simd c|asm");
    std::map<uint64_t, std::unique_ptr<Lifter>> lifters;  // (per 4 KiB page, as lift_one.py: ADRP bases)
    return lift_one(simd, [&](uint64_t pc, uint32_t w) -> std::pair<bool, std::string> {
        uint64_t page = pc & ~0xFFFull;
        auto &lf = lifters[page];
        if (!lf) lf = std::make_unique<Lifter>(page, simd);
        Insn ins;
        try {
            ins = lf->lift(w, pc);
        } catch (const Unsupported &e) {
            return {false, std::string("unsupported ") + e.what()};
        }
        if (ins.kind == Kind::op) return {true, ins.code};
        if (ins.kind == Kind::asm_) return {true, emit_asm_batch({&ins.asm_})};
        if (ins.kind == Kind::ret) return {false, "ret"};
        if (ins.kind == Kind::trap) return {false, "trap"};
        return {false, "branch"};
    });
}

}  // namespace glgen
