// AGL shader archives (agl_archive.h): Yaz0, SARC and the compiled shader archive (BAHS), read on the player's machine
// to give post passes program names. The layout follows a clean-room prose specification written from a review of an
// existing format tool (THIRD_PARTY.md, "AGL shader-archive layout"); this file was written from that text alone and holds
// no code from the tool. Every field is little-endian (Yaz0's header is big-endian) and many are unaligned: all reads
// are byte-wise with bounds checks. Nothing read here (names, hashes) is ever committed: the results stay in the
// player's own cache/ folder.
// SPDX-License-Identifier: MIT
#include "agl_archive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd32(const uint8_t *d, size_t o) { uint32_t v; memcpy(&v, d + o, 4); return v; }
static uint64_t rd64(const uint8_t *d, size_t o) { uint64_t v; memcpy(&v, d + o, 8); return v; }
static uint32_t be32(const uint8_t *d) { return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3]; }

uint64_t agl_fnv(const uint8_t *d, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 0x100000001B3ull; }
    return h;
}

// ---- Yaz0: "Yaz0", u32 BE decompressed size, u32 BE alignment, 4 reserved, stream from 0x10. A group byte, most
// significant bit first: 1 = one literal byte; 0 = a back-reference of 2 bytes (high nibble = length - 2, 0 = a third
// byte follows and the length is that byte + 0x12; low 12 bits = distance - 1). References may overlap their output.
size_t agl_yaz0_size(const uint8_t *d, size_t n) {
    if (n < 0x10 || memcmp(d, "Yaz0", 4)) return 0;
    return be32(d + 4);
}
bool agl_yaz0_decode(const uint8_t *d, size_t n, uint8_t *out, size_t outn) {
    size_t i = 0x10, o = 0;
    if (n < 0x10) return false;
    while (o < outn) {
        if (i >= n) return false;
        uint8_t g = d[i++];
        for (int b = 7; b >= 0 && o < outn; b--) {
            if (g >> b & 1) {
                if (i >= n) return false;
                out[o++] = d[i++];
                continue;
            }
            if (i + 2 > n) return false;
            size_t len = d[i] >> 4, dist = ((size_t)(d[i] & 0xF) << 8 | d[i + 1]) + 1;
            i += 2;
            if (!len) {
                if (i >= n) return false;
                len = (size_t)d[i++] + 0x12;
            } else len += 2;
            if (dist > o) return false;
            if (len > outn - o) len = outn - o;
            for (size_t k = 0; k < len; k++, o++) out[o] = out[o - dist];
        }
    }
    return true;
}

// ---- SARC: header 0x14 (magic, u16 header size, u16 0xFEFF, u32 file size, u32 data start, u16 version, u16 pad),
// SFAT (magic, u16 size 0xC, u16 node count, u32 hash multiplier, then 16-byte nodes: name hash, attributes (top byte 1 =
// named, low 24 bits = name offset / 4), data begin, data end, both from data start), SFNT (magic, u16 8, u16 pad, names).
int agl_sarc_each(const uint8_t *d, size_t n, agl_file_fn fn, void *ctx) {
    if (n < 0x14 + 0xC + 8 || memcmp(d, "SARC", 4) || d[6] != 0xFF || d[7] != 0xFE) return -1;
    size_t hl = d[4] | (size_t)d[5] << 8, data = rd32(d, 0xC);
    if (hl + 0xC > n || memcmp(d + hl, "SFAT", 4) || data > n) return -1;
    size_t fl = d[hl + 4] | (size_t)d[hl + 5] << 8, nodes = d[hl + 6] | (size_t)d[hl + 7] << 8;
    size_t nt = hl + fl + nodes * 16;
    if (nt + 8 > n || memcmp(d + nt, "SFNT", 4)) return -1;
    size_t names = nt + (d[nt + 4] | (size_t)d[nt + 5] << 8);
    int k = 0;
    for (size_t i = 0; i < nodes; i++) {
        size_t e = hl + fl + i * 16;
        uint32_t attr = rd32(d, e + 4), b = rd32(d, e + 8), x = rd32(d, e + 12);
        if (attr >> 24 != 1 || b > x || data + x > n) continue;
        size_t no = names + (size_t)(attr & 0xFFFFFF) * 4;
        if (no >= data) continue;
        const uint8_t *z = memchr(d + no, 0, data - no);
        if (!z) continue;
        if (fn) fn((const char *)d + no, d + data + b, x - b, ctx);
        k++;
    }
    return k;
}

// ---- the compiled archive
bool agl_macro(const AglProgram *p, uint32_t i, const char **name, uint32_t *nvals) {
    const uint8_t *m = p->macros;
    for (uint32_t k = 0; k < p->nmacros && m && m + 0x10 <= p->macros_end; k++) {
        uint32_t sz = rd32(m, 0);
        if (k == i) {
            if (name) *name = (const char *)m + 0x10;
            if (nvals) *nvals = rd32(m, 8);
            return true;
        }
        m += sz;
    }
    return false;
}
const char *agl_macro_value(const AglProgram *p, uint32_t i, uint32_t j) {
    const uint8_t *m = p->macros;
    for (uint32_t k = 0; k < i && m; k++) m += rd32(m, 0);
    if (!m || i >= p->nmacros || m + 0x10 > p->macros_end) return NULL;
    uint32_t sz = rd32(m, 0), nl = rd32(m, 4), nv = rd32(m, 8);
    if (j >= nv) return NULL;
    const uint8_t *s = m + 0x10 + nl, *end = m + sz;
    for (uint32_t k = 0; k < j && s < end; k++) {
        const uint8_t *z = memchr(s, 0, (size_t)(end - s));
        if (!z) return NULL;
        s = z + 1;
    }
    return s < end && memchr(s, 0, (size_t)(end - s)) ? (const char *)s : NULL;
}
uint32_t agl_combo_digit(const AglProgram *p, uint32_t combo, uint32_t i, bool first_major) {
    if (i >= p->nmacros) return UINT32_MAX;
    // digits from the least significant macro up
    for (uint32_t step = 0; step < p->nmacros; step++) {
        uint32_t k = first_major ? p->nmacros - 1 - step : step, nv = 0;
        if (!agl_macro(p, k, NULL, &nv) || !nv) return UINT32_MAX;
        if (k == i) return combo % nv;
        combo /= nv;
    }
    return UINT32_MAX;
}
size_t agl_combo_text(const AglProgram *p, uint32_t combo, char *out, size_t cap) {
    size_t o = 0;
    if (cap) out[0] = 0;
    for (uint32_t i = 0; i < p->nmacros && o + 1 < cap; i++) {
        const char *name = NULL, *v = agl_macro_value(p, i, agl_combo_digit(p, combo, i, true));
        agl_macro(p, i, &name, NULL);
        size_t l = (size_t)snprintf(out + o, cap - o, "%s%s=%s", o ? "," : "", name ? name : "?", v ? v : "?");
        o += l < cap - o ? l : cap - o - 1;
    }
    return o;
}
bool agl_combo_match(const AglProgram *p, uint32_t combo, const char *filter) {
    while (filter && *filter) {
        const char *e = strchr(filter, ','), *eq = strchr(filter, '=');
        size_t n = e ? (size_t)(e - filter) : strlen(filter);
        if (!eq || eq >= filter + n) return false;
        size_t kl = (size_t)(eq - filter), vl = n - kl - 1;
        bool found = false;
        for (uint32_t i = 0; i < p->nmacros && !found; i++) {
            const char *name = NULL;
            agl_macro(p, i, &name, NULL);
            if (!name || strlen(name) != kl || memcmp(name, filter, kl)) continue;
            const char *v = agl_macro_value(p, i, agl_combo_digit(p, combo, i, true));
            if (!v || strlen(v) != vl || memcmp(v, eq + 1, vl)) return false;
            found = true;
        }
        if (!found) return false;
        filter += n + (e ? 1 : 0);
    }
    return true;
}

// Header: "BAHS", u32 version (9), u32 file size, u32 5 at 0x0C, 0x10, u32 string pool size (0x1000; a multiple of
// 0x1000), u32 binary region size, u32 binary region start; the pool at 0x150 (its first string is the archive's name).
// Metadata at M = 0x150 + pool: u32 program table offset (from M), u32 variation count, the variation records back to
// back. A variation record: u32 size, u32 stage, u32 0, u32 size - 0x10, then at P = record + 0x10: u64 code offset
// (from the binary region), u32 control size, i32 control offset (from P: +0x60 = local, right after the fixed fields;
// negative = an earlier record's identical control), u32 0, then six reflection pairs (u32 count, u64 offset from P,
// unaligned) at P+0x14 + 12 k: uniform blocks, storage buffers, attributes, uniforms, samplers, images. The tables sit
// after the control section when it is local, else from P+0x5C, back to back in any order.
// Current-layout test (every record): the control offset is +0x60, or it is negative and every non-empty table starts
// at P+0x5C or later with the first at exactly P+0x5C. The older layout (no buffer pair, 12 bytes shorter) fails it.
// The program table: u32 size, u32 count, program records: u32 size, u32 name length (with NUL), u32 stage mask,
// u32 first variation, the name, then three sub-sections (u32 size with its header, u32 count); the first holds the
// macros: u32 size, u32 name length, u32 value count, u32 trailing name length, the name, the values, the trailing name.
// A program owns stages x combinations records from its first; in groups of `stages` per combination, the stages in
// mask-bit order.
#define CTRL_MAGIC 0x98761234u
#define CODE_MAGIC 0x12345678u
#define REC_FIXED 0x6Cu       // record prefix + fixed fields up to the end of the image pair (P+0x5C)
#define LOCAL_CTL 0x60u
static const uint32_t refl_esz[AGL_NREFL] = {16, 16, 12, 12, 12, 12};

const char *agl_error(int rc) {
    switch (rc) {
    case AGL_EFORMAT: return "not a compiled AGL shader archive";
    case AGL_EVERSION: return "archive version is not 9";
    case AGL_ETARGET: return "header word 0x0C is not 5 (another target)";
    case AGL_EPOOL: return "string pool size is not a multiple of 0x1000";
    case AGL_ELAYOUT: return "a record is not in the current layout (older layout not read)";
    case AGL_EBOUNDS: return "a size or offset does not fit the file";
    case AGL_ENOMEM: return "out of memory";
    default: return rc < 0 ? "unknown error" : "ok";
    }
}

bool agl_refl(const AglVariation *v, int t, uint32_t i, AglSymbol *out) {
    if (t < 0 || t >= AGL_NREFL || i >= v->nrefl[t] || !v->refl[t]) return false;
    const uint8_t *e = v->refl[t] + (size_t)i * refl_esz[t];
    uint64_t no = rd64(e, 0);
    AglSymbol s = {.binding = -1};
    if (v->pool && no < v->pool_size && memchr(v->pool + no, 0, v->pool_size - no)) s.name = v->pool + no;
    if (t == AGL_UNIFORMS) s.value = rd32(e, 8);
    else s.binding = (int32_t)rd32(e, 8);
    if (t == AGL_BLOCKS || t == AGL_BUFFERS) s.value = rd32(e, 12);
    if (out) *out = s;
    return true;
}

// checks record R (size rsz) against the current layout and its own bounds; fills the reflection tables when tab
static int check_record(const uint8_t *d, size_t R, size_t rsz, size_t first_rec, const uint8_t **tab, uint32_t *cnt) {
    size_t P = R + 0x10, end = R + rsz;
    int32_t cofs = (int32_t)rd32(d, P + 0xC);
    uint32_t csz = rd32(d, P + 8);
    size_t base;
    if (cofs == (int32_t)LOCAL_CTL) {
        if (end < P + LOCAL_CTL || csz > end - (P + LOCAL_CTL)) return AGL_EBOUNDS;
        base = LOCAL_CTL + csz;
    } else if (cofs < 0) {
        if ((uint64_t)-(int64_t)cofs > P - first_rec) return AGL_EBOUNDS;   // (an earlier record's control)
        base = REC_FIXED - 0x10;
    } else return AGL_ELAYOUT;
    uint64_t lo = UINT64_MAX;
    for (int k = 0; k < AGL_NREFL; k++) {
        uint32_t c = rd32(d, P + 0x14 + 12 * (size_t)k);
        uint64_t o = rd64(d, P + 0x18 + 12 * (size_t)k);
        if (tab) tab[k] = NULL, cnt[k] = 0;
        if (!c) continue;
        if (o < base) return cofs < 0 ? AGL_ELAYOUT : AGL_EBOUNDS;
        if (o > end - P || (uint64_t)c * refl_esz[k] > end - P - o) return AGL_EBOUNDS;
        if (o < lo) lo = o;
        if (tab) tab[k] = d + P + o, cnt[k] = c;
    }
    if (cofs < 0 && lo != UINT64_MAX && lo != base) return AGL_ELAYOUT;
    return 0;
}

int agl_bahs_each(const uint8_t *d, size_t n, agl_var_fn fn, void *ctx) {
    if (n < 0x150 + 8 || memcmp(d, "BAHS", 4)) return AGL_EFORMAT;
    if (rd32(d, 4) != 9) return AGL_EVERSION;
    if (rd32(d, 0xC) != 5) return AGL_ETARGET;
    size_t pool = rd32(d, 0x14), bsz = rd32(d, 0x18), bst = rd32(d, 0x1C);
    if (!pool || pool & 0xFFF) return AGL_EPOOL;
    if (pool > n - 0x150 - 8 || bst > n || bsz > n - bst) return AGL_EBOUNDS;
    const char *archive = (const char *)d + 0x150;
    if (!memchr(archive, 0, pool)) return AGL_EBOUNDS;
    size_t M = 0x150 + pool, T = M + rd32(d, M);
    uint32_t nvar = rd32(d, M + 4);
    if (T < M + 8 || T + 8 > n || T > bst) return AGL_EBOUNDS;
    if (nvar > (T - M - 8) / REC_FIXED) return AGL_EBOUNDS;
    uint32_t *rec = malloc(((size_t)nvar + 1) * sizeof *rec);
    if (!rec) return AGL_ENOMEM;
    int rc = 0;
#define FAIL(e) do { rc = (e); goto out; } while (0)
    size_t r = M + 8;
    for (uint32_t i = 0; i < nvar; i++) {
        uint32_t sz = r + REC_FIXED <= T ? rd32(d, r) : 0;
        if (sz < REC_FIXED || sz > T - r) FAIL(AGL_EBOUNDS);
        int e = check_record(d, r, sz, M + 8, NULL, NULL);
        if (e) FAIL(e);
        rec[i] = (uint32_t)r;
        r += sz;
    }
    if (r != T) FAIL(AGL_EBOUNDS);   // (the variation table ends where the program table starts)
    size_t tsz = rd32(d, T), tend = T + tsz;
    uint32_t nprog = rd32(d, T + 4);
    if (tsz < 8 || tend > n) FAIL(AGL_EBOUNDS);
    // first pass: every program record and its range (so fn never sees an archive that fails later)
    for (int pass = 0; pass < 2; pass++) {
        size_t q = T + 8;
        for (uint32_t pi = 0; pi < nprog; pi++) {
            if (q + 0x10 > tend) FAIL(AGL_EBOUNDS);
            uint32_t qsz = rd32(d, q), nl = rd32(d, q + 4);
            if (qsz < 0x10 + 8 || qsz > tend - q || nl < 1 || nl > qsz - 0x10 - 8 || d[q + 0x10 + nl - 1]) FAIL(AGL_EBOUNDS);
            AglProgram p = {.name = (const char *)d + q + 0x10, .stage_mask = rd32(d, q + 8), .first = rd32(d, q + 0xC)};
            size_t ms = q + 0x10 + nl, mz = rd32(d, ms);
            if (mz < 8 || mz > q + qsz - ms) FAIL(AGL_EBOUNDS);
            p.nmacros = rd32(d, ms + 4), p.macros = d + ms + 8, p.macros_end = d + ms + mz;
            uint64_t combos = 1;
            const uint8_t *m = p.macros;
            for (uint32_t k = 0; k < p.nmacros; k++) {
                uint32_t esz = m + 0x10 <= p.macros_end ? rd32(m, 0) : 0, enl = esz ? rd32(m, 4) : 0, nv = esz ? rd32(m, 8) : 0;
                if (esz < 0x10 || esz > (size_t)(p.macros_end - m) || !nv || enl > esz - 0x10) FAIL(AGL_EBOUNDS);
                combos *= nv;
                if (combos > nvar) FAIL(AGL_EBOUNDS);
                m += esz;
            }
            uint32_t stages = (uint32_t)__builtin_popcount(p.stage_mask & 0xF), order[4], s = 0;
            for (uint32_t b = 0; b < 4; b++)
                if (p.stage_mask >> b & 1) order[s++] = b;
            p.combos = (uint32_t)combos, p.count = stages * (uint32_t)combos;
            if (!stages || (p.stage_mask & ~0xFu) || p.first > nvar || p.count > nvar - p.first) FAIL(AGL_EBOUNDS);
            for (uint32_t k = 0; k < p.count; k++) {
                size_t R = rec[p.first + k], P = R + 0x10, rsz = rd32(d, R);
                AglVariation v = {.archive = archive, .prog = &p, .index = p.first + k, .combo = k / stages, .stage = rd32(d, R + 4),
                                  .pool = archive, .pool_size = (uint32_t)pool};
                if (v.stage != order[k % stages]) FAIL(AGL_ELAYOUT);   // (stages in mask-bit order inside a group)
                if (!pass) continue;
                check_record(d, R, rsz, M + 8, v.refl, v.nrefl);
                uint64_t co = rd64(d, P);
                int32_t cofs = (int32_t)rd32(d, P + 0xC);
                int64_t ctl = (int64_t)P + cofs;
                if (co < bsz && ctl >= 0 && (uint64_t)ctl + 0x704 <= n && rd32(d, (size_t)ctl) == CTRL_MAGIC) {
                    const uint8_t *code = d + bst + co;
                    uint64_t len = (uint64_t)rd32(d, (size_t)ctl + 0x700) + rd32(d, (size_t)ctl + 0x6FC);
                    v.code = code;
                    if (rd32(d, (size_t)ctl + 0x700) && len <= bsz - co) v.code_len = (uint32_t)len, v.code_hash = agl_fnv(code, len);
                    if (bsz - co >= 0x34 && rd32(code, 0) == CODE_MAGIC) {
                        v.nvn_header = true;
                        v.sph_type = rd32(code, 0x30) >> 10 & 0xF;
                        if (bsz - co >= 0x230) v.skip_hash = agl_fnv(code + 0x30, 0x200);
                    }
                }
                if (fn) fn(&v, ctx);
                rc++;
            }
            q += qsz;
        }
    }
#undef FAIL
out:
    free(rec);
    return rc;
}
