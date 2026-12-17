// Function starts from the module's unwind data (port of guestlifter/analyze.py eh_frame_functions and helpers).
// SPDX-License-Identifier: MIT. guest-lifter's own code (analyze.py: the decoder follows nxrt f82b856, Unlicense,
// re-written there; the raw .eh_frame walk and the warn-and-skip are ours). Python ints are unbounded: values are
// carried as 128-bit here, and a start outside int64 is returned as -1 (never inside the text, as in Python).
#include "expected.hpp"
#include "glgen_internal.hpp"

#include <cstdio>
#include <optional>

namespace glgen {

namespace {

typedef __int128 i128;

struct EhEncodingError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// (Python's ValueError / IndexError, which eh_frame_walk also catches)
struct PyValueError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const int DW_EH_PE_omit = 0xFF;

std::string fmt(const char *f, long long a) {
    char b[128];
    snprintf(b, sizeof b, f, a);
    return b;
}

uint8_t at(const std::vector<uint8_t> &img, i128 off) {
    if (off < 0 || off >= (i128)img.size()) throw PyValueError("index out of range");  // (IndexError)
    return img[(size_t)off];
}

// analyze._leb128
std::pair<i128, int> leb128(const std::vector<uint8_t> &img, i128 off, bool sgn) {
    i128 v = 0;
    int shift = 0, size = 0;
    for (;;) {
        if (off + size >= (i128)img.size() || size > 10) throw EhEncodingError(fmt("bad leb128 at %#llx", (long long)off));
        uint8_t b = at(img, off + size);
        size++;
        if (shift < 120) v |= (i128)(b & 0x7F) << shift;
        shift += 7;
        if (!(b & 0x80)) {
            if (sgn && (b & 0x40)) v -= (i128)1 << shift;
            return {v, size};
        }
    }
}

// analyze.read_encoded: (value or none for omit, encoded size)
std::pair<std::optional<i128>, int> read_encoded(const std::vector<uint8_t> &img, i128 off, int enc, i128 pc_base,
                                                 i128 text_base = 0, std::optional<i128> func_base = std::nullopt) {
    if (enc == DW_EH_PE_omit) return {std::nullopt, 0};
    int fm = enc & 0x0F, app = enc & 0x70;
    i128 start = off;
    if (app == 0x50) {  // aligned
        off = (off + 7) & ~(i128)7;
        fm = 0x00;
    }
    i128 v;
    int size;
    int fixed = (fm == 0x00 || fm == 0x04 || fm == 0x0C) ? 8 : (fm == 0x02 || fm == 0x0A) ? 2 : (fm == 0x03 || fm == 0x0B) ? 4 : 0;
    if (fixed) {
        if (off + fixed > (i128)img.size()) throw EhEncodingError(fmt("read past image at %#llx", (long long)off));
        if (off < 0) throw PyValueError("struct.error");
        uint64_t u = 0;
        for (int i = fixed - 1; i >= 0; i--) u = (u << 8) | img[(size_t)off + i];
        if (fm == 0x0A) v = (int16_t)u;
        else if (fm == 0x0B) v = (int32_t)u;
        else if (fm == 0x0C) v = (int64_t)u;
        else v = (i128)u;
        size = fixed;
    } else if (fm == 0x01) {  // uleb128
        auto r = leb128(img, off, false);
        v = r.first, size = r.second;
    } else if (fm == 0x09) {  // sleb128
        auto r = leb128(img, off, true);
        v = r.first, size = r.second;
    } else {
        throw EhEncodingError(fmt("unsupported encoding %#x", enc));
    }
    size += (int)(off - start);
    if (app == 0x10) v += off;  // pcrel
    else if (app == 0x20) v += text_base;  // textrel
    else if (app == 0x30) v += pc_base;  // datarel
    else if (app == 0x40) {  // funcrel
        if (!func_base) throw EhEncodingError(fmt("funcrel encoding %#x outside an FDE", enc));
        v += *func_base;
    } else if (app != 0x00 && app != 0x50) {
        throw EhEncodingError(fmt("unsupported encoding %#x", enc));
    }
    if (enc & 0x80) {  // indirect: the value is the address of the pointer
        if (!(0 <= v && v <= (i128)img.size() - 8)) throw EhEncodingError(fmt("indirect pointer %#llx outside the image", (long long)v));
        uint64_t u = 0;
        for (int i = 7; i >= 0; i--) u = (u << 8) | img[(size_t)v + i];
        v = (i128)u;
    }
    return {v, size};
}

// read_encoded with an unusable encoding as a value (series G): the error text, for the callers that warn and go on.
// Python's ValueError / IndexError (PyValueError) still propagate: eh_frame_walk handles them.
Expected<std::pair<std::optional<i128>, int>, std::string> read_encoded_v(const std::vector<uint8_t> &img, i128 off, int enc,
                                                                          i128 pc_base, i128 text_base) {
    try {
        return read_encoded(img, off, enc, pc_base, text_base);
    } catch (const EhEncodingError &e) {
        return Unexpected(std::string(e.what()));
    }
}

void warn(const std::string &msg) { fprintf(stderr, "analyze: module: %s\n", msg.c_str()); }

int64_t to_start(i128 v) { return (v < 0 || v > (i128)INT64_MAX) ? -1 : (int64_t)v; }

// analyze._hdr_table: has_starts false = header not usable; frame none = cannot be read
void hdr_table(const std::vector<uint8_t> &img, uint64_t hdr, i128 text_base, bool &has_starts,
               std::vector<int64_t> &starts, std::optional<i128> &frame) {
    has_starts = false;
    frame.reset();
    if (img[hdr] != 1) return;  // some newer modules point MOD0 at .eh_frame itself, not .eh_frame_hdr
    int ptr_enc = img[hdr + 1], cnt_enc = img[hdr + 2], tbl_enc = img[hdr + 3];
    i128 off = hdr + 4;
    auto r = read_encoded_v(img, off, ptr_enc, hdr, text_base);
    if (!r) {
        warn(".eh_frame_hdr eh_frame_ptr: " + r.error());
        return;
    }
    frame = r->first;
    off += r->second;
    try {
        if (cnt_enc == DW_EH_PE_omit || tbl_enc == DW_EH_PE_omit) return;
        auto c = read_encoded(img, off, cnt_enc, hdr, text_base);
        off += c.second;
        i128 count = *c.first;
        std::vector<int64_t> st;
        for (i128 i = 0; i < count; i++) {
            auto l = read_encoded(img, off, tbl_enc, hdr, text_base);
            off += l.second;
            auto l2 = read_encoded(img, off, tbl_enc, hdr, text_base);
            off += l2.second;
            st.push_back(to_start(*l.first));
        }
        starts = std::move(st);
        has_starts = true;
    } catch (const EhEncodingError &e) {
        warn(std::string(".eh_frame_hdr table: ") + e.what() + "; walking .eh_frame instead");
    }
}

// analyze._parse_cie: the FDE pointer encoding
int parse_cie(const std::vector<uint8_t> &img, i128 off, i128 end, i128 text_base) {
    int version = at(img, off);
    off += 1;
    i128 z = -1;
    for (i128 i = off; i < end && i < (i128)img.size(); i++)
        if (img[(size_t)i] == 0) {
            z = i;
            break;
        }
    if (z < 0) throw PyValueError("subsection not found");
    std::string aug(img.begin() + (size_t)off, img.begin() + (size_t)z);
    off = z + 1;
    if (aug.find("eh") != std::string::npos) off += 8;  // old GCC: an extra pointer-sized word
    off += leb128(img, off, false).second;  // code alignment
    off += leb128(img, off, true).second;   // data alignment
    if (version == 1) off += 1;             // return address register
    else off += leb128(img, off, false).second;
    int fde_enc = 0x00;
    if (!aug.empty() && aug[0] == 'z') {
        off += leb128(img, off, false).second;
        for (size_t k = 1; k < aug.size(); k++) {
            char c = aug[k];
            if (c == 'R') {
                fde_enc = at(img, off);
                off += 1;
            } else if (c == 'L') {
                off += 1;
            } else if (c == 'P') {
                int penc = at(img, off);
                auto r = read_encoded(img, off + 1, penc, 0, text_base);
                off += 1 + r.second;
            } else if (c == 'S' || c == 'B' || c == 'G') {
            } else {
                throw EhEncodingError("unknown CIE augmentation");
            }
        }
    } else if (!(aug.empty() || aug == "eh")) {
        throw EhEncodingError("unknown CIE augmentation");
    }
    return fde_enc;
}

uint64_t rd(const std::vector<uint8_t> &img, i128 off, int n) {
    uint64_t u = 0;
    for (int i = n - 1; i >= 0; i--) u = (u << 8) | img[(size_t)off + i];
    return u;
}

// analyze.eh_frame_walk
std::vector<int64_t> eh_frame_walk(const std::vector<uint8_t> &img, i128 start, i128 end, i128 text_base) {
    std::vector<int64_t> starts;
    std::map<i128, int> cies;
    int skipped = 0;
    std::string first;
    i128 off = start;
    i128 len = img.size();
    end = std::min((end && end > start) ? end : len, len);
    while (off + 4 <= end) {
        i128 length = rd(img, off, 4);
        if (length == 0) break;  // terminator
        int hlen = 4;
        if (length == 0xFFFFFFFF) {
            if (off + 12 > end) break;
            length = rd(img, off + 4, 8), hlen = 12;
        }
        i128 body = off + hlen;
        i128 nxt = body + length;
        if (length < 4 || nxt > end) {
            skipped++;
            if (first.empty()) first = "record runs past the section";
            break;
        }
        i128 cid = rd(img, body, 4);
        try {
            if (cid == 0) {
                cies[off] = parse_cie(img, body + 4, nxt, text_base);
            } else {
                i128 cie = body - cid;
                auto it = cies.find(cie);
                if (it == cies.end()) throw EhEncodingError("FDE: no usable CIE");
                auto l = read_encoded(img, body + 4, it->second, 0, text_base);
                if (l.first) starts.push_back(to_start(*l.first));
            }
        } catch (const EhEncodingError &e) {
            skipped++;
            if (first.empty()) first = e.what();
        } catch (const PyValueError &e) {
            skipped++;
            if (first.empty()) first = e.what();
        }
        off = nxt;
    }
    if (skipped) warn(".eh_frame: skipped " + std::to_string(skipped) + " record(s) (first: " + first + ")");
    return starts;
}

}  // namespace

// analyze.eh_frame_functions
std::vector<int64_t> eh_frame_functions(const Nso &n) {
    const auto &img = n.image;
    uint64_t hdr = n.eh_start;
    if (!hdr || hdr + 4 > img.size()) return {};
    i128 text_base = n.text.first;
    bool has;
    std::vector<int64_t> starts;
    std::optional<i128> frame;
    hdr_table(img, hdr, text_base, has, starts, frame);
    if (has) return starts;
    if (frame && 0 < *frame && *frame < (i128)img.size() && *frame != (i128)hdr)
        return eh_frame_walk(img, *frame, img.size(), text_base);  // section end unknown: stop at the terminator
    return eh_frame_walk(img, hdr, n.eh_end, text_base);          // MOD0 points at .eh_frame itself
}

}  // namespace glgen
