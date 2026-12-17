// glgen profile: the guestlifter.profile reader (CONTRACTS.md section 3) mk/guestlifter.mk calls at parse time.
// SPDX-License-Identifier: MIT. guest-lifter's own code: a port of guestlifter/profile.py (the developer oracle it
// must agree with: make profile-test runs both on every case), so a build reads its profile without Python
// (owner 11-21: no Python in builds).
//
//   glgen profile <profile> check            exit 1 with a message on an unknown key or a value this revision lacks
//   glgen profile <profile> get <key>        the value (default filled in), on one line
//   glgen profile <profile> modules          "name base" per line, profile order
//   glgen profile <profile> base <module>    the module's load address
//   glgen profile <profile> hle-modules      the modules the generator gets --hle for
//   glgen profile <profile> aliases          "alias target" per line (module_alias; none: no output)
//   glgen profile --rev                      the profile revision this reader knows (mk: is this glgen new enough)
//   glgen profile --relax-masks              the relaxation mask table (below): "key=value<TAB>glgen flags<TAB>fields<TAB>
//                                            T0 rule<TAB>note" per line; the exactness suites read their masked arms
//                                            from it (tests/difftest/difftest.py --relax, research/lift-overhead-20261127.md 4.4)
#include "gen_parts.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>

namespace glgen {

namespace {

constexpr int PROFILE_REV = 10;  // = profile.py PROFILE_REV

const char *const A32_KEYS[] = {"arch", "prefix", "modules", "exefs", "hle", "hle_modules", "regs", "gencold",
                                "gencold_keep", "guest_syms", "module_alias", "patches"};

struct Key {
    const char *name;
    const char *def;                    // nullptr: required
    const char *re;                     // a regex the value must match (fullmatch), or
    std::vector<const char *> allowed;  // the allowed values
};

// = profile.py KEYS, same order (the default fill and the messages follow it)
const std::vector<Key> &keys() {
    static const std::vector<Key> k = {
        {"arch", "a64", nullptr, {"a64", "a32"}},
        {"prefix", nullptr, "[A-Z][A-Z0-9_]*", {}},
        {"modules", nullptr, "(\\s*[a-z0-9_]+@0x[0-9a-fA-F]+)+\\s*", {}},
        {"exefs", "extracted/exefs", "\\S+", {}},
        {"hle", "", "\\S*", {}},
        {"hle_modules", "", "[a-z0-9_ ]*", {}},
        {"hle_keep", "", "\\S*", {}},
        {"patches", "tools/game_patches.tsv", "none|\\S+\\.(tsv|py)", {}},
        {"regs", "lazy", nullptr, {"mem", "lazy", "strict"}},
        {"vlocal", "auto", nullptr, {"auto", "0", "1"}},
        {"fp_exact", "exact", nullptr, {"exact", "relaxed"}},
        {"fp_exact_list", "", "\\S*", {}},
        {"simd", "auto", nullptr, {"auto", "asm", "c"}},
        {"gencold", "3000", "\\d+", {}},
        {"gencold_keep", "", "\\S*", {}},
        {"coldmode", "optnone", nullptr, {"optnone", "licm"}},
        {"coldsplit", "20000", "\\d+", {}},
        {"ret_regs", "8", "\\d+", {}},
        {"guest_syms", "on", nullptr, {"on", "off"}},
        {"preempt", "entry", nullptr, {"entry", "lean", "loop_edge"}},
        {"fnprof", "off", nullptr, {"on", "off"}},
        {"barrier", "off", nullptr, {"off"}},
        {"mod0_seeds", "skip", nullptr, {"skip", "keep"}},
        {"jt_window", "64", "[1-9][0-9]*", {}},
        {"adr_table", "on", nullptr, {"on", "off"}},
        {"adr_window", "48", "[1-9][0-9]*", {}},
        {"libsig", "", "\\S*", {}},
        {"llm_names", "", "\\S*", {}},
        {"module_alias", "", "(\\s*[a-z0-9_]+=[a-z0-9_]+)*\\s*", {}},
        {"sdk_bind", "off", "off|auto|[a-z][a-z0-9_.]*(,[a-z][a-z0-9_.]*)*", {}},
        {"sdk_bind_deny", "", "([a-z][a-z0-9_.]*(,[a-z][a-z0-9_.]*)*)?", {}},
        {"sdk_prune", "0", nullptr, {"0", "1", "2"}},
        {"prune_keep", "", "\\S*", {}},
    };
    return k;
}

// Relaxation masks (S0 item 4, research/lift-overhead-20261127.md 3.2 + 4.4): what a relaxation key may leave
// different from the exact build of the same form, in the difftest harness's field names (x<n>, v<n>, sp, nzcv,
// fpcr, fpsr, mem, dstk = the stack below the entry sp, trace = the call/SVC argument fold; tests/difftest/harness.c
// print_line). A relaxed arm is compared with the exact arm of the same options with ONLY these fields masked:
// anything else that differs is a FAIL. The mask lives here, next to the key's definition, never in a test runner;
// the stage that adds a key's flag adds or narrows its row in the same commit. Rows whose flag glgen does not have yet
// make their arm fail loudly (unknown option), never pass. `t0`: what the T0 arm of the key runs (all = every vector;
// default-fpcr = only vectors with the default FPCR, plus the key's must-FATAL vector).
struct Relax {
    const char *key;    // profile key=value (the relaxed setting; the key's default is the exact build)
    const char *flags;  // the glgen arguments that select it
    const char *dead;   // comma-separated harness fields the relaxation may change
    const char *t0;     // T0 rule
    const char *note;
};
const std::vector<Relax> &relax_table() {
    static const std::vector<Relax> r = {
        {"lr=host", "--lr host", "x30,dstk", "all",
         "R1: x30 in callees and the saved-LR slots go stale (no guest return-address stores); dstk is coarser than the "
         "saved-LR slots alone (harness follow-up: per-slot stack mask)"},
        {"callee_save_slots=skip", "--callee-save-slots skip", "dstk", "all",
         "R2: matched x19-x28/d8-d15 push/pop slots keep stale bytes (callee frames only, below the entry sp)"},
        {"stack_locals=on", "--stack-locals on", "dstk", "all",
         "R3: frame bytes of promoted (non-escaping) functions are not written"},
        {"fpcr=static", "--fpcr static", "", "default-fpcr",
         "R4 (x86): FPCR assumed at its thread-start value; a different msr fpcr FATALs (T0: default-FPCR vectors + one "
         "must-FATAL vector)"},
        {"preempt=loop_edge", "--preempt loop_edge", "", "all",
         "R5: no entry gate check; guest state is exact (scheduling only)"},
        {"excl=idiom", "--excl idiom", "excl", "all",
         "R6: matched LDXR/STXR loops as one host atomic; excl_addr/excl_val not updated (the harness does not print "
         "them yet: the arm compares everything else)"},
    };
    return r;
}

// sys.exit(msg): the message on stderr, exit status 1
struct Exit1 {
    std::string msg;
};
[[noreturn]] void die(const std::string &m) { throw Exit1{m}; }

std::string repr(const std::string &s) { return "'" + s + "'"; }

std::string allowed_text(const Key &k) {  // str() of the check: the regex, or the tuple
    if (k.re) return k.re;
    std::string s = "(";
    for (size_t i = 0; i < k.allowed.size(); i++) s += (i ? ", " : "") + repr(k.allowed[i]);
    return s + (k.allowed.size() == 1 ? ",)" : ")");
}

std::vector<std::string> split_ws(const std::string &s) {
    std::istringstream in(s);
    std::vector<std::string> v;
    for (std::string w; in >> w;) v.push_back(w);
    return v;
}

struct Profile {
    std::map<std::string, std::string> vals;
    std::vector<std::pair<std::string, std::string>> mods, aliases;
};

Profile load(const std::string &path) {
    std::ifstream f(path);
    if (!f) die("[Errno 2] No such file or directory: " + repr(path));
    Profile p;
    auto &vals = p.vals;
    std::string line;
    for (int n = 1; std::getline(f, line); n++) {
        line = py_strip(line.substr(0, line.find('#')));
        if (line.empty()) continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) die(path + ":" + std::to_string(n) + ": expected key = value");
        std::string k = py_strip(line.substr(0, eq)), v = py_strip(line.substr(eq + 1));
        auto it = std::find_if(keys().begin(), keys().end(), [&](const Key &x) { return k == x.name; });
        if (it == keys().end())
            die(path + ":" + std::to_string(n) + ": unknown key " + repr(k) + " (guest-lifter profile r" +
                std::to_string(PROFILE_REV) + ")");
        if (vals.count(k)) die(path + ":" + std::to_string(n) + ": " + k + " given twice");
        bool ok = it->re ? std::regex_match(v, std::regex(it->re))
                         : std::find(it->allowed.begin(), it->allowed.end(), v) != it->allowed.end();
        if (!ok) {
            std::string hint = !it->re && it->allowed.size() == 1
                                   ? " (reserved: this guest-lifter revision has only that value)" : "";
            die(path + ":" + std::to_string(n) + ": " + k + " = " + repr(v) + " not allowed; one of " +
                allowed_text(*it) + hint);
        }
        vals[k] = v;
    }
    if (vals.count("arch") && vals["arch"] == "a32") {
        // (profile.py walks vals in insertion order; the first key not read by a32 in file order is named)
        std::ifstream g(path);
        for (std::string l; std::getline(g, l);) {
            l = py_strip(l.substr(0, l.find('#')));
            if (l.empty()) continue;
            std::string k = py_strip(l.substr(0, l.find('=')));
            if (std::find_if(std::begin(A32_KEYS), std::end(A32_KEYS), [&](const char *a) { return k == a; }) ==
                std::end(A32_KEYS)) {
                std::string all;
                for (const char *a : A32_KEYS) all += (all.empty() ? "" : " ") + std::string(a);
                die(path + ": " + k + " is not read by the a32 frontend (arch = a32 reads: " + all + ")");
            }
        }
        if (vals.count("patches") && vals["patches"] != "none")
            die(path + ": patches = " + repr(vals["patches"]) + ": arch = a32 has no patch table (only patches = none)");
        if (!vals.count("regs")) vals["regs"] = "mem";
        if (vals["regs"] != "mem")
            die(path + ": arch = a32 has regs = mem only (the a32 frontend has no register-local mode)");
    }
    for (const Key &k : keys()) {
        if (vals.count(k.name)) continue;
        if (!k.def) die(path + ": " + k.name + " is required");
        vals[k.name] = k.def;
    }
    std::vector<std::string> names;
    for (const std::string &m : split_ws(vals["modules"])) {
        size_t at = m.find('@');
        p.mods.push_back({m.substr(0, at), m.substr(at + 1)});
        names.push_back(m.substr(0, at));
    }
    auto has = [&](const std::string &x) { return std::find(names.begin(), names.end(), x) != names.end(); };
    auto index = [&](const std::string &x) { return std::find(names.begin(), names.end(), x) - names.begin(); };
    for (const std::string &h : split_ws(vals["hle_modules"]))
        if (!has(h)) die(path + ": hle_modules names " + repr(h) + ", not in modules");
    if (!vals["hle_keep"].empty() && vals["hle"].empty())
        die(path + ": hle_keep needs an hle list (a kept body is a function of the hle list)");
    // aliases(): both in modules, the target before the alias, a target never an alias itself, each alias once
    std::vector<std::string> al;
    for (const std::string &pr : split_ws(vals["module_alias"])) {
        size_t eq = pr.find('=');
        p.aliases.push_back({pr.substr(0, eq), pr.substr(eq + 1)});
        al.push_back(pr.substr(0, eq));
    }
    for (auto &[a, t] : p.aliases) {
        for (const std::string &x : {a, t})
            if (!has(x)) die(path + ": module_alias names " + repr(x) + ", not in modules");
        if (a == t || std::count(al.begin(), al.end(), t) || std::count(al.begin(), al.end(), a) > 1)
            die(path + ": module_alias " + a + "=" + t + ": each alias once, of a module that is not an alias itself");
        if (index(t) > index(a))
            die(path + ": module_alias " + a + "=" + t +
                ": the target must come before the alias in modules (lookup order)");
    }
    return p;
}

const char *USAGE =
    "usage: glgen profile <profile> check | get <key> | modules | base <module> | hle-modules | aliases\n"
    "       glgen profile --rev\n";

}  // namespace

int profile_main(int argc, char **argv) {  // argv[0] = "profile"
    try {
        if (argc == 2 && std::string(argv[1]) == "--rev") {
            printf("%d\n", PROFILE_REV);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--relax-masks") {
            for (const Relax &x : relax_table()) printf("%s\t%s\t%s\t%s\t%s\n", x.key, x.flags, x.dead, x.t0, x.note);
            return 0;
        }
        if (argc < 3) die(USAGE);
        Profile p = load(argv[1]);
        std::string q = argv[2];
        if (q == "check") return 0;  // (extra words ignored, as profile.py does)
        if (q == "get" && argc == 4) {
            std::string k = argv[3];
            if (!p.vals.count(k)) die("unknown key " + repr(k));
            printf("%s\n", p.vals[k].c_str());
        } else if (q == "modules" && argc == 3) {
            for (auto &[name, base] : p.mods) printf("%s %s\n", name.c_str(), base.c_str());
        } else if (q == "base" && argc == 4) {
            for (auto &[name, base] : p.mods)
                if (name == argv[3]) {
                    printf("%s\n", base.c_str());
                    return 0;
                }
            die("no module " + repr(argv[3]));
        } else if (q == "hle-modules" && argc == 3) {
            printf("%s\n", p.vals["hle_modules"].c_str());
        } else if (q == "aliases" && argc == 3) {
            for (auto &[a, t] : p.aliases) printf("%s %s\n", a.c_str(), t.c_str());
        } else {
            die(USAGE);
        }
        return 0;
    } catch (const Exit1 &e) {
        fprintf(stderr, "%s%s", e.msg.c_str(), e.msg.empty() || e.msg.back() != '\n' ? "\n" : "");
        return 1;
    }
}

}  // namespace glgen
