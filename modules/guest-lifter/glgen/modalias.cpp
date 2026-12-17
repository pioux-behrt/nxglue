// glgen modalias <alias nso> <target nso>: is the alias module a byte copy of the target except rodata? (profile key
// module_alias, CONTRACTS r10). SPDX-License-Identifier: MIT. guest-lifter's own code: a port of
// guestlifter/modalias.py (the developer oracle; tests/test_modalias.py runs both), so make gen checks an alias
// without Python (owner 11-21: no Python in builds).
//
// Checked, by sha256 of each part: the segment layout (text / rodata / data offsets and sizes, bss size), the text and
// data bytes, the MOD0 fields, the dynamic table, the dynsym entries and every relocation (RELA, JMPREL and RELR).
// Rodata may differ (a module name, build-specific bytes), but not inside the dynamic table, dynsym, dynstr, the hash
// table, the relocation tables, MOD0 or eh_frame / eh_frame_hdr: those are what the loader and an unwinder read.
// Prints one line, `modalias: <alias> = <target>: ok (...)`, exit 0; or names the first part that differs, exit 1.
// No offsets or bytes of the game are printed beyond counts.
#include "gen_parts.hpp"
#include "sha256.h"

#include <algorithm>
#include <cstdio>
#include <tuple>

namespace glgen {

namespace {

constexpr uint64_t DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8,
                   DT_STRSZ = 10, DT_JMPREL = 23, DT_GNU_HASH = 0x6FFFFEF5;

std::string sha(const Nso &n, std::pair<uint64_t, uint64_t> s) {  // sha256 of a segment, first 16 hex digits
    Sha256 h;
    sha256_init(&h);
    sha256_add(&h, n.image.data() + s.first, s.second);
    char hex[65];
    sha256_hex(&h, hex);
    return std::string(hex, 16);
}

std::vector<std::pair<uint64_t, uint64_t>> dyn_entries(const Nso &n, uint64_t *end) {  // up to and with DT_NULL
    std::vector<std::pair<uint64_t, uint64_t>> out;
    for (uint64_t off = n.dynamic;; off += 16) {
        out.push_back({n.u64(off), n.u64(off + 8)});
        if (out.back().first == 0) {
            if (end) *end = off + 16;
            return out;
        }
    }
}

struct Range {
    const char *name;
    uint64_t lo, hi;
};

std::vector<Range> guarded_ranges(const Nso &n) {  // rodata the loader / unwinder reads (image offsets)
    const auto &d = n.dyn;
    auto get = [&](uint64_t t) { return d.count(t) ? d.at(t) : 0; };
    uint64_t dyn_end = 0;
    dyn_entries(n, &dyn_end);
    uint64_t mod0 = n.u32(4);
    std::vector<Range> r = {{"MOD0", mod0, mod0 + 0x1c},
                            {"dynamic", n.dynamic, dyn_end},
                            {"eh_frame", std::min(n.eh_start, n.eh_end), std::max(n.eh_start, n.eh_end)}};
    if (d.count(DT_STRTAB) && d.count(DT_STRSZ)) r.push_back({"dynstr", get(DT_STRTAB), get(DT_STRTAB) + get(DT_STRSZ)});
    if (d.count(DT_SYMTAB))
        r.push_back({"dynsym", get(DT_SYMTAB), get(DT_SYMTAB) + 24 * std::max<uint64_t>(n.syms.size(), 1)});
    if (d.count(DT_RELA)) r.push_back({"rela", get(DT_RELA), get(DT_RELA) + get(DT_RELASZ)});
    if (d.count(DT_JMPREL)) r.push_back({"jmprel", get(DT_JMPREL), get(DT_JMPREL) + get(DT_PLTRELSZ)});
    if (d.count(DT_HASH)) {
        uint64_t nb = n.u32(get(DT_HASH)), nc = n.u32(get(DT_HASH) + 4);
        r.push_back({"hash", get(DT_HASH), get(DT_HASH) + 4 * (2 + nb + nc)});
    }
    if (d.count(DT_GNU_HASH)) r.push_back({"gnu_hash", get(DT_GNU_HASH), get(DT_GNU_HASH) + 16});  // (header only)
    return r;
}

auto sym_key(const NsoSym &s) { return std::tie(s.name, s.info, s.shndx, s.value, s.size); }
auto rel_key(const NsoReloc &r) { return std::tie(r.off, r.type, r.sym, r.add); }

template <class T, class K> bool same(const std::vector<T> &a, const std::vector<T> &b, K key) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (key(a[i]) != key(b[i])) return false;
    return true;
}

bool compare(const Nso &a, const Nso &t, std::string &msg) {
    auto layout = [](const Nso &n) { return std::make_tuple(n.text, n.rodata, n.data, n.bss_size); };
    auto mod0 = [](const Nso &n) {
        return std::make_tuple(n.dynamic, n.bss_start, n.bss_end, n.eh_start, n.eh_end, n.module_obj);
    };
    const char *bad = layout(a) != layout(t)                         ? "layout"
                      : sha(a, a.text) != sha(t, t.text)             ? "text"
                      : sha(a, a.data) != sha(t, t.data)             ? "data"
                      : mod0(a) != mod0(t)                           ? "MOD0"
                      : dyn_entries(a, nullptr) != dyn_entries(t, nullptr) ? "dynamic"
                      : !same(a.syms, t.syms, sym_key)               ? "dynsym"
                      : !same(a.relocs, t.relocs, rel_key)           ? "relocations"
                                                                     : nullptr;
    if (bad) {
        msg = std::string(bad) + " differs";
        return false;
    }
    uint64_t lo = a.rodata.first, size = a.rodata.second;
    std::vector<uint64_t> diff;
    for (uint64_t i = 0; i < size; i++)
        if (a.image[lo + i] != t.image[lo + i]) diff.push_back(lo + i);
    for (const Range &g : guarded_ranges(a))
        for (uint64_t o : diff)
            if (g.lo <= o && o < g.hi) {
                msg = std::string("rodata differs inside ") + g.name;
                return false;
            }
    size_t runs = 0;
    for (size_t i = 0; i < diff.size(); i++) runs += i == 0 || diff[i - 1] != diff[i] - 1;
    char buf[256];
    snprintf(buf, sizeof buf, "ok (text %s, data %s, bss 0x%llx, %zu relocations, rodata %zu bytes differ in %zu runs)",
             sha(a, a.text).c_str(), sha(a, a.data).c_str(), (unsigned long long)a.bss_size, a.relocs.size(),
             diff.size(), runs);
    msg = buf;
    return true;
}

std::string base_name(const std::string &p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

}  // namespace

int modalias_main(int argc, char **argv) {  // argv[0] = "modalias"
    if (argc != 3) {
        fprintf(stderr, "usage: glgen modalias <alias nso> <target nso>\n");
        return 1;
    }
    Nso a(argv[1]), t(argv[2]);  // (GenError: caught by main, exit 2)
    std::string msg;
    bool ok = compare(a, t, msg);
    printf("modalias: %s = %s: %s\n", base_name(argv[1]).c_str(), base_name(argv[2]).c_str(), msg.c_str());
    return ok ? 0 : 1;
}

}  // namespace glgen
