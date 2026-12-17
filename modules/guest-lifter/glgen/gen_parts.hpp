// guest-lifter C++ generator: the interfaces between the driver (gen.cpp), the names (names.cpp) and the
// register-local form (reglocal.cpp). SPDX-License-Identifier: MIT. guest-lifter's own code (first written as ports
// of the retired gen.py and reglocal.py; glgen's own output is the oracle (tools/glgen-corpus.sh: base vs tip, every output file compared)).
#pragma once

#include "glgen_internal.hpp"
#include "ir/func.hpp"

#include <functional>
#include <unordered_map>

namespace glgen {

// ---------------------------------------------------------------- Python text semantics

// len() of a str holding this UTF-8 text (code points)
size_t py_len(const std::string &s);
// a Unicode whitespace character (str.isspace / re \s) at s[i]: its length in bytes, else 0
size_t py_space_at(const std::string &s, size_t i);
// str.strip() (Unicode whitespace)
std::string py_strip(const std::string &s);
// re \w for one byte of UTF-8 text: ASCII [A-Za-z0-9_], and any non-ASCII byte (a letter in every name seen so far)
inline bool py_word(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80; }
// bytes.decode('utf-8', 'replace'): invalid sequences become U+FFFD (one per maximal subpart, as CPython)
std::string utf8_replace(const std::string &s);
// bytes.decode('latin1') written back as UTF-8
std::string latin1_to_utf8(const std::string &s);

void write_if_changed(const std::string &path, const std::string &text);

// ---------------------------------------------------------------- names (gen.py guest_syms and helpers)

// gen.GUEST_NAMES / GUEST_COMMENTS (filled once before the emit; read-only afterwards, so emit threads may read them)
extern std::unordered_map<uint64_t, std::string> GUEST_NAMES, GUEST_COMMENTS;

// gen.fname: f_<name>__<addr> (--guest-syms) or f_<addr>
std::string fname(uint64_t a);
// a function named setjmp (_setjmp, __setjmp, sigsetjmp, their PLT veneers): its calls get the returns-twice
// lowering (CONTRACTS r20, rt/sjlj_impl.h)
bool is_setjmp_fn(uint64_t a);

// the text section, as gen.Module holds it
struct TextView {
    uint64_t lo, hi;
    const std::vector<uint32_t> *words;
    bool in_text(uint64_t a) const { return lo <= a && a < hi && a % 4 == 0; }
    uint32_t word(uint64_t a) const {
        if (a < lo || a >= hi) throw GenError("IndexError: word outside the text");
        return (*words)[(a - lo) / 4];
    }
};

// gen.guest_syms (+ the opt-in --libsig-names TSV, "" = off; --llm-names is still refused by the option parser).
// entries: sorted.
void guest_syms(const Nso &n, const TextView &m, uint64_t base, const std::vector<uint64_t> &entries,
                const std::string &outdir, const std::string &name, const std::string &libsig_names = "");

// gen._short_name / gen._demangle (exposed for tests)
std::string short_name(const std::string &dem, size_t cap = 60);
std::vector<std::string> demangle(const std::vector<std::string> &names);
int cxxfilt_main();  // glgen-cpp --cxxfilt (names.cpp)
// glgen's demangler (demangle.cpp): GNU text for a "_Z..." or "_GLOBAL_[._$][DI]_..." word, on every C++ runtime
bool gnu_demangle(const char *m, std::string &out);
int profile_main(int argc, char **argv);   // glgen profile ... (profile.cpp)
int modalias_main(int argc, char **argv);  // glgen modalias ... (modalias.cpp)

// ---------------------------------------------------------------- patches as data, cold keep list (patches.cpp)

// one piece of a patch's text (patchdata._parts): literal text, ${fname 0xADDR}, ${cond}, ${target}
struct PatchPart {
    enum Kind { lit, fname, cond, target } kind = lit;
    std::string text;
    uint64_t addr = 0;
};
struct Patch {
    uint64_t addr = 0;
    bool has_expect = false;
    uint32_t expect = 0;
    std::vector<PatchPart> parts;
};
using PatchTable = std::map<uint64_t, Patch>;              // address -> patch (one build)
using PatchesByBuild = std::map<std::string, PatchTable>;  // build id (16 hex digits) -> its table
// patchdata.load: --patches files in order (a (build, addr) pair twice is an error)
PatchesByBuild load_patches(const std::vector<std::string> &paths);
// patchdata._patch.apply: the C text of patch p at a (the expected word checked first)
std::string apply_patch(const Patch &p, uint64_t a, const std::function<uint32_t(uint64_t)> &word,
                        const std::function<Insn(uint64_t)> &lift);
// coldmark.load_keep / keep_tag
std::set<uint64_t> load_keep(const std::string &path);
std::string keep_tag(const std::string &path);

// ---------------------------------------------------------------- register-local form (reglocal.py)

// the module as reglocal sees it (gen.Module's lift, word, in_text, hi)
struct RlModule {
    std::function<Insn(uint64_t)> lift;  // (the instruction in the register-local form: CWriter::local)
    TextView text;
    bool simd_c = false;           // (m.lifter.sc is not None)
};

// reglocal's module-wide settings (gen.main sets them from the arguments)
struct RlOpts {
    int ret_x = 8;                 // RET_X
    std::string preempt = "entry"; // PREEMPT: entry | lean | loop_edge
    bool fnprof = false;           // (L2e) --fnprof: every function gets the entry check (profile fnprof = on)
    bool vlocal = false;           // VLOCAL
    bool fp_any = false;           // (--fp-exact/--fp-list) some function of the module is relaxed: GL_FP_RELAX
    bool fp_relaxed = false;       // --fp-exact relaxed (the module default)
    std::set<uint64_t> fp_flip;    // --fp-list: functions lifted in the other mode
};

// per-function stats an emit adds to m.stats (merged by the driver in function order)
struct RlStats {
    long vlocal = 0, vlocal_off = 0, vlocal_none = 0, local_strict = 0, local_lazy = 0;
    long ipa_store_cut = 0, ipa_reload_cut = 0, ipa_ret_add = 0;
    long dead_insns = 0;  // (L2a) instructions not emitted: no label, after a b / br / ret / trap
    long fp_relaxed = 0, fp_exact = 0;  // (GL_FP_RELAX modules) vlocal FP functions per fp_exact mode
    long entry_edge = 0;  // functions whose entry check --preempt lean / loop_edge dropped (they call or loop; back edges check)
    long leaf_noentry = 0;  // (L2e) functions emitted without the entry check (no call, no exit, no back edge)
    long sj_sites = 0;  // (CONTRACTS r20) calls to setjmp emitted with the site record and host setjmp
};

// a jump table of gen.Module.scan: 'all' (every instruction a label) or its targets
struct Table {
    bool all = false;  // 'all': the whole function's labels
    std::vector<uint64_t> targets;
    explicit operator bool() const { return all || !targets.empty(); }  // (Python truth of the table value)
};
using JTables = std::map<uint64_t, Table>;  // br pc -> table

// the nonabi pass of gen.main, per function: its three questions on the function's block IR (ir/live.cpp)
struct RlAbi {
    bool exposed = false;          // fa.exposed_temps() non-empty
    bool clobbered = false;        // fa.clobbered_callee() non-empty
    std::vector<uint64_t> result_callees;  // fa.result_temp_calls()
};
RlAbi rl_abi(const ir::Func &f);

// IPA masks (ipa_masks): entry -> (R, W, MW); bit layout of reglocal.MREGS (x0-x30, sp, v0-v31: exactly 64 bits)
struct Mask3 {
    uint64_t r, w, mw;
};
using IpaMap = std::unordered_map<uint64_t, Mask3>;
constexpr uint64_t MALL = ~0ull;
uint64_t mbits_names(std::span<const std::string> names);
std::string mtext(uint64_t b);
// local: the local functions; func_of(a) -> the function's block IR (built once, ir::build_func)
IpaMap ipa_masks(const RlModule &m, const RlOpts &o, std::span<const uint64_t> local,
                 const std::function<const ir::Func &(uint64_t)> &func_of, uint64_t drop, long &steps);

// (regcall stage A, research/lift-regcall-20261202.md section 10) the register-call plan: analysis only, emits nothing
struct RegcallIn {
    uint64_t entry, end;
    const ir::Func *func;  // (the block IR; read for the local functions only: not HLE, nonabi, jump table or patched)
    bool hle, nonabi, jt, patched;
};
struct RegcallCfg {
    bool trust = true;                               // --regcall-abi trust|exact (owner 12-02: trust is the target)
    std::set<uint64_t> exact;                        // --regcall-exact FILE: guest entries that keep exact masks
    std::set<uint64_t> only, skip;                   // --regcall-only / --regcall-skip FILE (bisect)
    bool only_set = false;
    bool quiet = false;                              // (tests: no stderr summary)
    std::unordered_map<uint64_t, uint64_t> weights;  // --regcall-weights FILE (fnprof "addr count"): stats only
};
struct RegcallFn {
    const char *state = "v2";  // "v2" or the demotion reason
    uint64_t a = 0, rd = 0;    // the plan: argument mask passed, x2-x7 results demanded
    uint64_t r_exact = 0, r_trust = 0, w_exact = 0, w_trust = 0, rd_exact = 0, rd_trust = 0;
    bool forced_exact = false;
};
struct RegcallPlan {
    std::map<uint64_t, RegcallFn> fns;  // every local function
    uint64_t wide_ind = 0;              // x2-x7 results demanded at some blr site
    long n_v2 = 0, n_local = 0;
    // call-graph class of every function entry, for stage B's per-site choice (v2 call, preserve_none / musttail arm):
    // 'v' v2, 'd' local but demoted (v1), 'h' HLE, 'n' nonabi, 'j' jump table, 'p' patched; cls_of: 'o' = no entry
    std::unordered_map<uint64_t, char> cls;
    char cls_of(uint64_t t) const {
        auto it = cls.find(t);
        return it == cls.end() ? 'o' : it->second;
    }
};
RegcallPlan regcall_plan(const RlModule &m, const RlOpts &o, const std::vector<RegcallIn> &fns, const IpaMap &ipa,
                         const RegcallCfg &cfg, const std::string &name);

// reglocal.emit: C lines for one function in register-local form, from its block IR (the text of each instruction is
// lifted again as it is printed). refs: the lifted functions it names (m._refs).
std::vector<std::string> rl_emit(const RlModule &m, const RlOpts &o, const ir::Func &f,
                                 const std::vector<uint64_t> &labels, const JTables &tables, bool strict_mode,
                                 const std::set<uint64_t> &nonabi, const IpaMap *ipa, std::vector<uint64_t> &refs,
                                 RlStats &st);

}  // namespace glgen
