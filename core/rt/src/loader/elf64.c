// ELF64 dynamic table and relocations (RELA, JMPREL, RELR), import binding. SPDX-License-Identifier: MIT
#include "../kernel/internal.h"

enum { DT_NULL = 0, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8, DT_INIT = 12,
       DT_FINI = 13, DT_SYMBOLIC = 16, DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27,
       DT_FINI_ARRAYSZ = 28, DT_FLAGS = 30, DT_RELRSZ = 35, DT_RELR = 36, DT_GNU_HASH = 0x6ffffef5 };
enum { R_ABS64 = 257, R_GLOB_DAT = 1025, R_JUMP_SLOT = 1026, R_RELATIVE = 1027 };

typedef struct { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; } Elf64Sym;
typedef struct { uint64_t off, info; int64_t addend; } Elf64Rela;

NxrtErr nxrt_elf64_scan(NxrtModule *m) {
    uint64_t base = m->base, gnu_hash = 0;
    for (const uint64_t *d = nxrt_g2h(m->dynamic); d[0] != DT_NULL; d += 2) {
        switch (d[0]) {
        case DT_SYMTAB: m->symtab = base + d[1]; break;
        case DT_STRTAB: m->strtab = base + d[1]; break;
        case DT_HASH: m->nsyms = ((const uint32_t *)nxrt_g2h(base + d[1]))[1]; break;
        case DT_GNU_HASH: gnu_hash = base + d[1]; break;
        case DT_INIT: m->init = base + d[1]; break;
        case DT_FINI: m->fini = base + d[1]; break;
        case DT_INIT_ARRAY: m->init_array = base + d[1]; break;
        case DT_INIT_ARRAYSZ: m->init_array_sz = d[1]; break;
        case DT_FINI_ARRAY: m->fini_array = base + d[1]; break;
        case DT_FINI_ARRAYSZ: m->fini_array_sz = d[1]; break;
        }
    }
    // Newer SDK modules carry only DT_GNU_HASH: the symbol count is the end of the last chain.
    if (!m->nsyms && gnu_hash) {
        const uint32_t *h = nxrt_g2h(gnu_hash);
        uint32_t nbuckets = h[0], symoffset = h[1], bloom_size = h[2];
        const uint32_t *buckets = (const uint32_t *)nxrt_g2h(gnu_hash + 16 + 8ull * bloom_size);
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

static Elf64Sym *sym(const NxrtModule *m, uint64_t i) { return (Elf64Sym *)nxrt_g2h(m->symtab) + i; }
static const char *symname(const NxrtModule *m, const Elf64Sym *s) { return (const char *)nxrt_g2h(m->strtab + s->name); }

// Binding order of an undefined name: a host implementation, a guest definition (the first module in lookup order),
// zero for a weak name, else a logging stub from the host.
// A defined name binds to the module's own definition; with NXRT_F_RTLD_INTERPOSE it binds as rtld binds it, through
// the global lookup, unless the module is linked symbolic or the symbol is protected or local: a game with two
// copies of the SDK needs the later copy's references to its exported state to go to the first copy.
// (Shared with elf32.c: the symbol's fields come in already decoded.)
uint64_t nxrt_elf_bind(const NxrtModule *m, const char *name, bool defined, unsigned bind, unsigned vis, uint64_t own, NxrtRelocState *st) {
    (void)m;
    const NxrtHost *h = &nxrt_k.host;
    if (defined) {
        if (!(nxrt_k.prof.flags & NXRT_F_RTLD_INTERPOSE) || st->symbolic || (bind != 1 && bind != 2) || vis == 3 || !name[0]) return own;
        uint64_t a = nxrt_symbol(name);
        if (a && a != own) { st->interposed++; return a; }
        return own;
    }
    uint64_t a = h->host_symbol ? h->host_symbol(h->ctx, name) : 0;
    if (a) return a;   // the host implementation wins over the guest SDK's
    if ((a = nxrt_symbol(name))) return a;
    if (bind == 2) return 0;  // weak undefined
    return h->stub_symbol ? h->stub_symbol(h->ctx, name) : 0;
}

// The counts behind the relocation log lines: imports bound to the host, and undefined names bound into each module.
void nxrt_elf_bound(uint64_t s, bool defined, NxrtRelocState *st) {
    if (s >= LAY.hle_base && s < LAY.hle_base + LAY.hle_size) { st->stubs++; return; }   // (host implementations and stubs)
    if (!s || defined) return;
    uint32_t nmods;
    const NxrtModule *mods = nxrt_modules(&nmods);
    for (uint32_t mi = 0; mi < nmods && mi < NXRT_MAX_MODULES; mi++)
        if (s >= mods[mi].base && s < mods[mi].base + mods[mi].bytes) { st->bound[mi]++; st->nbound++; break; }
}

void nxrt_elf_reloc_report(const NxrtModule *m, const NxrtRelocState *st) {
    uint32_t nmods;
    const NxrtModule *mods = nxrt_modules(&nmods);
    LOG("relocated %-5s (%d imports bound to the host)\n", m->name, st->stubs);
    if (st->interposed || (st->symbolic && (nxrt_k.prof.flags & NXRT_F_RTLD_INTERPOSE)))
        LOG("[loader] %s: %d own-name relocations bound to an earlier module%s\n", m->name, st->interposed, st->symbolic ? " (symbolic: none)" : "");
    if (st->nbound && nmods > 2) {
        char t[256];
        int o = 0;
        for (uint32_t mi = 0; mi < nmods && o < 200; mi++)
            if (st->bound[mi]) o += snprintf(t + o, sizeof t - (size_t)o, " %s %d", mods[mi].name, st->bound[mi]);
        LOG("[loader] %s: guest-bound import relocations by module:%s\n", m->name, t);
    }
}

NxrtErr nxrt_elf64_relocate(NxrtModule *m) {
    uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0, relr = 0, relrsz = 0;
    NxrtRelocState st;
    memset(&st, 0, sizeof st);
    for (const uint64_t *d = nxrt_g2h(m->dynamic); d[0] != DT_NULL; d += 2) {
        if (d[0] == DT_SYMBOLIC || (d[0] == DT_FLAGS && (d[1] & 2))) st.symbolic = true;
        if (d[0] == DT_RELA) rela = m->base + d[1];
        if (d[0] == DT_RELASZ) relasz = d[1];
        if (d[0] == DT_JMPREL) jmprel = m->base + d[1];
        if (d[0] == DT_PLTRELSZ) pltsz = d[1];
        if (d[0] == DT_RELR) relr = m->base + d[1];
        if (d[0] == DT_RELRSZ) relrsz = d[1];
    }
    // DT_RELR: packed relative relocations, the addend in place. An even word is an offset (relocate it, then the
    // next word); an odd word a bitmap of the 63 words after the last offset.
    if (relr) {
        const uint64_t *e = nxrt_g2h(relr), *end = e + relrsz / 8;
        uint64_t *where = NULL, nrelr = 0;
        for (; e < end; e++) {
            if (!(*e & 1)) {
                where = nxrt_g2h(m->base + *e);
                *where++ += m->base, nrelr++;
            } else if (where) {
                uint64_t bits = *e >> 1;
                for (int b = 0; bits; b++, bits >>= 1)
                    if (bits & 1) where[b] += m->base, nrelr++;
                where += 63;
            } else return NXRT_E_FORMAT;
        }
        LOG("[loader] %s: %llu RELR relocations\n", m->name, U(nrelr));
    }
    for (int pass = 0; pass < 2; pass++) {
        const Elf64Rela *r = nxrt_g2h(pass ? jmprel : rela);
        uint64_t n = (pass ? pltsz : relasz) / sizeof(Elf64Rela);
        for (uint64_t i = 0; i < n; i++) {
            uint64_t *where = nxrt_g2h(m->base + r[i].off);
            uint32_t type = (uint32_t)r[i].info, si = (uint32_t)(r[i].info >> 32);
            switch (type) {
            case R_RELATIVE: *where = m->base + (uint64_t)r[i].addend; break;
            case R_ABS64:
            case R_GLOB_DAT:
            case R_JUMP_SLOT: {
                const Elf64Sym *y = sym(m, si);
                uint64_t s = nxrt_elf_bind(m, symname(m, y), y->shndx != 0, y->info >> 4, y->other & 3, m->base + y->value, &st);
                *where = s ? s + (uint64_t)r[i].addend : 0;
                nxrt_elf_bound(s, y->shndx != 0, &st);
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
uint64_t nxrt_elf64_sym(const NxrtModule *m, uint64_t i, const char **name, bool *is_func) {
    const Elf64Sym *s = sym(m, i);
    if (!s->shndx) return 0;
    *name = symname(m, s);
    *is_func = (s->info & 0xF) == 2;
    return m->base + s->value;
}
