// glgen/a32/nso32.cpp: guestlifter/a32/nso32.py (the AArch32 NSO loader) plus the Python text helpers of the A32
// generator (repr of str / float, utf-8 'replace' decoding). SPDX-License-Identifier: MIT
#include "a32.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace glgen {
std::vector<uint8_t> lz4_block_decompress(const uint8_t *src, size_t n, size_t out_size);  // glgen/nso.cpp
}

namespace glgen32 {

const char *const KIND_NAMES[] = {"op", "b", "bl", "blx", "bx", "ret", "jt_add", "jt_ldr", "trap"};

std::string hx(int64_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%xu", (unsigned)((uint64_t)v & 0xFFFFFFFFu));
    return b;
}
std::string hexs(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "%llx", (unsigned long long)v);
    return b;
}

// repr(str): single quotes unless the text has ' and no "; backslash escapes for \\, the quote, \t \n \r and other
// non-printable ASCII (\xNN); non-ASCII kept as it is (printable in the names we see).
std::string py_repr_str(const std::string &s) {
    bool sq = s.find('\'') != std::string::npos, dq = s.find('"') != std::string::npos;
    char q = (sq && !dq) ? '"' : '\'';
    std::string o(1, q);
    for (unsigned char ch : s) {
        if (ch == q || ch == '\\') { o += '\\'; o += (char)ch; }
        else if (ch == '\t') o += "\\t";
        else if (ch == '\n') o += "\\n";
        else if (ch == '\r') o += "\\r";
        else if (ch < 0x20 || ch == 0x7F) { char b[8]; snprintf(b, sizeof b, "\\x%02x", ch); o += b; }
        else o += (char)ch;
    }
    o += q;
    return o;
}

// repr(float): the shortest round-trip digits; fixed notation for 1e-4 <= |v| < 1e16, else d.ddde+XX.
std::string py_float_repr(double v) {
    if (std::isnan(v)) return "nan";
    if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
    if (v == 0) return std::signbit(v) ? "-0.0" : "0.0";
    char buf[64];
    auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
    std::string s(buf, r.ptr);
    bool neg = s[0] == '-';
    if (neg) s.erase(0, 1);
    size_t e = s.find('e');
    int exp = std::stoi(s.substr(e + 1));
    std::string digits;
    for (size_t i = 0; i < e; i++)
        if (s[i] != '.') digits += s[i];
    std::string o = neg ? "-" : "";
    if (exp >= -4 && exp < 16) {
        int point = exp + 1;  // digits before the point
        if (point <= 0) {
            o += "0." + std::string((size_t)-point, '0') + digits;
        } else if ((size_t)point >= digits.size()) {
            o += digits + std::string((size_t)point - digits.size(), '0') + ".0";
        } else {
            o += digits.substr(0, (size_t)point) + "." + digits.substr((size_t)point);
        }
    } else {
        o += digits.substr(0, 1);
        if (digits.size() > 1) o += "." + digits.substr(1);
        char eb[16];
        snprintf(eb, sizeof eb, "e%c%02d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
        o += eb;
    }
    return o;
}

// bytes.decode('utf-8', 'replace'): each maximal invalid subpart becomes U+FFFD.
static std::string utf8_replace(const uint8_t *p, size_t n) {
    std::string o;
    o.reserve(n);
    static const char FFFD[] = "\xEF\xBF\xBD";
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        if (c < 0x80) { o += (char)c; i++; continue; }
        int need;
        uint8_t lo = 0x80, hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c == 0xE0) { need = 2; lo = 0xA0; }
        else if (c >= 0xE1 && c <= 0xEC) need = 2;
        else if (c == 0xED) { need = 2; hi = 0x9F; }
        else if (c >= 0xEE && c <= 0xEF) need = 2;
        else if (c == 0xF0) { need = 3; lo = 0x90; }
        else if (c >= 0xF1 && c <= 0xF3) need = 3;
        else if (c == 0xF4) { need = 3; hi = 0x8F; }
        else { o += FFFD; i++; continue; }
        size_t j = i + 1;
        bool ok = true;
        for (int k = 0; k < need; k++, j++) {
            uint8_t l = k == 0 ? lo : 0x80, h = k == 0 ? hi : 0xBF;
            if (j >= n || p[j] < l || p[j] > h) { ok = false; break; }
        }
        if (ok) { o.append((const char *)p + i, j - i); i = j; }
        else { o += FFFD; i = j; }
    }
    return o;
}

static uint32_t rd32(const std::vector<uint8_t> &b, int64_t off) {
    if (off < 0 || (uint64_t)off + 4 > b.size()) throw PyFatal("struct.error", "unpack_from out of range");
    uint32_t v;
    memcpy(&v, &b[(size_t)off], 4);
    return v;
}

uint32_t Nso32::u32(int64_t off) const { return rd32(image, off); }

std::string Nso32::cstr(int64_t off) const {
    if (off < 0 || (uint64_t)off > image.size()) throw PyFatal("ValueError", "cstr");
    const uint8_t *b = image.data() + off, *e = (const uint8_t *)memchr(b, 0, image.size() - (size_t)off);
    if (!e) throw PyFatal("ValueError", "subsection not found");
    return utf8_replace(b, (size_t)(e - b));
}

Nso32::Nso32(const std::string &p) : path(p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw PyFatal("FileNotFoundError", p);
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (raw.size() < 0x100 || memcmp(raw.data(), "NSO0", 4)) throw PyFatal("ValueError", p + ": not an NSO");
    uint32_t flags = rd32(raw, 0xC);
    {
        size_t e = 0x60;
        while (e > 0x40 && raw[e - 1] == 0) e--;
        for (size_t i = 0x40; i < e; i++) { char b[4]; snprintf(b, sizeof b, "%02x", raw[i]); build_id += b; }
    }
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> segs;
    for (int i = 0; i < 3; i++) {
        uint32_t fo = rd32(raw, 0x10 + i * 0x10), mo = rd32(raw, 0x14 + i * 0x10), ds = rd32(raw, 0x18 + i * 0x10);
        uint32_t cs = rd32(raw, 0x60 + i * 4);
        size_t a = std::min<size_t>(fo, raw.size()), b = std::min<size_t>((size_t)fo + cs, raw.size());
        std::vector<uint8_t> d(raw.begin() + a, raw.begin() + b);
        if (flags & (1u << i)) d = glgen::lz4_block_decompress(d.data(), d.size(), ds);
        segs.emplace_back(mo, std::move(d));
    }
    bss_size = rd32(raw, 0x3C);
    text = {segs[0].first, (uint32_t)segs[0].second.size()};
    rodata = {segs[1].first, (uint32_t)segs[1].second.size()};
    data = {segs[2].first, (uint32_t)segs[2].second.size()};
    uint64_t end = (uint64_t)segs[2].first + segs[2].second.size() + bss_size;
    size = (uint32_t)((end + 0xFFF) & ~0xFFFull);
    image.assign(size, 0);
    for (auto &s : segs) {
        if ((uint64_t)s.first + s.second.size() > image.size()) image.resize((size_t)s.first + s.second.size());  // (bytearray slice grows)
        if (!s.second.empty()) memcpy(image.data() + s.first, s.second.data(), s.second.size());  // an empty segment has no data pointer
    }
    // _parse
    uint32_t mod0 = u32(4);
    if ((uint64_t)mod0 + 4 > image.size() || memcmp(image.data() + mod0, "MOD0", 4)) throw PyFatal("ValueError", p + ": no MOD0");
    auto rel = [&](int i) { return (int64_t)mod0 + (int32_t)u32((int64_t)mod0 + 4 + i * 4); };
    int64_t dynamic = rel(0);
    std::vector<uint32_t> needed;
    int64_t off = dynamic;
    while (true) {
        int32_t tag = (int32_t)u32(off);
        uint32_t val = u32(off + 4);
        off += 8;
        if (tag == 0) break;
        if (tag == 1) needed.push_back(val);
        dyn.emplace(tag, val);  // setdefault
    }
    uint32_t st = dyn.count(5) ? dyn[5] : 0;
    for (uint32_t n : needed) cstr((int64_t)st + n);  // (self.needed: read for its errors only)
    if (dyn.count(4) && dyn.count(6)) {
        uint32_t cnt = u32((int64_t)dyn[4] + 4);
        for (uint32_t i = 0; i < cnt; i++) {
            int64_t o = (int64_t)dyn[6] + (int64_t)i * 16;
            uint32_t nm = u32(o), val = u32(o + 4), sz = u32(o + 8);
            uint32_t w3 = u32(o + 12);
            syms.push_back({cstr((int64_t)st + nm), val, sz, (uint8_t)(w3 & 0xFF), (uint16_t)(w3 >> 16)});
        }
    }
    const int32_t pairs[2][2] = {{17, 18}, {23, 2}};
    for (auto &bt : pairs) {
        if (!dyn.count(bt[0])) continue;
        if (!dyn.count(bt[1])) throw PyFatal("KeyError", std::to_string(bt[1]));
        uint32_t cnt = dyn[bt[1]] / 8;
        for (uint32_t i = 0; i < cnt; i++) {
            int64_t o = (int64_t)dyn[bt[0]] + (int64_t)i * 8;
            uint32_t r_off = u32(o), r_info = u32(o + 4);
            relocs.push_back({r_off, r_info & 0xFF, r_info >> 8, u32(r_off)});
        }
    }
    if (dyn.count(25)) {
        uint32_t n = (dyn.count(27) ? dyn[27] : 0) / 4;
        for (uint32_t i = 0; i < n; i++) init_array.push_back(dyn[25] + 4 * i);
    }
}

}  // namespace glgen32
