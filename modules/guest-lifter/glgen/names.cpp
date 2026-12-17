// Guest function names for the generated C (port of gen.py guest_syms and its helpers). SPDX-License-Identifier: MIT.
// guest-lifter's own code, first written as a port of the retired gen.py's names.
//
// Names come from the user's own game files at generate time only: this code holds no names, and the generated
// output (which does) is never committed. The names follow these rules (any change is an output change):
//   - demangling is in-process (no external tool, so every host writes the same names): gnu_demangle (demangle.cpp,
//     LLVM's parser with patches that print GNU text, so it is the same with libstdc++, libc++abi, on Windows and
//     Android) gives what the GNU demangler (cp-demangle) prints; demangle() below adds what c++filt does around it
//     (word splitting, the _Z/_GLOBAL_ gate, the verbose std:: substitutions), so the result equals GNU c++filt
//     (tools/glgen-demangle-check.sh checks it against c++filt, tools/glgen-demangle-census.sh against every name of
//     the box-local symbol lists);
//   - the regular expressions of _short_name / _prefer are hand scanners with Python's re semantics;
//   - lengths count code points, as Python's len() does.
#include "gen_parts.hpp"

#include <cctype>
#include <cerrno>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <fstream>

namespace glgen {

std::unordered_map<uint64_t, std::string> GUEST_NAMES, GUEST_COMMENTS;

// ------------------------------------------------------------ Python text semantics

size_t py_len(const std::string &s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

size_t py_space_at(const std::string &s, size_t i) {
    if (i >= s.size()) return 0;
    unsigned char c = (unsigned char)s[i];
    if (c == ' ' || (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F)) return 1;
    if (c < 0x80) return 0;
    auto at = [&](size_t k) -> unsigned { return i + k < s.size() ? (unsigned char)s[i + k] : 0u; };
    if (c == 0xC2 && (at(1) == 0x85 || at(1) == 0xA0)) return 2;                    // U+0085, U+00A0
    if (c == 0xE1 && at(1) == 0x9A && at(2) == 0x80) return 3;                      // U+1680
    if (c == 0xE2 && at(1) == 0x80 && ((at(2) >= 0x80 && at(2) <= 0x8A) || at(2) == 0xA8 || at(2) == 0xA9 || at(2) == 0xAF))
        return 3;                                                                   // U+2000-200A, 2028, 2029, 202F
    if (c == 0xE2 && at(1) == 0x81 && at(2) == 0x9F) return 3;                      // U+205F
    if (c == 0xE3 && at(1) == 0x80 && at(2) == 0x80) return 3;                      // U+3000
    return 0;
}

std::string py_strip(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b) {
        size_t k = py_space_at(s, a);
        if (!k) break;
        a += k;
    }
    while (b > a) {  // (back up over one whitespace character: try the 1-3 byte forms ending at b)
        size_t k = 0;
        for (size_t len = 1; len <= 3 && len <= b - a; len++)
            if (py_space_at(s, b - len) == len) {
                k = len;
                break;
            }
        if (!k) break;
        b -= k;
    }
    return s.substr(a, b - a);
}

std::string utf8_replace(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    const std::string R = "\xEF\xBF\xBD";
    size_t i = 0, n = s.size();
    auto b = [&](size_t k) -> unsigned { return (unsigned char)s[k]; };
    while (i < n) {
        unsigned c = b(i);
        if (c < 0x80) {
            out += (char)c;
            i++;
            continue;
        }
        size_t need;
        unsigned lo = 0x80, hi = 0xBF;  // (the second byte's range, as the UTF-8 table restricts it)
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c == 0xE0) need = 2, lo = 0xA0;
        else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) need = 2;
        else if (c == 0xED) need = 2, hi = 0x9F;
        else if (c == 0xF0) need = 3, lo = 0x90;
        else if (c >= 0xF1 && c <= 0xF3) need = 3;
        else if (c == 0xF4) need = 3, hi = 0x8F;
        else {
            out += R;
            i++;
            continue;
        }
        size_t k = 1;
        for (; k <= need; k++) {
            if (i + k >= n) break;
            unsigned d = b(i + k);
            unsigned l2 = k == 1 ? lo : 0x80, h2 = k == 1 ? hi : 0xBF;
            if (d < l2 || d > h2) break;
        }
        if (k > need) {
            out.append(s, i, need + 1);
            i += need + 1;
        } else {  // (a maximal subpart: one U+FFFD for the bytes that started a valid sequence)
            out += R;
            i += k;
        }
    }
    return out;
}

std::string latin1_to_utf8(const std::string &s) {
    std::string out;
    for (unsigned char c : s) {
        if (c < 0x80) out += (char)c;
        else out += (char)(0xC0 | (c >> 6)), out += (char)(0x80 | (c & 0x3F));
    }
    return out;
}

// gen.write_if_changed: leaves unchanged chunks untouched so make only recompiles what a patch affected
void write_if_changed(const std::string &path, const std::string &text) {
    {
        std::ifstream f(path, std::ios::binary);
        if (f) {
            std::string old((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (old == text) return;
        }
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw GenError("cannot write " + path);
    f.write(text.data(), (std::streamsize)text.size());
    if (!f) throw GenError("cannot write " + path);
}

// ------------------------------------------------------------ gen.fname

std::string fname(uint64_t a) {
    auto it = GUEST_NAMES.find(a);
    return it != GUEST_NAMES.end() && !it->second.empty() ? "f_" + it->second + "__" + hexs(a) : "f_" + hexs(a);
}

bool is_setjmp_fn(uint64_t a) {
    auto it = GUEST_NAMES.find(a);
    if (it == GUEST_NAMES.end()) return false;
    std::string n = it->second;
    if (n.compare(0, 4, "plt_") == 0) n = n.substr(4);
    n.erase(0, n.find_first_not_of('_'));
    return n == "setjmp" || n == "sigsetjmp";
}

namespace {

// ------------------------------------------------------------ gen._demangle

// GNU c++filt (binutils cxxfilt.c) on its standard input, in-process: words of [A-Za-z0-9_$.] (at most 32766 bytes;
// a longer run is cut there and the byte that ends the cut is copied as a separator) go through demangle_it, every
// other byte is copied. demangle_it: a leading '.' or '$' is skipped, the rest goes to cplus_demangle with
// DMGL_PARAMS | DMGL_ANSI | DMGL_VERBOSE; on success the '.' (never the '$') is put back, else the word is copied.
// cplus_demangle (auto style) = the v3 demangler for "_Z..." and "_GLOBAL_[._$][DI]_..." words (the only ones it
// accepts without DMGL_TYPES); gnu_demangle prints what that demangler prints with DMGL_PARAMS | DMGL_TYPES (as
// libstdc++'s __cxa_demangle does), so the type-only path is kept out by that same gate, and DMGL_VERBOSE is put back
// by verbose_std. (DMGL_ANSI changes nothing in the
// v3 printer. Auto style also tries the Rust demangler first: Switch modules carry no Rust symbols, and a legacy Rust
// hash name prints the same through the v3 demangler; tools/gen-cpp-cmp.sh demangle compares against c++filt.)

// cp-demangle d_substitution: without DMGL_VERBOSE, Ss/Si/So/Sd print their short typedef names; c++filt prints the
// full forms. The short names cannot come out of the demangler any other way (they are typedefs, never source
// names), so a whole-name match (not inside a longer scope or identifier) is replaced.
std::string verbose_std(const std::string &s) {
    static const char *const sub[][2] = {
        {"std::string", "std::basic_string<char, std::char_traits<char>, std::allocator<char> >"},
        {"std::istream", "std::basic_istream<char, std::char_traits<char> >"},
        {"std::ostream", "std::basic_ostream<char, std::char_traits<char> >"},
        {"std::iostream", "std::basic_iostream<char, std::char_traits<char> >"},
    };
    if (s.find("std::") == std::string::npos) return s;
    auto idc = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    std::string o;
    size_t i = 0;
    while (i < s.size()) {
        bool hit = false;
        if (s[i] == 's' && (i == 0 || (!idc(s[i - 1]) && s[i - 1] != ':')))
            for (auto &p : sub) {
                size_t n = strlen(p[0]);
                if (s.compare(i, n, p[0]) == 0 && (i + n == s.size() || (!idc(s[i + n]) && s[i + n] != ':'))) {
                    o += p[1];
                    i += n;
                    hit = true;
                    break;
                }
            }
        if (!hit) o += s[i++];
    }
    return o;
}

bool v3_word(const char *m) {  // cp-demangle d_demangle_callback without DMGL_TYPES
    if (m[0] == '_' && m[1] == 'Z') return true;
    return strncmp(m, "_GLOBAL_", 8) == 0 && (m[8] == '.' || m[8] == '_' || m[8] == '$') && (m[9] == 'D' || m[9] == 'I') &&
           m[10] == '_';
}

void demangle_it(const std::string &w, std::string &out) {  // cxxfilt.c demangle_it
    size_t skip = (w[0] == '.' || w[0] == '$') ? 1 : 0;
    const char *m = w.c_str() + skip;
    std::string r;
    if (!v3_word(m) || !gnu_demangle(m, r)) {
        out += w;
        return;
    }
    if (w[0] == '.') out += '.';
    out += verbose_std(r);
}

std::string cxxfilt(const std::string &in) {  // cxxfilt.c main, stdin loop
    static const size_t MBUF = 32767;
    auto valid = [](unsigned char c) {  // ISALNUM (C locale) or strchr(standard_symbol_characters () = "_$.", c)
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$' || c == '.';
    };
    std::string out, w;
    out.reserve(in.size() * 2);
    size_t i = 0;
    for (;;) {
        w.clear();
        int c = i < in.size() ? (unsigned char)in[i++] : EOF;
        while (c != EOF && valid((unsigned char)c)) {
            if (w.size() >= MBUF - 1) break;
            w += (char)c;
            c = i < in.size() ? (unsigned char)in[i++] : EOF;
        }
        if (!w.empty()) demangle_it(w, out);
        if (c == EOF) break;
        out += (char)c;
    }
    return out;
}

}  // namespace

// gen._demangle: demangled forms, one batch (gen.py: c++filt, else llvm-cxxfilt; here the c++filt text in-process,
// see cxxfilt above). gen.py leaves names as they are when neither tool is installed; this never does.
std::vector<std::string> demangle(const std::vector<std::string> &names) {
    if (names.empty()) return names;
    std::string input;
    for (size_t i = 0; i < names.size(); i++) input += (i ? "\n" : "") + names[i];
    input += '\n';
    std::string raw = cxxfilt(input), out;
    // (gen.py reads it with text=True: universal newlines, \r\n and \r read as \n)
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++) {
        if (raw[i] == '\r') {
            out += '\n';
            if (i + 1 < raw.size() && raw[i + 1] == '\n') i++;
        } else out += raw[i];
    }
    std::vector<std::string> dem;  // out.split('\n')[:len(names)]
    size_t s = 0;
    while (dem.size() < names.size()) {
        size_t e = out.find('\n', s);
        if (e == std::string::npos) {
            dem.push_back(out.substr(s));
            break;
        }
        dem.push_back(out.substr(s, e - s));
        s = e + 1;
    }
    return dem.size() == names.size() ? dem : names;
}

// glgen-cpp --cxxfilt: the in-process c++filt on stdin to stdout (tools/gen-cpp-cmp.sh demangle compares it with c++filt)
int cxxfilt_main() {
    std::string in, buf(65536, '\0');
    size_t r;
    while ((r = fread(&buf[0], 1, buf.size(), stdin)) > 0) in.append(buf, 0, r);
    std::string o = cxxfilt(in);
    fwrite(o.data(), 1, o.size(), stdout);
    return 0;
}

namespace {

// ------------------------------------------------------------ gen._short_name

const std::pair<const char *, const char *> OPS[] = {
    {"==", "eq"}, {"!=", "ne"}, {"<=", "le"}, {">=", "ge"}, {"<<=", "shl_assign"}, {">>=", "shr_assign"},
    {"<<", "shl"}, {">>", "shr"}, {"<", "lt"}, {">", "gt"}, {"+=", "add_assign"}, {"-=", "sub_assign"},
    {"*=", "mul_assign"}, {"/=", "div_assign"}, {"%=", "mod_assign"}, {"&=", "and_assign"}, {"|=", "or_assign"},
    {"^=", "xor_assign"}, {"++", "inc"}, {"--", "dec"}, {"->*", "arrow_star"}, {"->", "arrow"}, {"()", "call"},
    {"[]", "index"}, {"&&", "land"}, {"||", "lor"}, {"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"},
    {"%", "mod"}, {"&", "and"}, {"|", "or"}, {"^", "xor"}, {"~", "compl"}, {"!", "not"}, {"=", "assign"},
    {",", "comma"}, {"new[]", "new_array"}, {"delete[]", "delete_array"}, {"new", "new"}, {"delete", "delete"}};

const char *op_name(const std::string &op) {
    for (auto &p : OPS)
        if (op == p.first) return p.second;
    return "op";
}

bool starts(const std::string &s, size_t i, const char *lit) {
    size_t n = strlen(lit);
    return s.compare(i, n, lit) == 0;
}

// the group of _OP_RE at s[i] (after 'operator\s*'): its length, else 0. Alternatives in the regex's order.
size_t op_alt(const std::string &s, size_t i) {
    auto word_after = [&](size_t j) { return j < s.size() && py_word((unsigned char)s[j]); };
    if (starts(s, i, "new[]")) return 5;
    if (starts(s, i, "delete[]")) return 8;
    if (starts(s, i, "new") && !word_after(i + 3)) return 3;
    if (starts(s, i, "delete") && !word_after(i + 6)) return 6;
    for (const char *lit : {"->*", "<<=", ">>=", "()", "[]", "->", "<<", ">>"})
        if (starts(s, i, lit)) return strlen(lit);
    if (i + 1 < s.size() && strchr("=!<>+-*/%&|^", s[i]) && s[i] && s[i + 1] == '=') return 2;
    for (const char *lit : {"++", "--", "&&", "||"})
        if (starts(s, i, lit)) return 2;
    if (i < s.size() && s[i] && strchr("-+*/%&|^~!=<>,", s[i])) return 1;
    return 0;
}

// _OP_RE.sub(lambda mo: 'operator_' + _OPS.get(mo.group(1), 'op'), s)
std::string sub_ops(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (starts(s, i, "operator")) {
            size_t j = i + 8;
            while (size_t k = py_space_at(s, j)) j += k;
            if (size_t g = op_alt(s, j)) {
                out += "operator_";
                out += op_name(s.substr(j, g));
                i = j + g;
                continue;
            }
        }
        out += s[i++];
    }
    return out;
}

// re.sub(r'operator\s+([A-Za-z_][\w:]*)', r'operator_\1', s)
std::string sub_conv(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (starts(s, i, "operator")) {
            size_t j = i + 8, w = j;
            while (size_t k = py_space_at(s, j)) j += k;
            unsigned char c = j < s.size() ? (unsigned char)s[j] : 0;
            if (j > w && (isalpha(c) || c == '_')) {
                size_t e = j + 1;
                while (e < s.size() && (py_word((unsigned char)s[e]) || s[e] == ':')) e++;
                out += "operator_" + s.substr(j, e - j);
                i = e;
                continue;
            }
        }
        out += s[i++];
    }
    return out;
}

std::string replace_all(std::string s, const std::string &a, const std::string &b) {
    size_t p = 0;
    while ((p = s.find(a, p)) != std::string::npos) s.replace(p, a.size(), b), p += b.size();
    return s;
}

std::vector<std::string> split(const std::string &s, const std::string &sep) {  // str.split(sep)
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        size_t e = s.find(sep, a);
        if (e == std::string::npos) {
            out.push_back(s.substr(a));
            return out;
        }
        out.push_back(s.substr(a, e - a));
        a = e + sep.size();
    }
}

}  // namespace

std::string short_name(const std::string &dem, size_t cap) {
    std::string s = replace_all(dem, "(anonymous namespace)", "anon");
    s = sub_conv(sub_ops(s));
    std::string out;  // drop <...>, {...}, and the parameter list (the first '(' outside them) onwards
    long depth = 0;
    for (char ch : s) {
        if (ch == '<' || ch == '{') depth++;
        else if (ch == '>' || ch == '}') depth = std::max(0L, depth - 1);
        else if (depth == 0) {
            if (ch == '(') break;
            out += ch;
        }
    }
    s = py_strip(out);
    if (s.find(' ') != std::string::npos) s = s.substr(s.rfind(' ') + 1);  // (a return type in front)
    std::vector<std::string> parts;
    for (auto &p : split(s, "::"))
        if (!p.empty()) parts.push_back(p);
    size_t n = parts.size();
    if (n >= 2 && parts[n - 1] == parts[n - 2]) parts[n - 1] = "ctor";
    else if (n >= 2 && parts[n - 1] == "~" + parts[n - 2]) parts[n - 1] = "dtor";
    std::vector<std::string> clean;
    for (auto &p : parts) {  // re.sub(r'_+', '_', re.sub(r'[^A-Za-z0-9_]', '_', p)).strip('_')
        std::string t;
        for (unsigned char c : p) {
            char o = (isalnum(c) && c < 0x80) || c == '_' ? (char)c : '_';
            if (o == '_' && !t.empty() && t.back() == '_') continue;
            t += o;
        }
        size_t a = 0, b = t.size();
        while (a < b && t[a] == '_') a++;
        while (b > a && t[b - 1] == '_') b--;
        t = t.substr(a, b - a);
        if (!t.empty()) clean.push_back(t);
    }
    if (clean.empty()) clean.push_back("fn");
    std::vector<std::string> keep = {clean.back().substr(0, cap)};
    size_t used = keep[0].size() + 1;  // sum(len(k) + 1 for k in keep)
    for (size_t i = clean.size() - 1; i-- > 0;) {
        if (used + clean[i].size() > cap) break;
        keep.insert(keep.begin(), clean[i]);
        used += clean[i].size() + 1;
    }
    return join(keep, "_");
}

namespace {

// gen._prefer: base-object ctor/dtor (C2/D2), then shortest, then first
struct PreferKey {
    int k;
    size_t len;
    const std::string *s;
    bool operator<(const PreferKey &o) const {
        if (k != o.k) return k < o.k;
        if (len != o.len) return len < o.len;
        return *s < *o.s;
    }
};
PreferKey prefer(const std::string &m) {
    bool c2 = m.find("C2E") != std::string::npos || m.find("D2E") != std::string::npos || m.find("C2I") != std::string::npos;
    return {c2 ? 0 : 1, py_len(m), &m};
}

// gen._plt_imports: PLT veneers (adrp x16; ldr x17, [x16, #off]; ...; br x17) -> the import their GOT slot names
std::map<uint64_t, std::string> plt_imports(const Nso &n, const TextView &m, uint64_t base,
                                            const std::vector<uint64_t> &order) {
    std::unordered_map<uint64_t, std::string> jslot;
    for (auto &r : n.relocs)
        if (r.type == 1026 && r.sym < n.syms.size() && !n.syms[r.sym].name.empty())  // R_AARCH64_JUMP_SLOT
            jslot[r.off] = n.syms[r.sym].name;
    std::map<uint64_t, std::string> out;
    for (size_t i = 0; i < order.size(); i++) {
        uint64_t a = order[i];
        uint64_t e = std::min(i + 1 < order.size() ? order[i + 1] : m.hi, a + 20);
        int64_t k = ((int64_t)e - (int64_t)a) / 4;
        if (k < 3) continue;
        uint32_t w0 = m.word(a), w1 = m.word(a + 4);
        if ((w0 & 0x9F00001F) != 0x90000010 || (w1 & 0xFFC00000) != 0xF9400000) continue;
        bool br = false;
        for (int64_t j = 2; j < k && !br; j++) br = (m.word(a + 4 * (uint64_t)j) & 0xFFFFFC1F) == 0xD61F0000;
        if (!br) continue;
        int64_t imm = (int64_t)((((w0 >> 5) & 0x7FFFF) << 2) | ((w0 >> 29) & 3));
        if (imm & (1 << 20)) imm -= 1 << 21;
        int64_t got = (int64_t)(a & ~0xFFFull) + imm * 4096 + (int64_t)((w1 >> 10) & 0xFFF) * 8 - (int64_t)base;
        if (got < 0) continue;
        auto it = jslot.find((uint64_t)got);
        if (it != jslot.end()) out[a] = it->second;
    }
    return out;
}

struct Vt {
    uint64_t h;
    std::string cls;  // '' = None
    bool has_cls = false;
    std::vector<std::pair<bool, uint64_t>> slots;  // (not None, target)
};

// gen._vtables: vtables found by shape, as (address point, class name or None, [slot target or None])
std::vector<Vt> vtables(const Nso &n, const TextView &m, uint64_t base) {
    std::map<uint64_t, std::pair<uint32_t, int64_t>> allr;
    for (auto &r : n.relocs) allr[r.off] = {r.type, r.add};
    uint64_t d0 = n.rodata.first, d1 = n.data.first + n.data.second;
    const auto &img = n.image;
    auto u64 = [&](uint64_t o) -> uint64_t {
        if (o + 8 > img.size()) throw GenError("struct.error: unpack_from requires a buffer of at least 8 bytes");
        uint64_t v;
        memcpy(&v, &img[o], 8);
        return v;
    };
    auto is_slot = [&](uint64_t p) {
        auto t = allr.find(p);
        return t != allr.end() && (t->second.first == 257 || t->second.first == 1025 || t->second.first == 1026 ||
                                   (t->second.first == 1027 && m.in_text(base + (uint64_t)t->second.second)));
    };
    std::unordered_map<uint64_t, std::string> objs;
    for (auto &s : n.syms)
        if (s.shndx && (s.info & 0xF) == 1 && s.name.compare(0, 4, "_ZTV") == 0) objs[s.value] = s.name;
    std::vector<Vt> vts;
    std::set<uint64_t> seen;
    std::vector<std::pair<size_t, std::string>> ti_names;  // (insertion order = vtable index order)
    for (auto &kv : allr) {
        uint64_t p = kv.first;
        if (seen.count(p) || !is_slot(p) || (p >= 8 && is_slot(p - 8))) continue;
        if (p < 16) continue;  // (h < data[0]: Python's h is negative here)
        uint64_t h = p - 16;
        if (h < n.data.first || allr.count(h)) continue;
        uint64_t top = u64(h);
        if (!(top == 0 || top >= 0xFFFFFFFFFFFF0000ull)) continue;
        int64_t ti = 0;
        auto th = allr.find(h + 8);
        if (th != allr.end()) {
            if (th->second.first != 1027) continue;
            ti = th->second.second;
        } else if (u64(h + 8)) {
            continue;
        }
        Vt v;
        v.h = h;
        for (uint64_t q = p; is_slot(q); q += 8) {
            auto &t = allr[q];
            v.slots.push_back(t.first == 1027 ? std::make_pair(true, base + (uint64_t)t.second) : std::make_pair(false, (uint64_t)0));
            seen.insert(q);
        }
        if (ti) {
            auto tt = allr.find((uint64_t)(ti + 8));
            if (tt != allr.end() && tt->second.first == 1027 && (int64_t)d0 <= tt->second.second &&
                tt->second.second < (int64_t)d1) {
                uint64_t o = (uint64_t)tt->second.second;
                uint64_t lim = std::min<uint64_t>(o + 4096, img.size());
                uint64_t e = o;
                while (e < lim && img[e]) e++;
                if (e < lim && e > o)  // (img.find(b'\0', o, o + 4096) > o)
                    ti_names.push_back({vts.size(), "_Z" + latin1_to_utf8(std::string(img.begin() + (long)o, img.begin() + (long)e))});
            }
        }
        auto ob = objs.find(h);
        if (ob != objs.end()) v.cls = ob->second, v.has_cls = true;
        vts.push_back(std::move(v));
    }
    // class names: typeinfo names as _Z<type> (demangles to the type), _ZTV<type> symbols as vtables
    std::vector<std::pair<size_t, std::string>> keys = ti_names;
    std::set<size_t> has_ti;
    for (auto &t : ti_names) has_ti.insert(t.first);
    for (size_t i = 0; i < vts.size(); i++)
        if (vts[i].has_cls && !vts[i].cls.empty() && !has_ti.count(i)) keys.push_back({i, vts[i].cls});
    std::vector<std::string> kn;
    for (auto &k : keys) kn.push_back(k.second);
    std::vector<std::string> dem = demangle(kn);
    for (size_t j = 0; j < keys.size(); j++) {
        std::string d = dem[j];
        if (d.compare(0, 11, "vtable for ") == 0) d = d.substr(11);
        Vt &v = vts[keys[j].first];
        if (d != keys[j].second) v.cls = d, v.has_cls = true;
        else v.cls.clear(), v.has_cls = false;
    }
    return vts;
}

// gen._leaf: method name of a demangled name (after the last top-level '::', no parameters); destructors as '~'
std::string leaf(const std::string &dem) {
    long depth = 0;
    size_t cut = dem.size();
    for (size_t i = 0; i < dem.size(); i++) {
        char ch = dem[i];
        if (ch == '<') depth++;
        else if (ch == '>') depth--;
        else if (ch == '(' && depth == 0) {
            cut = i;
            break;
        }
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
    return !lf.empty() && lf[0] == '~' ? "~" : lf;
}

// gen._vslot_names: names for functions without a symbol that sit in vtable slots
std::map<uint64_t, std::pair<std::string, std::string>> vslot_names(const Nso &n, const TextView &m, uint64_t base,
                                                                    const std::set<uint64_t> &entries,
                                                                    const std::map<uint64_t, std::string> &named_dem) {
    std::vector<Vt> vts = vtables(n, m, base);
    std::map<std::pair<uint64_t, size_t>, std::vector<size_t>> idx;
    for (size_t vi = 0; vi < vts.size(); vi++)
        for (size_t k = 0; k < vts[vi].slots.size(); k++)
            if (vts[vi].slots[k].first) idx[{vts[vi].slots[k].second, k}].push_back(vi);
    struct Best {
        std::tuple<int, int, size_t, size_t> rank;
        std::string desc, note;
    };
    std::map<uint64_t, Best> out;
    static const std::vector<size_t> none;
    for (size_t vi = 0; vi < vts.size(); vi++) {
        const Vt &v = vts[vi];
        std::map<size_t, long> shares;
        for (size_t k = 0; k < v.slots.size(); k++) {
            if (!v.slots[k].first) continue;
            auto &l = idx[{v.slots[k].second, k}];
            if (l.size() <= 60)
                for (size_t vj : l)
                    if (vj != vi) shares[vj]++;
        }
        bool cls = v.has_cls && !v.cls.empty();
        for (size_t k = 0; k < v.slots.size(); k++) {
            if (!v.slots[k].first) continue;
            uint64_t g = v.slots[k].second;
            if (!entries.count(g) || named_dem.count(g)) continue;
            std::map<std::string, long> votes;
            for (auto &sh : shares) {
                auto &s2 = vts[sh.first].slots;
                if (k < s2.size() && s2[k].first && s2[k].second != g) {
                    auto nd = named_dem.find(s2[k].second);
                    if (nd != named_dem.end()) votes[leaf(nd->second)] += sh.second;
                }
            }
            std::string lf;
            if (!votes.empty()) {  // sorted(votes.items(), key=lambda kv: (-kv[1], kv[0]))[0][0]
                auto best = votes.begin();
                for (auto it = votes.begin(); it != votes.end(); ++it)
                    if (it->second > best->second) best = it;
                lf = best->first == "~" ? "dtor" : best->first;
            }
            std::string owner = cls ? v.cls : "vt" + std::to_string(vi);
            std::string desc = !lf.empty() ? owner + "::" + lf : owner + "::" + (cls ? "vslot" : "slot") + std::to_string(k);
            auto rank = std::make_tuple(lf.empty() ? 1 : 0, cls ? 0 : 1, vi, k);
            auto it = out.find(g);
            if (it == out.end() || rank < it->second.rank) {
                char hb[32];
                snprintf(hb, sizeof hb, "%#llx", (unsigned long long)(base + v.h));
                out[g] = Best{rank, desc, std::string("vtable ") + hb + " slot " + std::to_string(k) + (!lf.empty() ? " (override)" : "")};
            }
        }
    }
    std::map<uint64_t, std::pair<std::string, std::string>> r;
    for (auto &kv : out) r[kv.first] = {kv.second.desc, kv.second.note};
    return r;
}

}  // namespace

// gen.guest_syms: GUEST_NAMES / GUEST_COMMENTS for lifted functions, from (in order) the module's defined FUNC
// symbols (source sym), PLT veneers' import relocations (plt) and vtable slots (vslot), then (opt-in) a local libsig
// TSV (--libsig-names, source libsig); write the TSV
void guest_syms(const Nso &n, const TextView &m, uint64_t base, const std::vector<uint64_t> &order,
                const std::string &outdir, const std::string &name, const std::string &libsig_names) {
    std::set<uint64_t> entries(order.begin(), order.end());
    std::map<uint64_t, std::map<std::string, uint64_t>> by_addr;
    for (auto &s : n.syms)
        if (!s.name.empty() && s.shndx && (s.info & 0xF) == 2) by_addr[base + s.value][s.name] = s.size;
    std::map<uint64_t, std::string> plt;
    for (auto &kv : plt_imports(n, m, base, order))
        if (!by_addr.count(kv.first)) plt.insert(kv);
    std::set<std::string> nameset;
    for (auto &kv : by_addr)
        for (auto &s : kv.second) nameset.insert(s.first);
    for (auto &kv : plt) nameset.insert(kv.second);
    std::vector<std::string> names(nameset.begin(), nameset.end());
    std::vector<std::string> dv = demangle(names);
    std::unordered_map<std::string, std::string> dem;
    for (size_t i = 0; i < names.size(); i++) dem[names[i]] = dv[i];
    struct Row {
        uint64_t a, sz;
        std::string mn, dm;
        int ch;
        std::string src;
        bool operator<(const Row &o) const {
            return std::tie(a, sz, mn, dm, ch, src) < std::tie(o.a, o.sz, o.mn, o.dm, o.ch, o.src);
        }
    };
    std::vector<Row> rows;
    std::map<uint64_t, std::string> named_dem;
    long nsym = 0;
    for (auto &kv : by_addr) {
        uint64_t a = kv.first;
        std::vector<const std::string *> cands;
        for (auto &s : kv.second) cands.push_back(&s.first);
        std::stable_sort(cands.begin(), cands.end(), [](const std::string *x, const std::string *y) { return prefer(*x) < prefer(*y); });
        const std::string &d0 = dem[*cands[0]];
        named_dem[a] = d0;
        bool ent = entries.count(a);
        if (ent) {
            GUEST_NAMES[a] = short_name(d0);
            GUEST_COMMENTS[a] = d0;
            nsym++;
        }
        for (size_t i = 0; i < cands.size(); i++)
            rows.push_back({a, kv.second.at(*cands[i]), *cands[i], dem[*cands[i]], (int)(i == 0 && ent), "sym"});
    }
    for (auto &kv : plt) {
        const std::string &d = dem[kv.second];
        GUEST_NAMES[kv.first] = "plt_" + short_name(d, 56);
        GUEST_COMMENTS[kv.first] = "PLT veneer: " + d;
        rows.push_back({kv.first, 0, kv.second, d, 1, "plt"});
    }
    std::map<uint64_t, std::pair<std::string, std::string>> vs;
    for (auto &kv : vslot_names(n, m, base, entries, named_dem))
        if (!GUEST_NAMES.count(kv.first)) vs.insert(kv);
    long vnamed = 0, vover = 0;
    for (auto &kv : vs) {
        GUEST_NAMES[kv.first] = short_name(kv.second.first);
        GUEST_COMMENTS[kv.first] = kv.second.first + " (" + kv.second.second + ")";
        rows.push_back({kv.first, 0, "", kv.second.first, 1, "vslot"});
        if (kv.second.first.compare(0, 2, "vt") != 0) vnamed++;
        const std::string &note = kv.second.second;
        if (note.size() >= 10 && note.compare(note.size() - 10, 10, "(override)") == 0) vover++;
    }
    // --libsig-names (opt-in; a local TSV made from the user's dump by the libsig matcher, never committed): open-source
    // library functions matched by rules built from the libraries' own sources. Columns: addr (hex, relative to the
    // module base), lib, version, name, method, confidence (high|med; other rows skipped), evidence; a header line
    // fails the address parse and is skipped. The module's own symbols, PLT imports and named vtable classes win; an
    // anonymous vt<id>_ label may be replaced. Runs before any later, guessed name source.
    long nlib[2] = {0, 0};
    if (!libsig_names.empty()) {
        std::ifstream f(libsig_names);
        if (!f) throw GenError("FileNotFoundError: " + libsig_names);
        auto ident = [](const std::string &s) {  // [A-Za-z_][A-Za-z0-9_]{0,59}
            if (s.empty() || s.size() > 60 || isdigit((unsigned char)s[0])) return false;
            for (unsigned char ch : s)
                if (!(isalnum(ch) || ch == '_')) return false;
            return true;
        };
        auto vt_label = [](const std::string &s) {  // vt\d+_ at the start
            if (s.compare(0, 2, "vt") != 0) return false;
            size_t i = 2;
            while (i < s.size() && isdigit((unsigned char)s[i])) i++;
            return i > 2 && i < s.size() && s[i] == '_';
        };
        std::string ln;
        while (std::getline(f, ln)) {
            std::vector<std::string> c;
            for (size_t i = 0;;) {
                size_t j = ln.find('\t', i);
                c.push_back(ln.substr(i, j == std::string::npos ? std::string::npos : j - i));
                if (j == std::string::npos) break;
                i = j + 1;
            }
            if (c.size() < 6 || (c[5] != "high" && c[5] != "med")) continue;
            const std::string &ad = c[0];
            size_t h = ad.compare(0, 2, "0x") == 0 || ad.compare(0, 2, "0X") == 0 ? 2 : 0;
            if (ad.size() == h || ad.find_first_not_of("0123456789abcdefABCDEF", h) != std::string::npos) continue;
            errno = 0;
            uint64_t a = base + strtoull(ad.c_str() + h, nullptr, 16);
            if (errno || !entries.count(a) || !ident(c[3])) continue;
            auto old = GUEST_NAMES.find(a);
            if (old != GUEST_NAMES.end() && !vt_label(old->second)) {
                nlib[1]++;
                continue;
            }
            const std::string &lib = c[1], &ver = c[2], &nm = c[3];
            GUEST_NAMES[a] = nm.compare(0, lib.size(), lib) == 0 ? nm : lib + "_" + nm;
            GUEST_COMMENTS[a] = lib + " " + ver + ": " + nm + " (libsig " + c[4] + ", " + c[5] + ")";
            rows.push_back({a, 0, "", lib + " " + ver + " " + nm, 1, "libsig"});
            nlib[0]++;
        }
    }
    for (auto &kv : GUEST_COMMENTS) kv.second = replace_all(kv.second, "*/", "* /");
    std::sort(rows.begin(), rows.end());
    std::string t = "addr\tsize\tmangled\tdemangled\tc_name\tchosen\tsource\n";
    for (auto &r : rows)
        t += hexs(r.a) + "\t" + hexs(r.sz) + "\t" + r.mn + "\t" + r.dm + "\t" + (entries.count(r.a) ? fname(r.a) : "") + "\t" +
             std::to_string(r.ch) + "\t" + r.src + "\n";
    write_if_changed(outdir + "/" + name + "_guest_syms.tsv", t);
    fprintf(stderr,
            "%s: --guest-syms: %zu of %zu functions named: sym %ld, plt %zu, vslot %zu (%ld in a named class, %ld "
            "overrides); nameless %zu (sym only: %zu)",
            name.c_str(), GUEST_NAMES.size(), entries.size(), nsym, plt.size(), vs.size(), vnamed, vover,
            entries.size() - GUEST_NAMES.size(), entries.size() - (size_t)nsym);
    if (!libsig_names.empty()) fprintf(stderr, "; --libsig-names: %ld named, %ld skipped (retail name wins)", nlib[0], nlib[1]);
    fputc('\n', stderr);
}

}  // namespace glgen
