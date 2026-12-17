// tests/t0/t0.h: the T0 block oracle's shared parts (docs/oracle.md "T0"). SPDX-License-Identifier: MIT
// One case = a straight-line block of 1-8 AArch64 words at T0_PC, a seed and an FPCR value. The seed gives the whole
// input state (x0-x30, sp, NZCV, v0-v31, the 64 KiB window at T0_MEM) by an integer-only PRNG, so every host builds
// the same state. A vector = a case plus the state an AArch64 CPU left after running the block natively, written as
// the fields that changed. Everything here is synthetic: no game code or data.
#ifndef T0_H
#define T0_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define T0_MEM 0x7200000000ull   // the data window (identity-mapped guest memory, as cpu.h's LD/ST assume)
#define T0_MEMSZ 0x10000ull
#define T0_CODE 0x7100000000ull  // the native runner's code pages
#define T0_PC (T0_CODE + 0x800)  // every block's first instruction (adr/adrp results depend on it)
#define T0_MAXW 8

typedef struct {
    uint64_t x[31], sp, nzcv, fpcr, fpsr;
    uint64_t v[64];  // v[2i] = low half of Vi, v[2i+1] = high half
} T0St;

typedef struct {
    char name[48];
    uint64_t seed, fpcr;
    int nw;
    uint32_t w[T0_MAXW];
} T0Case;

static inline uint64_t t0_sm(uint64_t *s) {  // splitmix64
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static const uint64_t T0_XSPECIAL[] = {
    0, 1, 2, ~0ull, ~1ull, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0x8000000000000001ull, 0xFFFFFFFFull,
    0x7FFFFFFFull, 0x80000000ull, 0xFFFFFFFF80000000ull, 0x100000000ull, 63, 64, 31, 32, 0xFFFFull, 0x8000ull, 0xFFull,
};
static const uint32_t T0_F32SPECIAL[] = {
    0x00000000, 0x80000000, 0x3F800000, 0xBFC00000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7FC12345, 0xFFC00001,
    0x7F800001, 0x7FA00000, 0x00000001, 0x807FFFFF, 0x00800000, 0x7F7FFFFF, 0x4B000000, 0x3F000000, 0x4F000000,
    0xCF000001, 0x40490FDB,
};
static const uint64_t T0_F64SPECIAL[] = {
    0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0xBFF8000000000000ull, 0x7FF0000000000000ull,
    0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF8000000012345ull, 0xFFF8000000000001ull, 0x7FF0000000000001ull,
    0x7FF4000000000000ull, 1, 0x800FFFFFFFFFFFFFull, 0x0010000000000000ull, 0x7FEFFFFFFFFFFFFFull,
    0x4330000000000000ull, 0x3FE0000000000000ull, 0x43E0000000000000ull, 0xC3E0000000000001ull, 0x400921FB54442D18ull,
};
#define T0_N(a) (sizeof(a) / sizeof((a)[0]))

static inline uint64_t t0_xval(uint64_t *s) {
    uint64_t r = t0_sm(s);
    switch (r % 4) {
    case 0: return T0_XSPECIAL[(r >> 8) % T0_N(T0_XSPECIAL)];
    case 1: return (r >> 8) % 300 - ((r >> 20) & 1 ? 150 : 0);
    case 2: return (uint32_t)t0_sm(s);
    default: return t0_sm(s);
    }
}
static inline uint64_t t0_vhalf(uint64_t *s) {
    uint64_t r = t0_sm(s);
    switch (r % 4) {
    case 0: return t0_sm(s);
    case 1: return (uint64_t)T0_F32SPECIAL[(r >> 8) % T0_N(T0_F32SPECIAL)] |
                   (uint64_t)T0_F32SPECIAL[(r >> 16) % T0_N(T0_F32SPECIAL)] << 32;
    case 2: return T0_F64SPECIAL[(r >> 8) % T0_N(T0_F64SPECIAL)];
    default: {  // small integers / ordinary floats in both lane widths
        uint64_t a = (r >> 8) % 7, b = (r >> 12) % 7;
        return (uint64_t)(0x3F800000u + (uint32_t)(a << 22)) | (uint64_t)(0xC0000000u + (uint32_t)(b << 21)) << 32;
    }
    }
}

// the case's input state: x1-x4 and sp point into the middle of the window (16-aligned), x5-x6 are small
// (register offsets), the rest mixes edge values and random bits
static inline void t0_seed(T0St *st, uint64_t seed, uint64_t fpcr) {
    uint64_t s = seed;
    memset(st, 0, sizeof *st);
    for (int i = 0; i < 31; i++) st->x[i] = t0_xval(&s);
    for (int i = 1; i <= 4; i++) st->x[i] = T0_MEM + 0x8000 + ((t0_sm(&s) % 64) - 32) * 16;
    st->x[5] = t0_sm(&s) % 64;
    st->x[6] = t0_sm(&s) % 512;
    st->sp = T0_MEM + 0x8000 + ((t0_sm(&s) % 32) - 16) * 16;
    st->nzcv = (t0_sm(&s) % 16) << 28;
    st->fpcr = fpcr;
    st->fpsr = 0;
    for (int i = 0; i < 64; i++) st->v[i] = t0_vhalf(&s);
}
static inline void t0_fill(uint8_t *m, uint64_t seed) {
    uint64_t s = seed ^ 0x5EEDF00Dull;
    for (uint64_t i = 0; i < T0_MEMSZ; i += 8) {
        uint64_t v = t0_sm(&s);
        memcpy(m + i, &v, 8);
    }
}

// "<name> <seed> <fpcr> <w1>[,<w2>...]" (all hex); the rest of the line (": <result>") is returned in *rest
static inline int t0_parse_case(char *line, T0Case *c, char **rest) {
    char ws[160];
    int n = 0;
    if (sscanf(line, "%47s %lx %lx %159s %n", c->name, &c->seed, &c->fpcr, ws, &n) < 4) return 0;
    if (c->name[0] == '#') return 0;
    c->nw = 0;
    for (char *p = ws; *p && c->nw < T0_MAXW;) {
        c->w[c->nw++] = (uint32_t)strtoul(p, &p, 16);
        if (*p == ',') p++;
    }
    if (rest) {
        char *r = line + n;
        if (*r == ':') r++;
        while (*r == ' ') r++;
        *rest = r;
    }
    return c->nw > 0;
}
static inline void t0_print_case(FILE *f, const T0Case *c) {
    fprintf(f, "%s %lx %lx ", c->name, (unsigned long)c->seed, (unsigned long)c->fpcr);
    for (int i = 0; i < c->nw; i++) fprintf(f, "%s%08x", i ? "," : "", c->w[i]);
}

// the result as the fields that differ from the input: x<n>= sp= nzcv= fpcr= fpsr= v<n>=<hi>.<lo> m<off>=<8 bytes>
static inline void t0_print_delta(FILE *f, const T0St *in, const T0St *out, const uint8_t *m0, const uint8_t *m1) {
    int any = 0;
#define T0D(fmt, ...) (fprintf(f, "%s" fmt, any ? " " : "", __VA_ARGS__), any = 1)
    for (int i = 0; i < 31; i++)
        if (in->x[i] != out->x[i]) T0D("x%d=%lx", i, (unsigned long)out->x[i]);
    if (in->sp != out->sp) T0D("sp=%lx", (unsigned long)out->sp);
    if (in->nzcv != out->nzcv) T0D("nzcv=%lx", (unsigned long)out->nzcv);
    if (in->fpcr != out->fpcr) T0D("fpcr=%lx", (unsigned long)out->fpcr);
    if (in->fpsr != out->fpsr) T0D("fpsr=%lx", (unsigned long)out->fpsr);
    for (int i = 0; i < 32; i++)
        if (in->v[2 * i] != out->v[2 * i] || in->v[2 * i + 1] != out->v[2 * i + 1])
            T0D("v%d=%lx.%lx", i, (unsigned long)out->v[2 * i + 1], (unsigned long)out->v[2 * i]);
    for (uint64_t o = 0; o < T0_MEMSZ; o += 8) {
        uint64_t a, b;
        memcpy(&a, m0 + o, 8), memcpy(&b, m1 + o, 8);
        if (a != b) T0D("m%lx=%lx", (unsigned long)o, (unsigned long)b);
    }
    if (!any) fprintf(f, "-");
#undef T0D
}
// apply a delta to the input state and window: the expected result. 0 = malformed.
static inline int t0_apply_delta(const char *d, T0St *st, uint8_t *m) {
    const char *p = d;
    while (*p && *p != '\n') {
        while (*p == ' ') p++;
        if (!*p || *p == '\n') break;
        if (*p == '-') { p++; continue; }
        char key[16];
        int k = 0;
        while (*p && *p != '=' && k < 15) key[k++] = *p++;
        key[k] = 0;
        if (*p++ != '=') return 0;
        char *e;
        uint64_t v = strtoull(p, &e, 16), lo = 0;
        if (*e == '.') lo = strtoull(e + 1, &e, 16);
        p = e;
        if (key[0] == 'x') st->x[atoi(key + 1) % 31] = v;
        else if (!strcmp(key, "sp")) st->sp = v;
        else if (!strcmp(key, "nzcv")) st->nzcv = v;
        else if (!strcmp(key, "fpcr")) st->fpcr = v;
        else if (!strcmp(key, "fpsr")) st->fpsr = v;
        else if (key[0] == 'v') { int i = atoi(key + 1) % 32; st->v[2 * i + 1] = v, st->v[2 * i] = lo; }
        else if (key[0] == 'm') { uint64_t o = strtoull(key + 1, 0, 16); if (o + 8 > T0_MEMSZ) return 0; memcpy(m + o, &v, 8); }
        else return 0;
    }
    return 1;
}
#endif
