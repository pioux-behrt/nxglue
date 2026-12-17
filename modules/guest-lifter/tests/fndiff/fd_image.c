// tests/fndiff/fd_image.c: the dump side of the per-function differential harness (research diffharness-20261201).
// Reads one module of the user's own dump (tools/sdkbind nso_read.c) and
//   fd_image <nso> image <out.bin>              writes the flat image (text, rodata, data, bss) and prints "text <size>"
//   fd_image <nso> resolve <spec> <out.tsv>     resolves the spec's names to this module's export addresses (fndiff.h
//                                               line format); a name the module does not export becomes a "S" line
//   fd_image <nso> grep <substring>             lists matching exports (name, address, size)
//   fd_image <nso> spans <spec> <out>           the spec's "keep span=<prefix>" lines: "<lo> <hi> <prefix> <n>" = the
//                                               address span of the n exports starting with that prefix (fndiff.sh keeps
//                                               every lifted function inside it: code reached only through pointers)
//   fd_image <nso> buildid                      prints the module's build id (hex, as sdkbind and the row tables write it)
// The image is relocated as the loader would for this module alone: RELATIVE, and GLOB_DAT / JUMP_SLOT / ABS64 whose
// symbol this module defines (a PLT self-import then reaches its definition, as in the game); other imports stay 0.
// Everything it writes holds addresses of the user's dump: work-folder files, never committed.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkbind.h"

#define BASE 0x7000000000ull   // = tests/difftest DT_BASE

static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// the module's own relocations (DT_RELA + DT_JMPREL), applied in place; a summary on stderr
static void relocate(SbModule *m) {
    uint32_t mod0 = rd32(m->image + 4);
    uint64_t dyn = mod0 + (int64_t)(int32_t)rd32(m->image + mod0 + 4), rela = 0, relasz = 0, jmprel = 0, jmpsz = 0, symtab = 0;
    for (uint64_t d = dyn; d + 16 <= m->size; d += 16) {
        uint64_t t = rd64(m->image + d), v = rd64(m->image + d + 8);
        if (!t) break;
        if (t == 7) rela = v; else if (t == 8) relasz = v; else if (t == 23) jmprel = v; else if (t == 2) jmpsz = v; else if (t == 6) symtab = v;
    }
    uint64_t n = 0, imp = 0, other = 0;
    struct { uint64_t off, sz; } tab[2] = {{rela, relasz}, {jmprel, jmpsz}};
    for (int k = 0; k < 2; k++)
        for (uint64_t r = tab[k].off; tab[k].off && r + 24 <= tab[k].off + tab[k].sz && r + 24 <= m->size; r += 24) {
            uint64_t off = rd64(m->image + r), info = rd64(m->image + r + 8), add = rd64(m->image + r + 16);
            uint32_t type = (uint32_t)info, sym = (uint32_t)(info >> 32);
            if (off + 8 > m->size) { other++; continue; }
            if (type == 1027) { wr64(m->image + off, BASE + add); n++; continue; }   // R_AARCH64_RELATIVE
            if (type != 1025 && type != 1026 && type != 257) { other++; continue; }  // GLOB_DAT, JUMP_SLOT, ABS64
            if (!symtab || symtab + 24ull * sym + 24 > m->size) { other++; continue; }
            const uint8_t *s = m->image + symtab + 24ull * sym;
            if (!(s[6] | s[7] << 8)) { imp++; continue; }   // undefined here: an import from another module stays 0
            wr64(m->image + off, BASE + rd64(s + 8) + add);
            n++;
        }
    fprintf(stderr, "fd_image: %llu relocation(s) applied, %llu import(s) left, %llu other\n", (unsigned long long)n,
            (unsigned long long)imp, (unsigned long long)other);
}

static const SbSym *find(const SbModule *m, const char *name) {
    for (uint64_t i = 0; i < m->nsyms; i++) if (!strcmp(m->syms[i].name, name)) return &m->syms[i];
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3 || (argc < 4 && strcmp(argv[2], "buildid"))) {
        fprintf(stderr, "usage: fd_image <nso> image <out> | resolve <spec> <out> | spans <spec> <out> | grep <s> | buildid\n");
        return 2;
    }
    SbModule m;
    char why[256];
    if (sb_nso_read(argv[1], "main", BASE, &m, why, sizeof why)) { fprintf(stderr, "fd_image: %s\n", why); return 3; }
    if (!strcmp(argv[2], "buildid")) { printf("%s\n", m.build_id); return 0; }
    if (!strcmp(argv[2], "image")) {
        relocate(&m);
        FILE *o = fopen(argv[3], "wb");
        if (!o || fwrite(m.image, 1, m.size, o) != m.size) { perror(argv[3]); return 5; }
        fclose(o);
        printf("text %llu\n", (unsigned long long)m.text_hi);
        return 0;
    }
    if (!strcmp(argv[2], "grep")) {
        for (uint64_t i = 0; i < m.nsyms; i++)
            if (strstr(m.syms[i].name, argv[3]))
                printf("%s %llx %llu\n", m.syms[i].name, (unsigned long long)(BASE + m.syms[i].value), (unsigned long long)m.syms[i].size);
        return 0;
    }
    if (!strcmp(argv[2], "spans") && argc == 5) {
        FILE *f = fopen(argv[3], "r"), *o = fopen(argv[4], "w");
        if (!f || !o) { perror("fd_image spans"); return 5; }
        char line[1024], pre[256];
        int bad = 0;
        while (fgets(line, sizeof line, f)) {
            if (strncmp(line, "keep ", 5)) continue;
            if (sscanf(line, "keep span=%255s", pre) != 1) { fprintf(stderr, "fd_image: bad line: %s", line); bad = 1; continue; }
            uint64_t lo = ~0ull, hi = 0, n = 0;
            for (uint64_t i = 0; i < m.nsyms; i++)
                if (!strncmp(m.syms[i].name, pre, strlen(pre))) {
                    n++;
                    if (m.syms[i].value < lo) lo = m.syms[i].value;
                    if (m.syms[i].value + m.syms[i].size > hi) hi = m.syms[i].value + m.syms[i].size;
                }
            if (!n) { fprintf(stderr, "fd_image: keep span=%s matches no export\n", pre); bad = 1; continue; }
            fprintf(o, "%llx %llx %s %llu\n", (unsigned long long)(BASE + lo), (unsigned long long)(BASE + hi), pre, (unsigned long long)n);
        }
        fclose(f), fclose(o);
        return bad ? 3 : 0;
    }
    if (!strcmp(argv[2], "resolve") && argc == 5) {
        FILE *f = fopen(argv[3], "r"), *o = fopen(argv[4], "w");
        if (!f || !o) { perror("fd_image resolve"); return 5; }
        char line[1024];
        int bad = 0;
        while (fgets(line, sizeof line, f)) {
            char name[256], ret[16], args[256], must[512] = "";
            if (line[0] != 'f' || strncmp(line, "fn ", 3)) continue;
            if (sscanf(line, "fn %255s ret=%15s args=%255s must=%511s", name, ret, args, must) < 3) { fprintf(stderr, "fd_image: bad line: %s", line); bad = 1; continue; }
            const SbSym *s = find(&m, name);
            if (!s) { printf("S %s 0 not-exported\n", name); continue; }
            char mres[512] = "-";
            if (must[0]) {
                mres[0] = 0;
                for (char *t = strtok(must, ","); t; t = strtok(0, ",")) {
                    const SbSym *q = !strcmp(t, "self") ? s : find(&m, t);
                    if (!q) { printf("S %s %llx must-enter-unresolved:%s\n", name, (unsigned long long)(BASE + s->value), t); mres[0] = 0; s = 0; break; }
                    snprintf(mres + strlen(mres), sizeof mres - strlen(mres), "%s%llx", mres[0] ? "," : "", (unsigned long long)(BASE + q->value));
                }
                if (!s) continue;
            }
            fprintf(o, "%s %llx %s %s %s\n", name, (unsigned long long)(BASE + s->value), ret, args, mres);
        }
        fclose(f), fclose(o);
        return bad ? 3 : 0;
    }
    fprintf(stderr, "fd_image: unknown command %s\n", argv[2]);
    return 2;
}
