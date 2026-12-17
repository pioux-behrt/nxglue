// ELF32 dynamic table and relocations (REL, JMPREL, RELR; the addend in place), import binding for 32-bit (AArch32)
// modules. Moved from the A32 ports' own loaders (two identical runtime/loader.c copies), with what the
// 64-bit side has and they lacked: DT_GNU_HASH symbol counts, DT_RELR, RTLD_INTERPOSE, bounded relocation types,
// per-module binding counts. SPDX-License-Identifier: MIT
#include "../kernel/internal.h"

enum { DT_NULL = 0, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_INIT = 12, DT_FINI = 13, DT_SYMBOLIC = 16,
       DT_REL = 17, DT_RELSZ = 18, DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27,
       DT_FINI_ARRAYSZ = 28, DT_FLAGS = 30, DT_RELRSZ = 35, DT_RELR = 36, DT_GNU_HASH = 0x6ffffef5 };
enum { R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23 };

typedef struct { uint32_t name, value, size; uint8_t info, other; uint16_t shndx; } Elf32Sym;
typedef struct { uint32_t off, info; } Elf32Rel;
typedef struct { int32_t tag; uint32_t val; } Elf32Dyn;

static uint32_t rd32(uint64_t a) { uint32_t v; memcpy(&v, nxrt_g2h(a), 4); return v; }

NxrtErr nxrt_elf32_scan(NxrtModule *m) {
    uint64_t base = m->base, gnu_hash = 0;
    if (base + m->bytes > 0x100000000ull) return NXRT_E_FORMAT;   // (32-bit addresses)
    for (const Elf32Dyn *d = nxrt_g2h(m->dynamic); d->tag != DT_NULL; d++) {
        switch (d->tag) {
        case DT_SYMTAB: m->symtab = base + d->val; break;
        case DT_STRTAB: m->strtab = base + d->val; break;
        case DT_HASH: m->nsyms = rd32(base + d->val + 4); break;
        case DT_GNU_HASH: gnu_hash = base + d->val; break;
        case DT_INIT: m->init = base + d->val; break;
        case DT_FINI: m->fini = base + d->val; break;
        case DT_INIT_ARRAY: m->init_array = base + d->val; break;
        case DT_INIT_ARRAYSZ: m->init_array_sz = d->val; break;
        case DT_FINI_ARRAY: m->fini_array = base + d->val; break;
        case DT_FINI_ARRAYSZ: m->fini_array_sz = d->val; break;
        }
    }
    // DT_GNU_HASH only: the symbol count is the end of the last chain (ELF32: 4-byte bloom words)
    if (!m->nsyms && gnu_hash) {
        const uint32_t *h = nxrt_g2h(gnu_hash);
        uint32_t nbuckets = h[0], symoffset = h[1], bloom_size = h[2];
        const uint32_t *buckets = (const uint32_t *)nxrt_g2h(gnu_hash + 16 + 4ull * bloom_size);
        const uint32_t *chain = buckets + nbuckets;
        uint32_t last = 0;
        for (uint32_t i = 0; i < nbuckets; i++) if (buckets[i] > last) last = buckets[i];
        if (last < symoffset) m->nsyms = symoffset;
        else {
            while (!(chain[last - symoffset] & 1)) last++;
            m->nsyms = (uint64_t)last + 1;
        }
    }
    LOG("loaded %-7s at %llx size %llx syms %llu%s\n", m->name, U(base), U(m->bytes), U(m->nsyms), gnu_hash ? " (gnu hash)" : "");
    return NXRT_OK;
}

static const Elf32Sym *sym(const NxrtModule *m, uint64_t i) { return (const Elf32Sym *)nxrt_g2h(m->symtab) + i; }
static const char *symname(const NxrtModule *m, const Elf32Sym *s) { return (const char *)nxrt_g2h(m->strtab + s->name); }

NxrtErr nxrt_elf32_relocate(NxrtModule *m) {
    uint64_t rel = 0, relsz = 0, jmprel = 0, pltsz = 0, relr = 0, relrsz = 0;
    NxrtRelocState st;
    memset(&st, 0, sizeof st);
    for (const Elf32Dyn *d = nxrt_g2h(m->dynamic); d->tag != DT_NULL; d++) {
        if (d->tag == DT_SYMBOLIC || (d->tag == DT_FLAGS && (d->val & 2))) st.symbolic = true;
        if (d->tag == DT_REL) rel = m->base + d->val;
        if (d->tag == DT_RELSZ) relsz = d->val;
        if (d->tag == DT_JMPREL) jmprel = m->base + d->val;
        if (d->tag == DT_PLTRELSZ) pltsz = d->val;
        if (d->tag == DT_RELR) relr = m->base + d->val;
        if (d->tag == DT_RELRSZ) relrsz = d->val;
    }
    // DT_RELR (32-bit words): an even word is an offset (relocate it, then the next word); an odd word a bitmap of the
    // 31 words after the last offset
    if (relr) {
        const uint32_t *e = nxrt_g2h(relr), *end = e + relrsz / 4;
        uint32_t *where = NULL;
        uint64_t nrelr = 0;
        for (; e < end; e++) {
            if (!(*e & 1)) {
                where = nxrt_g2h(m->base + *e);
                *where++ += (uint32_t)m->base, nrelr++;
            } else if (where) {
                uint32_t bits = *e >> 1;
                for (int b = 0; bits; b++, bits >>= 1)
                    if (bits & 1) where[b] += (uint32_t)m->base, nrelr++;
                where += 31;
            } else return NXRT_E_FORMAT;
        }
        LOG("[loader] %s: %llu RELR relocations\n", m->name, U(nrelr));
    }
    for (int pass = 0; pass < 2; pass++) {
        const Elf32Rel *r = nxrt_g2h(pass ? jmprel : rel);
        uint64_t n = (pass ? pltsz : relsz) / sizeof(Elf32Rel);
        for (uint64_t i = 0; i < n; i++) {
            uint32_t *where = nxrt_g2h(m->base + r[i].off);
            uint32_t type = r[i].info & 0xFF, si = r[i].info >> 8;
            switch (type) {
            case R_ARM_RELATIVE: *where = (uint32_t)m->base + *where; break;   // B + A (A in place)
            case R_ARM_ABS32:                                                  // S + A (A in place)
            case R_ARM_GLOB_DAT:                                               // S
            case R_ARM_JUMP_SLOT: {                                            // S (the word in place is the PLT's)
                const Elf32Sym *s = sym(m, si);
                uint64_t a = nxrt_elf_bind(m, symname(m, s), s->shndx != 0, s->info >> 4, s->other & 3, m->base + s->value, &st);
                uint32_t add = type == R_ARM_ABS32 ? *where : 0;
                *where = a ? (uint32_t)a + add : 0;
                nxrt_elf_bound(a, s->shndx != 0, &st);
                break;
            }
            default:
                LOG("[loader] %s: relocation type %u is not supported\n", m->name, type);
                return NXRT_E_FORMAT;
            }
        }
    }
    nxrt_elf_reloc_report(m, &st);
    return NXRT_OK;
}

// ---- symbol table access for symbols.c
uint64_t nxrt_elf32_sym(const NxrtModule *m, uint64_t i, const char **name, bool *is_func) {
    const Elf32Sym *s = sym(m, i);
    if (!s->shndx) return 0;
    *name = symname(m, s);
    *is_func = (s->info & 0xF) == 2;
    return m->base + s->value;
}
