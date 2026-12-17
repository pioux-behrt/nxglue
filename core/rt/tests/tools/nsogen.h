// Test tool: writes a synthetic NSO0 module from a C description (symbols, relocations, hash style, LZ4). The
// tests load only files made here: no game file is in the repository.
// Image: text 0-0x1000 (MOD0 pointer at +4), rodata 0x1000-0x3000 (MOD0, dynsym, dynstr, hash, rela, jmprel, relr),
// data 0x3000-0x4000 (dynamic table at 0x3000, 8-byte slots from 0x3200), bss 0x1000.
// bits32: an ELF32 (AArch32) module instead: 16-byte symbols, REL (the addend in place: a GRel's addend is written
// into its slot), 8-byte dynamic entries, 32-bit RELR words, 4-byte GNU bloom words; slots keep the 8-byte stride and
// hold 32-bit values.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { G_LOCAL = 0, G_GLOBAL = 1, G_WEAK = 2 };
enum { G_ABS64 = 257, G_GLOB_DAT = 1025, G_JUMP_SLOT = 1026, G_RELATIVE = 1027 };
enum { G32_ABS32 = 2, G32_GLOB_DAT = 21, G32_JUMP_SLOT = 22, G32_RELATIVE = 23 };
typedef struct { const char *name; uint32_t value; uint8_t bind, func, defined, vis; } GSym;   // symbol index = position + 1
typedef struct { uint32_t type; int slot, sym; int64_t addend; bool plt; } GRel;
typedef struct GMod {
    GSym sym[24]; int nsym;          // gnu: undefined symbols first
    GRel rel[24]; int nrel;
    int relr[16]; int nrelr;         // slots relocated through DT_RELR (their addend is slot_init)
    uint64_t slot_init[64];
    bool gnu, lz4, symbolic, bad_lz4, no_mod0, bits32;
    uint8_t id[8];
} GMod;
#define GEN_SLOT(i) (0x3200u + 8u * (unsigned)(i))

static size_t gen_ext(uint8_t *out, size_t o, size_t v) {   // LZ4 length extension bytes for v >= 15
    if (v < 15) return o;
    for (v -= 15; v >= 255; v -= 255) out[o++] = 255;
    out[o++] = (uint8_t)v;
    return o;
}
// A small LZ4 block encoder: runs of one byte become matches at offset 1, the rest literals.
static size_t gen_lz4(const uint8_t *in, size_t n, uint8_t *out) {
    size_t o = 0, lit = 0, i = 0;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && in[i + run] == in[i]) run++;
        size_t mlen = run - 1;
        if (i + run + 5 > n) mlen = n > i + 6 ? n - 5 - (i + 1) : 0;   // the block ends in literals
        if (mlen >= 8 && mlen < run) {
            size_t L = i + 1 - lit;
            out[o++] = (uint8_t)((L < 15 ? L : 15) << 4 | (mlen - 4 < 15 ? mlen - 4 : 15));
            o = gen_ext(out, o, L);
            memcpy(out + o, in + lit, L); o += L;
            out[o++] = 1; out[o++] = 0;
            o = gen_ext(out, o, mlen - 4);
            i += 1 + mlen;
            lit = i;
        } else i += run;
    }
    size_t L = n - lit;
    out[o++] = (uint8_t)((L < 15 ? L : 15) << 4);
    o = gen_ext(out, o, L);
    memcpy(out + o, in + lit, L);
    return o + L;
}

static void gen_w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void gen_w64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static bool gen_write(const GMod *g, const char *path) {
    static uint8_t img[0x4000], file[0x10000], comp[0x8000];
    memset(img, 0, sizeof img);
    for (unsigned i = 0x40; i < 0x1000; i++) img[i] = (uint8_t)(i * 7 + (i >> 8));   // "code"
    gen_w32(img + 4, 0x1000);
    if (!g->no_mod0) { memcpy(img + 0x1000, "MOD0", 4); gen_w32(img + 0x1004, 0x2000); }
    // dynsym + dynstr
    uint8_t *symtab = img + 0x1100, *str = img + 0x1500;
    uint32_t so = 1;
    int first_def = g->nsym + 1;
    for (int i = 0; i < g->nsym; i++) {
        const GSym *s = &g->sym[i];
        if (g->bits32) {   // name, value, size, info, other, shndx
            uint8_t *e = symtab + 16 * (i + 1);
            gen_w32(e, so); gen_w32(e + 4, s->value); gen_w32(e + 8, 0);
            e[12] = (uint8_t)(s->bind << 4 | (s->func ? 2 : 1));
            e[13] = s->vis;
            e[14] = s->defined ? 1 : 0; e[15] = 0;
        } else {
        uint8_t *e = symtab + 24 * (i + 1);
        gen_w32(e, so);
        e[4] = (uint8_t)(s->bind << 4 | (s->func ? 2 : 1));
        e[5] = s->vis;
        e[6] = s->defined ? 1 : 0; e[7] = 0;
        gen_w64(e + 8, s->value);
        }
        size_t n = strlen(s->name) + 1;
        memcpy(str + so, s->name, n);
        so += (uint32_t)n;
        if (s->defined && first_def > i + 1) first_def = i + 1;
    }
    // hash: SysV (nbucket, nchain = symbol count) or GNU (one bucket; the chain's last entry has bit 0 set)
    uint8_t *hash = img + 0x1900;
    if (!g->gnu) { gen_w32(hash, 1); gen_w32(hash + 4, (uint32_t)g->nsym + 1); }
    else {
        gen_w32(hash, 1); gen_w32(hash + 4, (uint32_t)first_def); gen_w32(hash + 8, 1); gen_w32(hash + 12, 0);
        unsigned bw = g->bits32 ? 4 : 8;                                  // bloom word size (ELF class)
        gen_w64(hash + 16, 0);                                            // bloom
        int ndef = g->nsym + 1 - first_def;
        gen_w32(hash + 16 + bw, ndef ? (uint32_t)first_def : 0);          // bucket
        for (int i = 0; i < ndef; i++) gen_w32(hash + 20 + bw + 4 * i, (uint32_t)(0x1000 + 2 * i) | (i == ndef - 1));
    }
    // relocations
    uint8_t *rela = img + 0x1A00, *jmp = img + 0x1D00, *relr = img + 0x1F00;
    uint32_t nrela = 0, njmp = 0;
    for (int i = 0; i < g->nrel; i++) {
        const GRel *r = &g->rel[i];
        if (g->bits32) {   // REL: offset, sym << 8 | type; the addend goes into the slot
            uint8_t *e = r->plt ? jmp + 8 * njmp++ : rela + 8 * nrela++;
            gen_w32(e, GEN_SLOT(r->slot));
            gen_w32(e + 4, (uint32_t)r->sym << 8 | r->type);
            continue;
        }
        uint8_t *e = r->plt ? jmp + 24 * njmp++ : rela + 24 * nrela++;
        gen_w64(e, GEN_SLOT(r->slot));
        gen_w64(e + 8, (uint64_t)r->sym << 32 | r->type);
        gen_w64(e + 16, (uint64_t)r->addend);
    }
    // RELR: one address word, then one bitmap word for the following slots (slots must be within 63 of the first)
    uint32_t relrsz = 0;
    if (g->nrelr && g->bits32) {   // (slots are 2 words apart: bit k = word relr[0] * 2 + k)
        uint32_t bits = 1;
        for (int i = 1; i < g->nrelr; i++) bits |= 1u << (2 * (g->relr[i] - g->relr[0]));
        gen_w32(relr, GEN_SLOT(g->relr[0]));
        gen_w32(relr + 4, bits);
        relrsz = g->nrelr > 1 ? 8 : 4;
    } else if (g->nrelr) {
        uint64_t bits = 1;
        for (int i = 1; i < g->nrelr; i++) bits |= 1ull << (g->relr[i] - g->relr[0]);
        gen_w64(relr, GEN_SLOT(g->relr[0]));
        gen_w64(relr + 8, bits);   // bit 0 marks a bitmap; bit k: slot relr[0] + k
        relrsz = g->nrelr > 1 ? 16 : 8;
    }
    for (int i = 0; i < 64; i++) gen_w64(img + GEN_SLOT(i), g->slot_init[i]);
    if (g->bits32)
        for (int i = 0; i < g->nrel; i++) if (g->rel[i].addend) gen_w32(img + GEN_SLOT(g->rel[i].slot), (uint32_t)g->rel[i].addend);
    // dynamic
    uint8_t *d = img + 0x3000;
    unsigned dw = g->bits32 ? 4 : 8, rsz = g->bits32 ? 8 : 24;
#define DYN(tag, val) (dw == 4 ? (gen_w32(d, (uint32_t)(tag)), gen_w32(d + 4, (uint32_t)(val))) : (gen_w64(d, (uint64_t)(tag)), gen_w64(d + 8, (uint64_t)(val))), d += 2 * dw)
    DYN(6, 0x1100); DYN(5, 0x1500);
    if (g->gnu) DYN(0x6ffffef5, 0x1900); else DYN(4, 0x1900);
    if (nrela && g->bits32) { DYN(17, 0x1A00); DYN(18, rsz * nrela); }
    else if (nrela) { DYN(7, 0x1A00); DYN(8, rsz * nrela); }
    if (njmp) { DYN(23, 0x1D00); DYN(2, rsz * njmp); }
    if (relrsz) { DYN(36, 0x1F00); DYN(35, relrsz); }
    if (g->symbolic) DYN(30, 2);
    DYN(25, 0x3100); DYN(27, 16);
    DYN(0, 0);
#undef DYN
    // the file
    memset(file, 0, 0x100);
    memcpy(file, "NSO0", 4);
    gen_w32(file + 0xC, g->lz4 ? 7 : 0);
    const uint32_t moff[3] = {0, 0x1000, 0x3000}, msz[3] = {0x1000, 0x2000, 0x1000};
    size_t fo = 0x100;
    for (int i = 0; i < 3; i++) {
        size_t n = msz[i];
        const uint8_t *src = img + moff[i];
        if (g->lz4) { n = gen_lz4(src, msz[i], comp); src = comp; if (g->bad_lz4 && i == 1) n /= 2; }
        gen_w32(file + 0x10 + 0x10 * i, (uint32_t)fo);
        gen_w32(file + 0x14 + 0x10 * i, moff[i]);
        gen_w32(file + 0x18 + 0x10 * i, msz[i]);
        gen_w32(file + 0x60 + 4 * i, (uint32_t)n);
        memcpy(file + fo, src, n);
        fo += n;
    }
    gen_w32(file + 0x3C, 0x1000);
    memcpy(file + 0x40, g->id, 8);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(file, 1, fo, f) == fo;
    return fclose(f) == 0 && ok;
}
