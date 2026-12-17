// guest-lifter C++ generator: the port's instruction patches as data (guestlifter/patchdata.py) and the cold-giant
// keep list (guestlifter/coldmark.py load_keep, keep_tag). SPDX-License-Identifier: MIT. guest-lifter's own code;
// first written from the retired patchdata.py / coldmark.py; glgen's own output is the oracle (tools/glgen-corpus.sh: base vs tip, every output file compared).
#include "expected.hpp"
#include "gen_parts.hpp"

#include "sha256.h"

#include <array>
#include <cstdio>

namespace glgen {

namespace {

std::string read_file(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) throw GenError("FileNotFoundError: " + path);
    std::string s;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

bool is_hex_lower(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

// re r'0x[0-9a-f]+\Z' (n_max: 0 = any length; else exactly n_max digits)
bool hex_field(const std::string &s, size_t n_exact = 0) {
    if (s.size() < 3 || s[0] != '0' || s[1] != 'x') return false;
    for (size_t i = 2; i < s.size(); i++)
        if (!is_hex_lower(s[i])) return false;
    return n_exact ? s.size() - 2 == n_exact : true;
}

uint64_t hex_value(const std::string &digits, const std::string &where) {
    if (digits.size() > 16) throw GenError(where + ": an address of more than 64 bits");
    return strtoull(digits.c_str(), nullptr, 16);
}

// patchdata._parts
std::vector<PatchPart> parts_of(const std::string &text, const std::string &where) {
    std::vector<PatchPart> out;
    std::string lit;
    size_t i = 0;
    auto push_lit = [&]() {
        if (!lit.empty()) {
            PatchPart p;
            p.kind = PatchPart::lit;
            p.text = lit;
            out.push_back(p);
            lit.clear();
        }
    };
    while (i < text.size()) {
        char ch = text[i];
        if (ch != '$') {
            lit += ch;
            i++;
            continue;
        }
        if (text.compare(i, 2, "$$") == 0) {
            lit += '$';
            i += 2;
            continue;
        }
        size_t j = text.find('}', i);
        if (text.compare(i, 2, "${") != 0 || j == std::string::npos)
            throw GenError(where + ": a $ that is not $$ or ${...}");
        std::string tok = text.substr(i + 2, j - i - 2);
        PatchPart p;
        if (tok.compare(0, 6, "fname ") == 0 && hex_field(tok.substr(6))) {
            p.kind = PatchPart::fname;
            p.addr = hex_value(tok.substr(8), where);
        } else if (tok == "cond") {
            p.kind = PatchPart::cond;
        } else if (tok == "target") {
            p.kind = PatchPart::target;
        } else {
            throw GenError(where + ": unknown expansion ${" + tok + "}");
        }
        push_lit();
        out.push_back(p);
        i = j + 1;
    }
    push_lit();
    return out;
}

// One table row's four fields, checked (series G: a row error is a value; load_one throws its text as GenError)
Expected<std::array<std::string, 4>, std::string> split_row(const std::string &l, const std::string &where) {
    std::vector<std::string> f;
    size_t p = 0;
    for (int k = 0; k < 3; k++) {
        size_t t = l.find('\t', p);
        if (t == std::string::npos) break;
        f.push_back(l.substr(p, t - p));
        p = t + 1;
    }
    f.push_back(l.substr(p));
    if (f.size() != 4) return Unexpected(where + ": want build, addr, expect, text (tab-separated)");
    const std::string &build = f[0], &addr = f[1], &expect = f[2];
    bool build_ok = build.size() == 16;
    for (char c : build) build_ok = build_ok && is_hex_lower(c);
    if (!build_ok) return Unexpected(where + ": build '" + build + "': 16 lower-case hex digits");
    if (!hex_field(addr)) return Unexpected(where + ": addr '" + addr + "': 0x and lower-case hex");
    if (expect != "-" && !hex_field(expect, 8))
        return Unexpected(where + ": expect '" + expect + "': 0x and 8 lower-case hex digits, or -");
    return std::array<std::string, 4>{f[0], f[1], f[2], f[3]};
}

// patchdata._load_one
void load_one(const std::string &path, PatchesByBuild &out) {
    std::string s = read_file(path);
    if (utf8_replace(s) != s) throw GenError("UnicodeDecodeError: " + path + " is not UTF-8");
    size_t pos = 0;
    long n = 0;
    while (pos <= s.size()) {
        size_t e = s.find('\n', pos);
        if (e == std::string::npos) e = s.size();
        std::string l = s.substr(pos, e - pos);
        pos = e + 1;
        n++;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (py_strip(l).empty() || l[0] == '#') continue;
        std::string where = path + ":" + std::to_string(n);
        auto row = split_row(l, where);
        if (!row) throw GenError(row.error());
        const std::array<std::string, 4> &f = *row;
        const std::string &addr = f[1], &expect = f[2], &build = f[0];
        Patch pt;
        pt.addr = hex_value(addr.substr(2), where);
        pt.has_expect = expect != "-";
        if (pt.has_expect) pt.expect = (uint32_t)strtoul(expect.c_str() + 2, nullptr, 16);
        PatchTable &tab = out[build];
        if (tab.count(pt.addr)) throw GenError(where + ": " + addr + " given twice for build " + build);
        pt.parts = parts_of(f[3], where);
        tab[pt.addr] = std::move(pt);
    }
}

// Python int(w, 16) on one token: sign, an optional 0x prefix, hex digits with single '_' between them (or right
// after the prefix). false: Python raises ValueError (load_keep skips the line). neg / too big: never a text address.
bool py_int16(const std::string &w, uint64_t &v, bool &usable) {
    size_t i = 0;
    bool neg = false;
    if (i < w.size() && (w[i] == '+' || w[i] == '-')) neg = w[i] == '-', i++;
    bool prefixed = i + 1 < w.size() && w[i] == '0' && (w[i + 1] == 'x' || w[i + 1] == 'X');
    if (prefixed) i += 2;
    v = 0;
    bool any = false, over = false, need_digit = true;
    bool allow_us = prefixed;  // (one '_' may come before a digit: after the prefix or after a digit)
    for (; i < w.size(); i++) {
        char c = w[i];
        int d;
        if (c == '_') {
            if (!allow_us) return false;
            allow_us = false, need_digit = true;
            continue;
        }
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        if (v >> 60) over = true;
        v = v * 16 + (uint64_t)d;
        any = true, allow_us = true, need_digit = false;
    }
    if (!any || need_digit) return false;
    usable = !over && !(neg && v != 0);
    return true;
}

}  // namespace

PatchesByBuild load_patches(const std::vector<std::string> &paths) {
    PatchesByBuild out;
    for (auto &p : paths) load_one(p, out);
    return out;
}

// patchdata._patch.apply
std::string apply_patch(const Patch &p, uint64_t a, const std::function<uint32_t(uint64_t)> &word,
                        const std::function<Insn(uint64_t)> &lift) {
    if (p.has_expect) {
        uint32_t w = word(a);
        if (w != p.expect) {
            char b[160];
            snprintf(b, sizeof b, "patch 0x%llx: instruction 0x%08x, expected 0x%08x: wrong build?",
                     (unsigned long long)a, w, p.expect);
            throw GenError(b);
        }
    }
    std::string s;
    bool lifted = false;
    Insn ins;
    for (auto &pp : p.parts) {
        switch (pp.kind) {
        case PatchPart::lit: s += pp.text; break;
        case PatchPart::fname: s += fname(pp.addr); break;
        case PatchPart::cond:
        case PatchPart::target:
            if (!lifted) ins = lift(a), lifted = true;
            if (pp.kind == PatchPart::cond) {
                if (ins.kind != Kind::bcond) throw GenError("patch 0x" + hexs(a) + ": ${cond} on a non-bcond instruction");
                s += ins.cond;
            } else {
                if (!ins.has_int_target) throw GenError("patch 0x" + hexs(a) + ": ${target} on an instruction with no address target");
                s += hexs(ins.target);
            }
            break;
        }
    }
    return s;
}

// coldmark.load_keep: guest addresses to keep optimised (first column; f_ / 0x prefix and f_<name>__<addr> forms)
std::set<uint64_t> load_keep(const std::string &path) {
    std::set<uint64_t> keep;
    if (path.empty()) return keep;
    std::string s = read_file(path);
    if (utf8_replace(s) != s) throw GenError("UnicodeDecodeError: " + path + " is not UTF-8");
    // text mode: universal newlines (\r\n and \r end a line too)
    std::vector<std::string> lines;
    std::string cur;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '\r' || c == '\n') {
            lines.push_back(cur);
            cur.clear();
            if (c == '\r' && i + 1 < s.size() && s[i + 1] == '\n') i++;
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    for (std::string l : lines) {
        size_t h = l.find('#');
        if (h != std::string::npos) l.resize(h);
        l = py_strip(l);
        if (l.empty()) continue;
        size_t e = 0;  // l.split()[0]: up to the first (Unicode) whitespace
        while (e < l.size() && !py_space_at(l, e)) e++;
        std::string w = l.substr(0, e);
        if (w.compare(0, 2, "f_") == 0 || w.compare(0, 2, "0x") == 0) w = w.substr(2);  // re.sub(r'^(f_|0x)', '')
        // .split('__')[-1]: the part after the last '__' of a left-to-right split
        size_t from = 0, last = std::string::npos;
        while ((from = w.find("__", from)) != std::string::npos) last = from, from += 2;
        if (last != std::string::npos) w = w.substr(last + 2);
        uint64_t v;
        bool usable = false;
        if (py_int16(w, v, usable) && usable) keep.insert(v);
    }
    return keep;
}

// coldmark.keep_tag: sha256 of the file, first 12 hex digits ('-' without one)
std::string keep_tag(const std::string &path) {
    if (path.empty()) return "-";
    std::string s = read_file(path);
    Sha256 h;
    sha256_init(&h);
    sha256_add(&h, s.data(), s.size());
    char hex[65];
    sha256_hex(&h, hex);
    return std::string(hex, 12);
}

}  // namespace glgen
