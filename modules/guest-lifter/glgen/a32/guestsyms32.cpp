// glgen/a32/guestsyms32.cpp: guestlifter/a32/guestsyms32.py (--guest-syms: f_<name>__<addr> names, comment lines and
// <module>_guest_syms.tsv). Names come from the user's own game files at generate time only. The regular expressions
// of the Python file are hand scanners here with the same results; demangling is glgen's in-process c++filt text
// (names.cpp; the Python pipes through c++filt / llvm-cxxfilt). SPDX-License-Identifier: MIT
#include "a32.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <tuple>
#include <cctype>

namespace glgen32 {
namespace syms {

std::unordered_map<uint32_t, std::string> GUEST_NAMES, GUEST_COMMENTS;

std::string fname(uint32_t a) {
    auto it = GUEST_NAMES.find(a);
    if (it != GUEST_NAMES.end() && !it->second.empty()) return "f_" + it->second + "__" + hexs(a);
    return "f_" + hexs(a);
}

namespace {

size_t u8len(const std::string &s) {  // len() of a str: code points
    size_t n = 0;
    for (unsigned char ch : s) n += (ch & 0xC0) != 0x80;
    return n;
}
bool is_space(unsigned char ch) { return ch == ' ' || (ch >= 0x09 && ch <= 0x0d) || (ch >= 0x1c && ch <= 0x1f); }
bool is_word(unsigned char ch) { return isalnum(ch) || ch == '_' || ch >= 0x80; }  // (\w; non-ASCII: letters in practice)
std::string strip(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && is_space((unsigned char)s[b])) b++;
    while (e > b && is_space((unsigned char)s[e - 1])) e--;
    return s.substr(b, e - b);
}
bool starts(const std::string &s, const char *p) { return s.compare(0, strlen(p), p) == 0; }
std::string replace_all(const std::string &s, const std::string &f, const std::string &t) {
    std::string o;
    size_t p = 0, q;
    while ((q = s.find(f, p)) != std::string::npos) { o.append(s, p, q - p); o += t; p = q + f.size(); }
    o.append(s, p, std::string::npos);
    return o;
}

const char *op_name(const std::string &g) {
    static const std::pair<const char *, const char *> OPS[] = {
        {"==", "eq"}, {"!=", "ne"}, {"<=", "le"}, {">=", "ge"}, {"<<=", "shl_assign"}, {">>=", "shr_assign"}, {"<<", "shl"},
        {">>", "shr"}, {"<", "lt"}, {">", "gt"}, {"+=", "add_assign"}, {"-=", "sub_assign"}, {"*=", "mul_assign"},
        {"/=", "div_assign"}, {"%=", "mod_assign"}, {"&=", "and_assign"}, {"|=", "or_assign"}, {"^=", "xor_assign"},
        {"++", "inc"}, {"--", "dec"}, {"->*", "arrow_star"}, {"->", "arrow"}, {"()", "call"}, {"[]", "index"}, {"&&", "land"},
        {"||", "lor"}, {"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"}, {"%", "mod"}, {"&", "and"}, {"|", "or"}, {"^", "xor"},
        {"~", "compl"}, {"!", "not"}, {"=", "assign"}, {",", "comma"}, {"new[]", "new_array"}, {"delete[]", "delete_array"},
        {"new", "new"}, {"delete", "delete"}};
    for (auto &o : OPS)
        if (g == o.first) return o.second;
    return "op";
}

// _OP_RE at s[j] (after `operator\s*`): the length of the first alternative that matches, 0 if none.
size_t op_alt(const std::string &s, size_t j) {
    auto at = [&](size_t k) -> int { return k < s.size() ? (unsigned char)s[k] : -1; };
    auto lit = [&](const char *p) { return s.compare(j, strlen(p), p) == 0; };
    auto wb_after = [&](size_t k) { return k >= s.size() || !is_word((unsigned char)s[k]); };
    if (lit("new[]")) return 5;
    if (lit("delete[]")) return 8;
    if (lit("new") && wb_after(j + 3)) return 3;
    if (lit("delete") && wb_after(j + 6)) return 6;
    if (lit("->*")) return 3;
    if (lit("<<=") || lit(">>=")) return 3;
    if (lit("()") || lit("[]") || lit("->") || lit("<<") || lit(">>")) return 2;
    if (at(j) > 0 && strchr("=!<>+-*/%&|^", at(j)) && at(j + 1) == '=') return 2;
    if (lit("++") || lit("--") || lit("&&") || lit("||")) return 2;
    if (at(j) >= 0 && at(j) != 0 && strchr("-+*/%&|^~!=<>,", at(j))) return 1;
    return 0;
}

std::string sub_ops(const std::string &s) {  // _OP_RE.sub(...)
    std::string o;
    size_t p = 0;
    while (true) {
        size_t i = s.find("operator", p);
        bool matched = false;
        while (i != std::string::npos) {
            size_t j = i + 8;
            while (j < s.size() && is_space((unsigned char)s[j])) j++;
            size_t n = op_alt(s, j);
            if (n) {
                o.append(s, p, i - p);
                o += "operator_";
                o += op_name(s.substr(j, n));
                p = j + n;
                matched = true;
                break;
            }
            i = s.find("operator", i + 1);
        }
        if (!matched) {
            o.append(s, p, std::string::npos);
            return o;
        }
    }
}

std::string sub_conv(const std::string &s) {  // re.sub(r'operator\s+([A-Za-z_][\w:]*)', r'operator_\1', s)
    std::string o;
    size_t p = 0, i;
    while ((i = s.find("operator", p)) != std::string::npos) {
        size_t j = i + 8, k = j;
        while (k < s.size() && is_space((unsigned char)s[k])) k++;
        if (k > j && k < s.size() && (isalpha((unsigned char)s[k]) || s[k] == '_')) {
            size_t e = k + 1;
            while (e < s.size() && (is_word((unsigned char)s[e]) || s[e] == ':')) e++;
            o.append(s, p, i - p);
            o += "operator_";
            o.append(s, k, e - k);
            p = e;
        } else {
            o.append(s, p, i + 1 - p);
            p = i + 1;
        }
    }
    o.append(s, p, std::string::npos);
    return o;
}

std::string sanitize_part(const std::string &p) {  // re.sub('_+', '_', re.sub('[^A-Za-z0-9_]', '_', p)).strip('_')
    std::string a;
    for (size_t i = 0; i < p.size(); i++) {
        unsigned char ch = (unsigned char)p[i];
        if ((ch & 0xC0) == 0x80) continue;  // (one '_' per code point)
        a += (isalnum(ch) && ch < 0x80) || ch == '_' ? (char)ch : '_';
    }
    std::string b;
    for (char ch : a)
        if (!(ch == '_' && !b.empty() && b.back() == '_')) b += ch;
    size_t s = 0, e = b.size();
    while (s < e && b[s] == '_') s++;
    while (e > s && b[e - 1] == '_') e--;
    return b.substr(s, e - s);
}

std::vector<std::string> split(const std::string &s, const std::string &sep) {
    std::vector<std::string> v;
    size_t p = 0, q;
    while ((q = s.find(sep, p)) != std::string::npos) { v.push_back(s.substr(p, q - p)); p = q + sep.size(); }
    v.push_back(s.substr(p));
    return v;
}

std::string short_name(const std::string &dem, size_t cap = 60) {
    std::string s = replace_all(dem, "(anonymous namespace)", "anon");
    s = sub_conv(sub_ops(s));
    std::string out;
    int depth = 0;
    for (char ch : s) {
        if (ch == '<' || ch == '{') depth++;
        else if (ch == '>' || ch == '}') depth = std::max(0, depth - 1);
        else if (depth == 0) {
            if (ch == '(') break;
            out += ch;
        }
    }
    s = strip(out);
    if (s.find(' ') != std::string::npos) s = split(s, " ").back();
    std::vector<std::string> parts;
    for (auto &p : split(s, "::"))
        if (!p.empty()) parts.push_back(p);
    if (parts.size() >= 2 && parts.back() == parts[parts.size() - 2]) parts.back() = "ctor";
    else if (parts.size() >= 2 && parts.back() == "~" + parts[parts.size() - 2]) parts.back() = "dtor";
    std::vector<std::string> clean;
    for (auto &p : parts) {
        std::string c = sanitize_part(p);
        if (!c.empty()) clean.push_back(c);
    }
    if (clean.empty()) clean.push_back("fn");
    std::vector<std::string> keep{clean.back().substr(0, cap)};  // (ASCII after sanitize_part: bytes = code points)
    for (size_t i = clean.size() - 1; i-- > 0;) {
        size_t sum = 0;
        for (auto &k : keep) sum += k.size() + 1;
        if (sum + clean[i].size() > cap) break;
        keep.insert(keep.begin(), clean[i]);
    }
    std::string r;
    for (size_t i = 0; i < keep.size(); i++) r += (i ? "_" : "") + keep[i];
    return r;
}

struct PreferKey {  // _prefer: (0 if C2/D2, 1), len, name
    int c2;
    size_t len;
    const std::string *s;
    bool operator<(const PreferKey &o) const {
        if (c2 != o.c2) return c2 < o.c2;
        if (len != o.len) return len < o.len;
        return *s < *o.s;
    }
};
PreferKey prefer(const std::string &m) {
    bool c2 = m.find("C2E") != std::string::npos || m.find("D2E") != std::string::npos || m.find("C2I") != std::string::npos;
    return {c2 ? 0 : 1, u8len(m), &m};
}

std::string leaf(const std::string &dem) {
    int depth = 0;
    size_t cut = dem.size();
    for (size_t i = 0; i < dem.size(); i++) {
        char ch = dem[i];
        if (ch == '<') depth++;
        else if (ch == '>') depth--;
        else if (ch == '(' && depth == 0) { cut = i; break; }
    }
    std::string s = dem.substr(0, cut);
    depth = 0;
    long last = -1;
    for (size_t i = 0; i + 1 < s.size(); i++) {
        if (s[i] == '<') depth++;
        else if (s[i] == '>') depth--;
        else if (s[i] == ':' && s[i + 1] == ':' && depth == 0) last = (long)i;
    }
    std::string lf = last >= 0 ? s.substr((size_t)last + 2) : s;
    return starts(lf, "~") ? "~" : lf;
}

// demangled forms, one batch: glgen's in-process c++filt text (names.cpp), the same on every OS and C++ runtime
// (guestsyms32.py pipes the names through c++filt / llvm-cxxfilt)
std::vector<std::string> demangle(const std::vector<std::string> &names) { return glgen::demangle(names); }

std::string latin1_to_utf8(const uint8_t *p, size_t n) {
    std::string o;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c < 0x80) o += (char)c;
        else { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 0x3F)); }
    }
    return o;
}

struct Vt {
    int64_t h;
    std::optional<std::string> cls;
    std::vector<std::optional<int64_t>> slots;
};

std::vector<Vt> vtables(Module &m, int64_t base) {
    Nso32 &n = m.nso;
    std::map<int64_t, std::pair<uint32_t, uint32_t>> allr;
    for (auto &r : n.relocs) allr[r.off] = {r.type, r.add};
    int64_t d0 = n.rodata.first, d1 = (int64_t)n.data.first + n.data.second;
    auto is_slot = [&](int64_t p) {
        auto it = allr.find(p);
        return it != allr.end() && (it->second.first == R_ARM_ABS32 ||
                                    (it->second.first == R_ARM_RELATIVE && m.in_text(base + (it->second.second & ~1u))));
    };
    std::map<int64_t, std::string> objs;
    for (auto &s : n.syms)
        if (s.shndx && (s.info & 0xF) == 1 && starts(s.name, "_ZTV")) objs[s.value] = s.name;
    std::vector<Vt> vts;
    std::set<int64_t> seen;
    std::map<size_t, std::string> ti_names;
    for (auto &kv : allr) {
        int64_t p = kv.first;
        if (seen.count(p) || !is_slot(p) || is_slot(p - 4)) continue;
        int64_t h = p - 8;
        if (h < (int64_t)n.rodata.first || allr.count(h)) continue;
        uint32_t top = n.u32(h);
        if (!(top == 0 || top >= 0xFFFF0000u)) continue;
        int64_t ti = 0;
        auto t4 = allr.find(h + 4);
        if (t4 != allr.end()) {
            if (t4->second.first != R_ARM_RELATIVE) continue;
            ti = t4->second.second;
        } else if (n.u32(h + 4)) {
            continue;
        }
        Vt v;
        v.h = h;
        int64_t q = p;
        while (is_slot(q)) {
            auto &t = allr[q];
            if (t.first == R_ARM_RELATIVE) v.slots.push_back(base + (t.second & ~1u));
            else v.slots.push_back(std::nullopt);
            seen.insert(q);
            q += 4;
        }
        if (ti) {
            auto tt = allr.find(ti + 4);
            if (tt != allr.end() && tt->second.first == R_ARM_RELATIVE && d0 <= tt->second.second && tt->second.second < d1) {
                int64_t o = tt->second.second;
                int64_t lim = std::min<int64_t>(o + 4096, (int64_t)n.image.size());
                int64_t e = -1;
                if (o <= (int64_t)n.image.size()) {
                    const void *z = o < lim ? memchr(n.image.data() + o, 0, (size_t)(lim - o)) : nullptr;
                    if (z) e = (const uint8_t *)z - n.image.data();
                }
                if (e > o) ti_names[vts.size()] = "_Z" + latin1_to_utf8(n.image.data() + o, (size_t)(e - o));
            }
        }
        auto ob = objs.find(h);
        if (ob != objs.end()) v.cls = ob->second;
        vts.push_back(std::move(v));
    }
    std::vector<std::pair<size_t, std::string>> keys(ti_names.begin(), ti_names.end());
    for (size_t i = 0; i < vts.size(); i++)
        if (vts[i].cls && !vts[i].cls->empty() && !ti_names.count(i)) keys.push_back({i, *vts[i].cls});
    std::vector<std::string> nm;
    for (auto &k : keys) nm.push_back(k.second);
    std::vector<std::string> dem = demangle(nm);
    for (size_t j = 0; j < keys.size(); j++) {
        std::string d = dem[j];
        if (starts(d, "vtable for ")) d = d.substr(11);
        if (d != keys[j].second) vts[keys[j].first].cls = d;
        else vts[keys[j].first].cls = std::nullopt;
    }
    return vts;
}

struct VsOut {
    std::string desc, note;
};

std::map<int64_t, VsOut> vslot_names(Module &m, int64_t base, const std::set<uint32_t> &entries,
                                     const std::map<int64_t, std::string> &named_dem) {
    std::vector<Vt> vts = vtables(m, base);
    std::map<std::pair<int64_t, size_t>, std::vector<size_t>> idx;
    for (size_t vi = 0; vi < vts.size(); vi++)
        for (size_t k = 0; k < vts[vi].slots.size(); k++)
            if (vts[vi].slots[k]) idx[{*vts[vi].slots[k], k}].push_back(vi);
    struct Rank {
        int a, b;
        size_t vi, k;
        bool operator<(const Rank &o) const { return std::tie(a, b, vi, k) < std::tie(o.a, o.b, o.vi, o.k); }
    };
    std::map<int64_t, std::pair<Rank, VsOut>> out;
    auto in_entries = [&](int64_t g) { return g >= 0 && g <= 0xFFFFFFFFll && entries.count((uint32_t)g); };
    for (size_t vi = 0; vi < vts.size(); vi++) {
        const Vt &vt = vts[vi];
        std::map<size_t, long> shares;
        for (size_t k = 0; k < vt.slots.size(); k++) {
            if (!vt.slots[k]) continue;
            auto &l = idx[{*vt.slots[k], k}];
            if (l.size() <= 60)
                for (size_t vj : l)
                    if (vj != vi) shares[vj]++;
        }
        for (size_t k = 0; k < vt.slots.size(); k++) {
            if (!vt.slots[k]) continue;
            int64_t g = *vt.slots[k];
            if (!in_entries(g) || named_dem.count(g)) continue;
            std::map<std::string, long> votes;
            for (auto &sv : shares) {
                const auto &s2 = vts[sv.first].slots;
                if (k < s2.size() && s2[k] && *s2[k] != g) {
                    auto nd = named_dem.find(*s2[k]);
                    if (nd != named_dem.end()) votes[leaf(nd->second)] += sv.second;
                }
            }
            std::string lf;
            if (!votes.empty()) {
                const std::pair<const std::string, long> *top = nullptr;
                for (auto &v : votes)
                    if (!top || v.second > top->second) top = &v;  // (-count, leaf): the map is in leaf order
                lf = top->first == "~" ? "dtor" : top->first;
            }
            std::string owner = (vt.cls && !vt.cls->empty()) ? *vt.cls : cat("vt", vi);
            bool has_cls = vt.cls && !vt.cls->empty();
            std::string desc = !lf.empty() ? cat(owner, "::", lf) : cat(owner, "::", has_cls ? "vslot" : "slot", k);
            Rank rank{lf.empty() ? 1 : 0, has_cls ? 0 : 1, vi, k};
            auto it = out.find(g);
            if (it == out.end() || rank < it->second.first) {
                std::string note = cat("vtable 0x", hexs((uint64_t)(base + vt.h)), " slot ", k, !lf.empty() ? " (override)" : "");
                out[g] = {rank, {desc, note}};
            }
        }
    }
    std::map<int64_t, VsOut> r;
    for (auto &kv : out) r[kv.first] = kv.second.second;
    return r;
}

struct Row {
    int64_t a;
    uint32_t sz;
    std::string mn, dm;
    int ch;
    std::string src;
    bool operator<(const Row &o) const { return std::tie(a, sz, mn, dm, ch, src) < std::tie(o.a, o.sz, o.mn, o.dm, o.ch, o.src); }
};

}  // namespace

void guest_syms(Module &m, uint32_t base_u, const std::set<uint32_t> &entries, const std::string &outdir, const std::string &name) {
    int64_t base = base_u;
    auto in_entries = [&](int64_t g) { return g >= 0 && g <= 0xFFFFFFFFll && entries.count((uint32_t)g); };
    std::map<int64_t, std::map<std::string, uint32_t>> by_addr;
    for (auto &s : m.nso.syms)
        if (!s.name.empty() && s.shndx && (s.info & 0xF) == STT_FUNC) by_addr[base + (s.value & ~1u)][s.name] = s.size;
    m.fn_syms = by_addr;
    std::map<int64_t, std::string> plt;
    for (auto &kv : m.names)
        if (in_entries(kv.first) && !m.fn_syms.count(kv.first) && !by_addr.count(kv.first)) plt[kv.first] = kv.second;
    std::set<std::string> nameset;
    for (auto &kv : by_addr)
        for (auto &s : kv.second) nameset.insert(s.first);
    for (auto &kv : plt) nameset.insert(kv.second);
    std::vector<std::string> names(nameset.begin(), nameset.end());
    std::vector<std::string> dl = demangle(names);
    std::map<std::string, std::string> dem;
    for (size_t i = 0; i < names.size(); i++) dem[names[i]] = dl[i];
    std::vector<Row> rows;
    std::map<int64_t, std::string> named_dem;
    for (auto &kv : by_addr) {
        int64_t a = kv.first;
        std::vector<const std::string *> cands;
        for (auto &s : kv.second) cands.push_back(&s.first);
        std::stable_sort(cands.begin(), cands.end(), [](const std::string *x, const std::string *y) { return prefer(*x) < prefer(*y); });
        named_dem[a] = dem[*cands[0]];
        if (in_entries(a)) {
            GUEST_NAMES[(uint32_t)a] = short_name(dem[*cands[0]]);
            GUEST_COMMENTS[(uint32_t)a] = dem[*cands[0]];
        }
        for (size_t i = 0; i < cands.size(); i++)
            rows.push_back({a, kv.second.at(*cands[i]), *cands[i], dem[*cands[i]], (i == 0 && in_entries(a)) ? 1 : 0, "sym"});
    }
    for (auto &kv : plt) {
        uint32_t a = (uint32_t)kv.first;
        GUEST_NAMES[a] = "plt_" + short_name(dem[kv.second], 56);
        GUEST_COMMENTS[a] = "PLT veneer: " + dem[kv.second];
        rows.push_back({kv.first, 0, kv.second, dem[kv.second], 1, "plt"});
    }
    std::map<int64_t, VsOut> vs;
    for (auto &kv : vslot_names(m, base, entries, named_dem))
        if (!GUEST_NAMES.count((uint32_t)kv.first)) vs[kv.first] = kv.second;
    for (auto &kv : vs) {
        uint32_t a = (uint32_t)kv.first;
        GUEST_NAMES[a] = short_name(kv.second.desc);
        GUEST_COMMENTS[a] = kv.second.desc + " (" + kv.second.note + ")";
        rows.push_back({kv.first, 0, "", kv.second.desc, 1, "vslot"});
    }
    for (auto &kv : GUEST_COMMENTS) kv.second = replace_all(kv.second, "*/", "* /");
    std::sort(rows.begin(), rows.end());
    std::string tsv = "addr\tsize\tmangled\tdemangled\tc_name\tchosen\tsource\n";
    for (auto &r : rows)
        tsv += cat(hexs((uint64_t)r.a), "\t", hexs(r.sz), "\t", r.mn, "\t", r.dm, "\t", in_entries(r.a) ? fname((uint32_t)r.a) : std::string(),
                   "\t", r.ch, "\t", r.src, "\n");
    write_if_changed(outdir + "/" + name + "_guest_syms.tsv", tsv);
    long nsym = 0, named_cls = 0, overrides = 0;
    for (auto &kv : by_addr) nsym += in_entries(kv.first);
    for (auto &kv : vs) {
        named_cls += !starts(kv.second.desc, "vt");
        overrides += kv.second.note.size() >= 11 && kv.second.note.compare(kv.second.note.size() - 10, 10, "(override)") == 0;
    }
    std::cerr << name << ": --guest-syms: " << GUEST_NAMES.size() << " of " << entries.size() << " functions named: sym " << nsym
              << ", plt " << plt.size() << ", vslot " << vs.size() << " (" << named_cls << " in a named class, " << overrides
              << " overrides); nameless " << (long)entries.size() - (long)GUEST_NAMES.size() << " (sym only: " << (long)entries.size() - nsym
              << ")\n";
}

// c_size: bytes of C as written without --guest-syms (no comment line, f_<addr> names).
size_t c_size(const std::vector<std::string> &lines) {
    size_t n = 0;
    bool named = !GUEST_NAMES.empty();
    for (auto &l : lines) {
        if (starts(l, "/* ")) continue;
        n += u8len(l) + 1;
        if (!named || l.find("__") == std::string::npos) continue;
        // _NAMED_REF = \bf_([A-Za-z0-9_]+)__[0-9a-f]+\b: a word that is f_<G>__<hex>; G = up to the last "__"
        size_t i = 0;
        while (i < l.size()) {
            if (!is_word((unsigned char)l[i])) { i++; continue; }
            size_t j = i;
            while (j < l.size() && is_word((unsigned char)l[j])) j++;
            // the word l[i:j]; a match may start only at its first char (\b before f)
            if (j - i >= 2 && l[i] == 'f' && l[i + 1] == '_') {
                size_t us = l.rfind('_', j - 1);
                size_t h0 = us + 1;
                bool hex = h0 < j;
                for (size_t k = h0; k < j && hex; k++) hex = (l[k] >= '0' && l[k] <= '9') || (l[k] >= 'a' && l[k] <= 'f');
                if (hex && us >= i + 3 && l[us - 1] == '_' && us - 1 > i + 2) {
                    size_t g = us - 1 - (i + 2);  // G = l[i+2 : us-1]
                    bool ascii = true;
                    for (size_t k = i + 2; k < us - 1; k++) ascii &= (unsigned char)l[k] < 0x80;
                    if (ascii) n -= g + 2;
                }
            }
            i = j;
        }
    }
    return n;
}

}  // namespace syms
}  // namespace glgen32
