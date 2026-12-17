// tests/fndiff/fndiff.h: typed inputs, state capture and the must-enter record of the per-function differential
// harness (research diffharness-20261201). SPDX-License-Identifier: MIT
//
// Included two ways:
//  - by tests/difftest/harness.c built with -DDT_FNDIFF (the lifted arm, and the native arm with -DDT_NATIVE): the
//    functions named in the resolved spec ($FD_SPEC) get typed arguments instead of the random state, and one "F" line
//    each instead of the field dump;
//  - by tests/fndiff/fd_row.c (-DFD_ROW: the library-row arm; no guest code, no Cpu).
// Both build the same sandbox from the same seed: the heap [FD_BUF, FD_HEAP_END) is filled from the case's PRNG, then
// the argument buffers are carved out of it, so every arm sees byte-identical memory and argument registers.
//
// Resolved spec line (made at test time by fndiff.sh from specs/<family>.spec and the user's dump; never committed):
//   <name> <addr hex> <ret> <args,comma,separated> <must addrs comma | ->
// ret: void i32 u32 u64 ptr bool f32 f64.  Argument kinds (registers in order; f32/f64 take v0.., the rest x0..):
//   out:N  buf:N  strz:N  u8s:N  u16s:N  u8q  ppu8q  cap:K:S  len:K  size:K  i32  u64  bool  f32  f64  bfh  rlt
//   jdec jout jlen jal jwork jwsz (one image.jpegdec Decode call, see fd_jdec)
//   thr ics icv mtx cvt srm lev bar toh tspan ecm opkt:N (the os and codec families, fd_osk.h)
// (K = 0-based index of an earlier argument; S = unit size in bytes). See the design note for each generator.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sb_jpegw.h"   // (tools/sdkbind: the image.jpegdec stream writer, shared with the mode-F generator)

#define FD_BUF 0x7200000000ull
#define FD_HEAP_END (FD_BUF + 0x20000ull)
#define FD_HEAP_LO (FD_BUF + 0x1000ull)
#define FD_MAXFN 64
#define FD_MAXARG 8
#define FD_MAXMUST 4

typedef struct { char kind[8]; uint64_t p, alloc, len; int unit, ref, n; } FdArg;
typedef struct {
    char name[256], ret[8], args[256];
    uint64_t addr, must[FD_MAXMUST];
    int nmust;
    unsigned long cases, hit[FD_MAXMUST];
} FdFn;
typedef struct { uint64_t x[8]; __uint128_t v[8]; int nx, nv; } FdRegs;

static FdFn fd_fns[FD_MAXFN];
static int fd_nfn;
static uint64_t fd_rng, fd_bump;
static uint8_t fd_pre[FD_HEAP_END - FD_BUF];   // the heap as the case started (changed-byte count)
static unsigned fd_enter;                        // must-enter bits seen in this case
static FdFn *fd_cur;

static uint64_t fd_rnd(void) {   // splitmix64 (integer only: x86 and aarch64 builds agree)
    uint64_t z = (fd_rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static uint64_t fd_mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull + 0x9e37; }
static uint64_t fd_fnv(const void *p, uint64_t n) {
    const uint8_t *b = p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t fd_pick(const uint64_t *v, unsigned n) { return v[fd_rnd() % n]; }

static int fd_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return -1; }
    char line[1024];
    while (fgets(line, sizeof line, f) && fd_nfn < FD_MAXFN) {
        if (line[0] == '#' || line[0] == '\n') continue;
        FdFn *x = &fd_fns[fd_nfn];
        char must[256];
        if (sscanf(line, "%255s %llx %7s %255s %255s", x->name, (unsigned long long *)&x->addr, x->ret, x->args, must) != 5) {
            fprintf(stderr, "fndiff: bad spec line: %s", line);
            fclose(f);
            return -1;
        }
        if (strcmp(must, "-"))
            for (char *t = strtok(must, ","); t && x->nmust < FD_MAXMUST; t = strtok(0, ",")) x->must[x->nmust++] = strtoull(t, 0, 16);
        fd_nfn++;
    }
    fclose(f);
    return fd_nfn;
}
static FdFn *fd_find_addr(uint64_t a) {
    for (int i = 0; i < fd_nfn; i++) if (fd_fns[i].addr == a) return &fd_fns[i];
    return 0;
}

// ---- generators
static uint64_t fd_alloc(uint64_t n) {   // bump, with a gap and (half the time) a 1-15 byte misalignment
    uint64_t jit = fd_rnd() & 1 ? fd_rnd() % 16 : 0;
    uint64_t p = ((fd_bump + 63) & ~15ull) + 16 * (fd_rnd() % 4) + jit;
    if (p + n + 64 > FD_HEAP_END) p = FD_HEAP_LO;   // (wraps: never outside the sandbox)
    fd_bump = p + n;
    return p;
}
// One UTF-8 piece at o (returns its length). bad = allow invalid pieces.
static int fd_u8piece(uint8_t *o, int bad) {
    uint32_t k = fd_rnd() % (bad ? 16 : 6), cp;
    switch (k) {
    case 0: case 1: o[0] = (uint8_t)(0x20 + fd_rnd() % 0x5f); return 1;
    case 2: cp = 0x80 + fd_rnd() % 0x780; o[0] = 0xC0 | cp >> 6, o[1] = 0x80 | (cp & 0x3F); return 2;
    case 3: do cp = 0x800 + fd_rnd() % 0xF800; while (cp >= 0xD800 && cp < 0xE000);
        o[0] = 0xE0 | cp >> 12, o[1] = 0x80 | (cp >> 6 & 0x3F), o[2] = 0x80 | (cp & 0x3F); return 3;
    case 4: cp = 0x10000 + fd_rnd() % 0x100000;
        o[0] = 0xF0 | cp >> 18, o[1] = 0x80 | (cp >> 12 & 0x3F), o[2] = 0x80 | (cp >> 6 & 0x3F), o[3] = 0x80 | (cp & 0x3F); return 4;
    case 5: { static const uint32_t e[] = {0x7F, 0x80, 0x7FF, 0x800, 0xFFFF, 0x10000, 0x10FFFF, 0xD7FF, 0xE000, 0xFFFD};
        cp = e[fd_rnd() % 10];
        if (cp < 0x80) { o[0] = (uint8_t)cp; return 1; }
        if (cp < 0x800) { o[0] = 0xC0 | cp >> 6, o[1] = 0x80 | (cp & 0x3F); return 2; }
        if (cp < 0x10000) { o[0] = 0xE0 | cp >> 12, o[1] = 0x80 | (cp >> 6 & 0x3F), o[2] = 0x80 | (cp & 0x3F); return 3; }
        o[0] = 0xF0 | cp >> 18, o[1] = 0x80 | (cp >> 12 & 0x3F), o[2] = 0x80 | (cp >> 6 & 0x3F), o[3] = 0x80 | (cp & 0x3F); return 4; }
    case 6: o[0] = 0; return 1;                                                          // NUL
    case 7: o[0] = 0xC0 | (fd_rnd() & 1), o[1] = 0x80 | (fd_rnd() & 0x3F); return 2;    // overlong C0/C1
    case 8: o[0] = 0xE0, o[1] = 0x80 | (fd_rnd() % 0x20), o[2] = 0x80 | (fd_rnd() & 0x3F); return 3;   // overlong E0
    case 9: o[0] = 0xED, o[1] = 0xA0 | (fd_rnd() % 0x20), o[2] = 0x80 | (fd_rnd() & 0x3F); return 3;   // surrogate
    case 10: o[0] = 0xF4, o[1] = 0x90 | (fd_rnd() % 0x30), o[2] = 0x80, o[3] = 0x80; return 4;          // > 10FFFF
    case 11: o[0] = 0xF0, o[1] = 0x80 | (fd_rnd() % 0x10), o[2] = 0x80, o[3] = 0x80; return 4;          // overlong F0
    case 12: o[0] = (uint8_t)(0xF5 + fd_rnd() % 11); return 1;                                         // F5-FF
    case 13: o[0] = (uint8_t)(0x80 + fd_rnd() % 0x40); return 1;                                       // lone continuation
    case 14: o[0] = (uint8_t)(0xC2 + fd_rnd() % 0x32), o[1] = (uint8_t)(0x20 + fd_rnd() % 0x5f); return 2;   // cut short
    default: o[0] = 0xE1, o[1] = 0x80, o[2] = 0; return 3;                                             // cut by a NUL
    }
}
static uint64_t fd_edge_i(void) {
    static const uint64_t e[] = {0, 1, 2, 3, 0xffffffffull, 0x7fffffffull, 0x80000000ull, 0xfffffffeull, 0xff, 0x100, 0xffff, 0x10000, 16, 31, 32, 63, 64};
    return fd_rnd() % 3 ? fd_pick(e, sizeof e / 8) : fd_rnd();
}
static __uint128_t fd_f32(void) {
    static const uint64_t e[] = {0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0x7fa00000u, 1, 0x807fffffu, 0x00800000u,
                                 0x3f800000u, 0xbf800000u, 0x3fc90fdbu, 0x40490fdbu, 0x40c90fdbu, 0x4b800000u, 0xcb800000u, 0x7f7fffffu};
    uint64_t k = fd_rnd() % 4;
    uint32_t f = k == 0 ? (uint32_t)fd_pick(e, sizeof e / 8)
               : k == 1 ? (uint32_t)(0x30000000u + fd_rnd() % 0x20000000u) | (uint32_t)(fd_rnd() & 1) << 31   // ~1e-9 .. ~1e10
               : k == 2 ? (uint32_t)(0x3c000000u + fd_rnd() % 0x06000000u) | (uint32_t)(fd_rnd() & 1) << 31   // ~0.008 .. ~1000
               : (uint32_t)fd_rnd();
    return f;
}
static __uint128_t fd_f64(void) {
    static const uint64_t e[] = {0, 0x8000000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000000ull,
                                 0x7ff4000000000000ull, 1, 0x0010000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull,
                                 0x400921fb54442d18ull, 0x7fefffffffffffffull};
    uint64_t k = fd_rnd() % 4;
    return k == 0 ? fd_pick(e, sizeof e / 8)
         : k == 1 ? (0x3e00000000000000ull + fd_rnd() % 0x0400000000000000ull) | (fd_rnd() & 1) << 63
         : k == 2 ? (0x3f80000000000000ull + fd_rnd() % 0x00c0000000000000ull) | (fd_rnd() & 1) << 63
         : fd_rnd();
}

// image.jpegdec (specs/image.jpegdec.spec: args=jdec,jout,jlen,jal,jwork,jwsz): one nn::image::JpegDecoder::Decode
// call. jdec writes a stream of our own (tools/sdkbind/sb_jpegw.h, up to 48 x 48 in 12 KiB), the call's choices
// (sbj_call: damage, denominator, format, alignment, size one off, out_size, a libjpeg pool of 4 KiB to 48 KiB), the
// decoder object (state 2), the output (its span, sometimes misaligned) and the work buffer; the work buffer is
// scratch: the SDK keeps libjpeg's private state there, the row keeps it on the host, so fd_heap leaves it out.
static uint64_t fd_scr_lo, fd_scr_hi;
static struct { uint64_t self, out, work; SbjCall k; } fd_j;
static uint64_t fd_jdec(void) {
    uint32_t W, H;
    uint64_t data = fd_alloc(0x3000);
    size_t n = sbj_write((uint8_t *)data, 0x3000, fd_rnd(), 48, 48, &W, &H);
    sbj_call(fd_rnd(), (uint8_t *)data, &n, W, H, 0xC000, &fd_j.k);
    fd_j.self = fd_alloc(0x40);
    sbj_obj((uint8_t *)fd_j.self, fd_j.k.data ? data : 0, n, fd_j.k.denom, fd_j.k.fmt, fd_j.k.w, fd_j.k.h);
    fd_j.out = fd_alloc(fd_j.k.span + fd_j.k.mis) + fd_j.k.mis;
    fd_j.work = fd_alloc(fd_j.k.strip + fd_j.k.pool);
    fd_scr_lo = fd_j.work, fd_scr_hi = fd_j.work + fd_j.k.strip + fd_j.k.pool;
    return fd_j.self;
}

#include "fd_osk.h"   // (the os family: guest thread, sync objects, model kernel; codec opkt)

// Builds the sandbox and the argument registers of one case. 0 = ok, -1 = a spec error (stderr).
static int fd_gen(FdFn *x, uint64_t seed, uint64_t cs, FdRegs *r) {
    fd_rng = fd_mix(fd_mix(seed, fd_fnv(x->name, strlen(x->name))), cs);
    uint8_t *h = (uint8_t *)FD_BUF;
    for (uint64_t i = 0; i < FD_HEAP_END - FD_BUF; i += 8) { uint64_t v = fd_rnd() % 5 ? fd_rnd() : 0; memcpy(h + i, &v, 8); }
    fd_bump = FD_HEAP_LO + (fd_rnd() % 64) * 16;
    memset(&fd_k, 0, sizeof fd_k);
    fd_k.rng = fd_mix(fd_rng, 0x6b65726eull);   // (the model kernel's stream: fd_osk.h)
    memset(r, 0, sizeof *r);
    fd_scr_lo = fd_scr_hi = 0, fd_j.self = 0;
    FdArg a[FD_MAXARG];
    int na = 0;
    char spec[256];
    snprintf(spec, sizeof spec, "%s", x->args);
    int bad = fd_rnd() % 5 < 3;   // 60% of cases may hold invalid pieces
    for (char *t = strtok(spec, ","); t; t = strtok(0, ",")) {
        if (na == FD_MAXARG) { fprintf(stderr, "fndiff: %s: too many args\n", x->name); return -1; }
        FdArg *g = &a[na];
        memset(g, 0, sizeof *g);
        int n1 = 0, n2 = 0;
        char k[8] = {0};
        sscanf(t, "%7[a-z0-9]:%d:%d", k, &n1, &n2);
        snprintf(g->kind, sizeof g->kind, "%s", k);
        uint64_t val = 0;
        int fp = 0, noreg = 0;
        if (!strcmp(k, "out") || !strcmp(k, "buf")) {
            g->alloc = (uint64_t)n1, g->p = val = fd_alloc(g->alloc), g->unit = 1, g->len = g->alloc;
        } else if (!strcmp(k, "strz")) {
            g->alloc = (uint64_t)n1, g->p = val = fd_alloc(g->alloc), g->unit = 1;
            g->len = fd_rnd() % 4 ? fd_rnd() % g->alloc : g->alloc - 1;
            for (uint64_t i = 0; i < g->len; i++) ((uint8_t *)val)[i] = (uint8_t)(0x20 + fd_rnd() % 0x5f);
            ((uint8_t *)val)[g->len] = 0;
        } else if (!strcmp(k, "u8s")) {
            g->alloc = (uint64_t)n1, g->p = val = fd_alloc(g->alloc + 4), g->unit = 1;
            uint64_t want = fd_rnd() % 8 ? 1 + fd_rnd() % g->alloc : fd_rnd() % 4, o = 0;
            uint8_t pc[4];
            while (o < want) {
                int l = fd_u8piece(pc, bad && fd_rnd() % 6 == 0);
                if (o + (uint64_t)l > g->alloc) break;
                memcpy((uint8_t *)val + o, pc, (size_t)l), o += (uint64_t)l;
            }
            g->len = o;
        } else if (!strcmp(k, "u16s")) {
            g->alloc = (uint64_t)n1, g->p = val = fd_alloc(2 * g->alloc + 4), g->unit = 2;
            uint64_t want = fd_rnd() % 8 ? 1 + fd_rnd() % g->alloc : fd_rnd() % 3, o = 0;
            uint16_t *u = (uint16_t *)val;
            while (o < want) {
                uint32_t q = fd_rnd() % (bad && fd_rnd() % 6 == 0 ? 7 : 4);
                if (q == 0) u[o++] = (uint16_t)(fd_rnd() % 0x80);
                else if (q == 1) u[o++] = (uint16_t)(0x80 + fd_rnd() % 0x780);
                else if (q == 2) { uint16_t v; do v = (uint16_t)(0x800 + fd_rnd() % 0xF800); while (v >= 0xD800 && v < 0xE000); u[o++] = v; }
                else if (q == 3) { if (o + 2 > g->alloc) break; u[o++] = (uint16_t)(0xD800 + fd_rnd() % 0x400); u[o++] = (uint16_t)(0xDC00 + fd_rnd() % 0x400); }
                else if (q == 4) u[o++] = (uint16_t)(0xD800 + fd_rnd() % 0x400);   // lone high
                else if (q == 5) u[o++] = (uint16_t)(0xDC00 + fd_rnd() % 0x400);   // lone low
                else { u[o++] = (uint16_t)(0xD800 + fd_rnd() % 0x400); if (o < g->alloc) u[o++] = (uint16_t)(fd_rnd() % 0xD800); }
            }
            g->len = o;
        } else if (!strcmp(k, "u8q") || !strcmp(k, "ppu8q")) {
            uint64_t q = fd_alloc(8);
            int l = fd_u8piece((uint8_t *)q, bad);
            g->len = (uint64_t)l, g->alloc = 8, g->unit = 1;
            if (k[0] == 'p') { uint64_t cell = fd_alloc(8); memcpy((void *)cell, &q, 8); val = cell; }
            else val = q;
            g->p = val;
        } else if (!strcmp(k, "cap") || !strcmp(k, "len") || !strcmp(k, "size")) {
            if (n1 < 0 || n1 >= na) { fprintf(stderr, "fndiff: %s: %s refers to arg %d\n", x->name, t, n1); return -1; }
            FdArg *o = &a[n1];
            uint64_t full = k[0] == 'c' ? o->alloc / (uint64_t)(n2 > 0 ? n2 : 1) : k[0] == 'l' ? o->len : o->alloc;
            uint64_t q = fd_rnd() % 100;
            if (k[0] == 's') {   // a byte count: SIMD block edges
                static const uint64_t e[] = {0, 1, 2, 3, 4, 7, 8, 15, 16, 17, 31, 32, 33, 47, 48, 63, 64, 65, 127, 128, 129, 255, 256};
                val = q < 60 ? fd_pick(e, sizeof e / 8) : fd_rnd() % (full + 1);
                if (val > full) val = full;
            } else if (k[0] == 'l') {
                val = q < 55 ? full : q < 63 ? 0 : q < 75 ? (full ? full - 1 : 0) : full ? 1 + fd_rnd() % full : 0;
            } else {
                val = q < 40 ? full : q < 48 ? 0 : q < 56 ? 1 : q < 71 ? full / 2 : q < 81 ? (full ? full - 1 : 0)
                    : q < 95 ? fd_rnd() % (full + 1) : 0xffffffffull;   // (-1 as an int: "very large")
            }
        } else if (!strcmp(k, "i32") || !strcmp(k, "u32")) {
            val = fd_edge_i() & 0xffffffffull;
        } else if (!strcmp(k, "u64")) {
            val = fd_edge_i();
        } else if (!strcmp(k, "bool")) {
            val = fd_rnd() % 4 == 0 ? fd_rnd() & 0xff : fd_rnd() & 1;
        } else if (!strcmp(k, "f32") || !strcmp(k, "f64")) {
            fp = 1;
            if (r->nv == 8) return -1;
            r->v[r->nv++] = k[1] == '3' ? fd_f32() : fd_f64();
        } else if (!strcmp(k, "bfh")) {   // a binary file header: flags u16 +0x14, first block u16 +0x16, reloc table u32 +0x18
            val = g->p = fd_alloc(0x40), g->alloc = 0x40;
            uint16_t fb = (uint16_t)(fd_rnd() % 3 == 0 ? 0 : fd_rnd() % 2 ? 0x20 : fd_rnd());
            uint32_t rt = (uint32_t)(fd_rnd() % 3 == 0 ? 0 : fd_rnd() % 2 ? 0x40 : fd_rnd() % 0x1000);
            memcpy((uint8_t *)val + 0x16, &fb, 2), memcpy((uint8_t *)val + 0x18, &rt, 4);
        } else if (!strcmp(k, "rlt")) {   // a resource file of 0x3000 bytes with a relocation table at file + T
            uint64_t file = fd_alloc(0x3000), T = 0x2000 + 8 * (fd_rnd() % 0x100), self = file + T;
            uint32_t pos = (uint32_t)T;
            int32_t nsec = (int32_t)(fd_rnd() % 4), nent = 1 + (int32_t)(fd_rnd() % 6);
            memcpy((uint8_t *)self + 4, &pos, 4), memcpy((uint8_t *)self + 8, &nsec, 4);
            uint64_t ents = self + 0x10 + (uint64_t)nsec * 0x18;
            for (int s = 0; s < nsec; s++) {
                uint8_t *sec = (uint8_t *)self + 0x10 + s * 0x18;
                uint64_t ptr = fd_rnd() % 2 ? 0 : FD_BUF + fd_rnd() % 0x10000;
                uint32_t spos = (uint32_t)(fd_rnd() % 0x800), size = (uint32_t)(fd_rnd() % 0x800);
                int32_t first = (int32_t)(fd_rnd() % (uint64_t)nent), count = (int32_t)(fd_rnd() % (uint64_t)(nent - first + 1));
                if (fd_rnd() % 16 == 0) count = -1;
                memcpy(sec, &ptr, 8), memcpy(sec + 8, &spos, 4), memcpy(sec + 12, &size, 4), memcpy(sec + 16, &first, 4), memcpy(sec + 20, &count, 4);
            }
            for (int e = 0; e < nent; e++) {
                uint8_t *en = (uint8_t *)ents + e * 8;
                uint32_t epos = (uint32_t)(8 * (fd_rnd() % 0x300));
                uint16_t structs = (uint16_t)(fd_rnd() % 4);
                en[6] = (uint8_t)(fd_rnd() % 4), en[7] = (uint8_t)(fd_rnd() % 3);
                memcpy(en, &epos, 4), memcpy(en + 4, &structs, 2);
            }
            val = g->p = self, g->alloc = 0x3000;
        } else if (!strcmp(k, "jdec")) {   // image.jpegdec: the whole Decode call (fd_jdec); the next kinds hand out its parts
            val = g->p = fd_jdec(), g->alloc = 0x40;
        } else if (!strcmp(k, "jout") || !strcmp(k, "jlen") || !strcmp(k, "jal") || !strcmp(k, "jwork") || !strcmp(k, "jwsz")) {
            if (!fd_j.self) { fprintf(stderr, "fndiff: %s: %s before jdec\n", x->name, k); return -1; }
            val = k[1] == 'o' ? fd_j.out : k[1] == 'l' ? fd_j.k.olen : k[1] == 'a' ? (uint32_t)fd_j.k.align
                : k[2] == 'o' ? fd_j.work : fd_j.k.strip + fd_j.k.pool;
        } else if (fd_osk_gen(k, n1, &val, &noreg)) {
        } else {
            fprintf(stderr, "fndiff: %s: unknown argument kind '%s'\n", x->name, k);
            return -1;
        }
        if (!fp && !noreg) {
            if (r->nx == 8) return -1;
            r->x[r->nx++] = val;
        }
        na++;
    }
    memcpy(fd_pre, (void *)FD_BUF, sizeof fd_pre);
    fd_enter = 0;
    fd_cur = x;
    x->cases++;
    return 0;
}

// The compared result: the return value as the ABI defines it (w0 for i32: the upper half of x0 is not part of it).
static void fd_ret(const FdFn *x, uint64_t x0, __uint128_t v0, char *out, size_t n) {
    if (!strcmp(x->ret, "void")) snprintf(out, n, "-");
    else if (!strcmp(x->ret, "i32") || !strcmp(x->ret, "u32")) snprintf(out, n, "%llx", (unsigned long long)(x0 & 0xffffffffull));
    else if (!strcmp(x->ret, "bool")) snprintf(out, n, "%llx", (unsigned long long)(x0 & 0xff));
    else if (!strcmp(x->ret, "f32")) snprintf(out, n, "%08llx", (unsigned long long)((uint64_t)v0 & 0xffffffffull));
    else if (!strcmp(x->ret, "f64")) snprintf(out, n, "%016llx", (unsigned long long)(uint64_t)v0);
    else snprintf(out, n, "%llx", (unsigned long long)x0);
}
// heap=<hash> chg=<changed bytes>@<first changed offset>: every byte of the sandbox heap is compared (not only the
// ranges one side wrote), so a write anywhere in it shows. The one exception: a generator's scratch range
// [fd_scr_lo, fd_scr_hi) (jwork: memory the function may use as it likes) counts as its bytes at the case start, and so
// does the guest thread's TLS block [FD_TLS, FD_TLS + 0x200) in the os family (fd_k.on): the SDK's abort path writes its
// thread-local diag words at TLS + 0x100 before svcBreak; the row keeps thread state on the host (run 1: 428 abrt cases).
static void fd_heap(char *out, size_t n) {
    const uint8_t *h = (const uint8_t *)FD_BUF;
    uint64_t c = 0, first = ~0ull, hash = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < sizeof fd_pre; i++) {
        uint8_t b = (FD_BUF + i >= fd_scr_lo && FD_BUF + i < fd_scr_hi) || (fd_k.on && FD_BUF + i >= FD_TLS && FD_BUF + i < FD_TLS + 0x200)
            ? fd_pre[i] : h[i];
        hash = (hash ^ b) * 0x100000001b3ull;
        if (b != fd_pre[i]) { c++; if (first == ~0ull) first = i; }
    }
    snprintf(out, n, "heap=%016llx chg=%llu@%llx", (unsigned long long)hash, (unsigned long long)c,
             (unsigned long long)(first == ~0ull ? 0 : first));
}
