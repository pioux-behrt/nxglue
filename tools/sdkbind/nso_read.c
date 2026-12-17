// tools/sdkbind/nso_read.c: an NSO module as sdkbind needs it: segments (LZ4 block), MOD0, the dynamic symbol table
// (DT_HASH or DT_GNU_HASH count), the build id, the sdk version string. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkbind.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

// LZ4 block format: tokens (literal length, match length), literals, 16-bit offsets. Returns the output size or -1.
long sb_lz4_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t tok = src[i++];
        size_t lit = tok >> 4;
        if (lit == 15) { uint8_t b; do { if (i >= n) return -1; b = src[i++]; lit += b; } while (b == 255); }
        if (i + lit > n || o + lit > cap) return -1;
        memcpy(dst + o, src + i, lit);
        i += lit, o += lit;
        if (i == n) break;   // (the last sequence has literals only)
        if (i + 2 > n) return -1;
        size_t off = src[i] | (size_t)src[i + 1] << 8;
        i += 2;
        size_t ml = tok & 15;
        if (ml == 15) { uint8_t b; do { if (i >= n) return -1; b = src[i++]; ml += b; } while (b == 255); }
        ml += 4;
        if (!off || off > o || o + ml > cap) return -1;
        for (size_t k = 0; k < ml; k++, o++) dst[o] = dst[o - off];   // (overlapping copies repeat)
    }
    return (long)o;
}

static const char *cstr(const SbModule *m, uint64_t off) {
    if (off >= m->size) return "";
    const uint8_t *e = memchr(m->image + off, 0, m->size - off);
    return e ? (const char *)(m->image + off) : "";
}

int sb_nso_read(const char *path, const char *name, uint64_t base, SbModule *m, char *why, size_t why_size) {
    memset(m, 0, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name);
    m->base = base;
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, why_size, "%s: cannot open", path); return -1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *raw = n > 0x100 ? malloc((size_t)n) : NULL;
    if (!raw || fread(raw, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(raw); snprintf(why, why_size, "%s: unreadable", path); return -1; }
    fclose(f);
    if (memcmp(raw, "NSO0", 4)) { free(raw); snprintf(why, why_size, "%s: not an NSO file", path); return -1; }
    uint32_t flags = rd32(raw + 0xC);
    uint64_t end = 0;
    struct { uint32_t foff, mem, dec, comp; } seg[3];
    for (int i = 0; i < 3; i++) {
        seg[i].foff = rd32(raw + 0x10 + i * 0x10), seg[i].mem = rd32(raw + 0x14 + i * 0x10), seg[i].dec = rd32(raw + 0x18 + i * 0x10);
        seg[i].comp = rd32(raw + 0x60 + i * 4);
        if ((uint64_t)seg[i].mem + seg[i].dec > end) end = (uint64_t)seg[i].mem + seg[i].dec;
    }
    end += rd32(raw + 0x3C);   // bss
    m->size = (end + 0xFFF) & ~0xFFFull;
    if (m->size > (1ull << 31)) { free(raw); snprintf(why, why_size, "%s: image too large", path); return -1; }
    m->image = calloc(1, (size_t)m->size);
    if (!m->image) { free(raw); snprintf(why, why_size, "out of memory"); return -1; }
    for (int i = 0; i < 3; i++) {
        if ((uint64_t)seg[i].foff + seg[i].comp > (uint64_t)n) { free(raw); snprintf(why, why_size, "%s: segment %d outside the file", path, i); return -1; }
        if (flags & (1u << i)) {
            long got = sb_lz4_decode(raw + seg[i].foff, seg[i].comp, m->image + seg[i].mem, seg[i].dec);
            if (got != (long)seg[i].dec) { free(raw); snprintf(why, why_size, "%s: segment %d does not decompress", path, i); return -1; }
        } else {
            if (seg[i].comp < seg[i].dec) { free(raw); snprintf(why, why_size, "%s: segment %d short", path, i); return -1; }
            memcpy(m->image + seg[i].mem, raw + seg[i].foff, seg[i].dec);
        }
    }
    m->text_lo = seg[0].mem, m->text_hi = (uint64_t)seg[0].mem + seg[0].dec;
    for (int i = 0; i < 32; i++) snprintf(m->build_id + 2 * i, 3, "%02x", raw[0x40 + i]);
    for (int i = 63; i >= 0 && m->build_id[i] == '0'; i--) m->build_id[i] = 0;   // (trailing zero bytes are padding)
    if (strlen(m->build_id) & 1) strcat(m->build_id, "0");
    free(raw);
    // the sdk version string (report only; the layout variant choice of L2 rows starts from it in S4a)
    static const char tag[] = "NintendoSdk_nnSdk-";
    for (uint64_t o = seg[1].mem; o + sizeof tag < (uint64_t)seg[1].mem + seg[1].dec; o++)
        if (!memcmp(m->image + o, tag, sizeof tag - 1)) { snprintf(m->sdk_version, sizeof m->sdk_version, "%s", cstr(m, o)); break; }
    // MOD0 and the dynamic table
    uint32_t mod0 = rd32(m->image + 4);
    if ((uint64_t)mod0 + 8 > m->size || memcmp(m->image + mod0, "MOD0", 4)) { snprintf(why, why_size, "%s: no MOD0", path); return -1; }
    uint64_t dyn = mod0 + (int64_t)(int32_t)rd32(m->image + mod0 + 4), symtab = 0, strtab = 0, hash = 0, gnu = 0;
    for (uint64_t d = dyn; d + 16 <= m->size; d += 16) {
        uint64_t tag2 = rd64(m->image + d), val = rd64(m->image + d + 8);
        if (!tag2) break;
        if (tag2 == 6) symtab = val;
        else if (tag2 == 5) strtab = val;
        else if (tag2 == 4) hash = val;
        else if (tag2 == 0x6ffffef5) gnu = val;
    }
    uint64_t nsyms = 0;
    if (hash && hash + 8 <= m->size) nsyms = rd32(m->image + hash + 4);
    else if (gnu && gnu + 16 <= m->size) {   // (newer sdk modules: the count is the end of the last chain)
        uint32_t nb = rd32(m->image + gnu), symoff = rd32(m->image + gnu + 4), bloom = rd32(m->image + gnu + 8);
        uint64_t b = gnu + 16 + 8ull * bloom, ch = b + 4ull * nb;
        uint32_t last = 0;
        for (uint32_t i = 0; i < nb && b + 4ull * i + 4 <= m->size; i++) if (rd32(m->image + b + 4ull * i) > last) last = rd32(m->image + b + 4ull * i);
        if (last < symoff) nsyms = symoff;
        else {
            while (ch + 4ull * (last - symoff) + 4 <= m->size && !(rd32(m->image + ch + 4ull * (last - symoff)) & 1)) last++;
            nsyms = (uint64_t)last + 1;
        }
    }
    if (!symtab || !strtab || symtab + 24 * nsyms > m->size) nsyms = 0;
    m->syms = calloc(nsyms ? nsyms : 1, sizeof *m->syms);
    for (uint64_t i = 0; i < nsyms; i++) {
        const uint8_t *s = m->image + symtab + 24 * i;
        uint16_t shndx = (uint16_t)(s[6] | s[7] << 8);
        uint8_t info = s[4];
        if (!shndx || (info & 0xF) != 2) continue;   // (defined functions only)
        const char *nm = cstr(m, strtab + rd32(s));
        if (!*nm) continue;
        SbSym *y = &m->syms[m->nsyms++];
        y->name = nm, y->value = rd64(s + 8), y->size = rd64(s + 16);
    }
    return 0;
}

void sb_nso_free(SbModule *m) { free(m->image); free(m->syms); memset(m, 0, sizeof *m); }
