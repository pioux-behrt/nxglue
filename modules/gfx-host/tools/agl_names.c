// tools/agl_names: what the AGL shader archives of a player's own romfs give (src/nvn/agl_archive.c), for checking the
// named-pass resolver against a run. Reads <romfs>/ShaderData (and any *.szs / *.sharcb below <romfs>); prints to
// stdout only. Its output is derived from the game: keep it in the player's local folders, never commit it.
//   agl_names table <romfs>                       archive, program, stage, combination, code hash, fragment hash, macros
//   agl_names seen <romfs> <shader_seen.txt>...   runtime code hashes (vs= / fs= / cs= of each line) found in the archives,
//                                                 per archive and stage; compute records counted apart
//   agl_names order <romfs>                       macro digit order test (first listed macro major vs minor)
//   agl_names stats <romfs>                       counts only (no names): archives parsed / refused (with the reason),
//                                                 programs, records per stage, control kinds, reflection entries per table
// SPDX-License-Identifier: MIT
#include "../src/nvn/nxglue_envbool.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "agl_archive.h"

typedef struct { uint64_t h; uint32_t arc, stage; } Code;
static Code *codes;
static size_t ncodes, capcodes;
static char arcs[256][64];
static int narcs;
static int mode;   // 0 table, 1 seen, 2 order, 3 stats
static long st_bad[8], st_progs, st_stage[4], st_tabrec[AGL_NREFL], st_ent[AGL_NREFL], st_noname, st_nocode,
    st_raw_compute, st_nohdr_gfx;
static long sph_mismatch, nrec, ncompute;

// ---- order test: per program, per stage, which macros change that stage's code when only they change
typedef struct { AglProgram pg; const AglProgram *prog; uint64_t *code; uint32_t stages, combos; } Prog;   // (pg: a copy)
static Prog cur;
static long ord_progs, ord_fwd_better, ord_rev_better, ord_tie, ord_sym, dep_fwd_total, dep_rev_total;
static int deps(const Prog *p, uint32_t st, bool first_major, uint64_t *prod) {
    int k = 0;
    *prod = 1;
    for (uint32_t i = 0; i < p->prog->nmacros; i++) {
        uint32_t nv = 0;
        agl_macro(p->prog, i, NULL, &nv);
        bool dep = false;
        // the stride of macro i in the combination number under this order
        uint64_t stride = 1;
        for (uint32_t j = 0; j < p->prog->nmacros; j++) {
            uint32_t nj = 0;
            agl_macro(p->prog, j, NULL, &nj);
            if (first_major ? j > i : j < i) stride *= nj;
        }
        for (uint32_t c = 0; c < p->combos && !dep; c++) {
            uint32_t digit = agl_combo_digit(p->prog, c, i, first_major);
            if (digit + 1 >= nv) continue;
            uint32_t c2 = c + (uint32_t)stride;
            if (p->code[(size_t)c * p->stages + st] != p->code[(size_t)c2 * p->stages + st]) dep = true;
        }
        if (dep) k++, *prod *= nv;
    }
    return k;
}
static void order_flush(void) {
    if (!cur.prog || cur.prog->nmacros < 2) goto done;
    bool sym = true;   // a radix list that reads the same both ways cannot tell the orders apart
    for (uint32_t i = 0; i < cur.prog->nmacros; i++) {
        uint32_t a = 0, b = 0;
        agl_macro(cur.prog, i, NULL, &a), agl_macro(cur.prog, cur.prog->nmacros - 1 - i, NULL, &b);
        sym &= a == b;
    }
    if (sym) { ord_sym++; goto done; }
    for (uint32_t st = 0; st < cur.stages; st++) {
        uint64_t pf, pr;
        int f = deps(&cur, st, true, &pf), r = deps(&cur, st, false, &pr);
        dep_fwd_total += f, dep_rev_total += r;
        ord_progs++;
        if (pf < pr) ord_fwd_better++;
        else if (pr < pf) ord_rev_better++;
        else ord_tie++;
        if (nxglue_env_bool(getenv("AGL_ORDER_VERBOSE"), 0))
            printf("order %s st%u macros %u: first-major %d deps (prod %llu), last-major %d deps (prod %llu)\n", cur.prog->name, st,
                   cur.prog->nmacros, f, (unsigned long long)pf, r, (unsigned long long)pr);
    }
done:
    free(cur.code);
    memset(&cur, 0, sizeof cur);
}

static void on_var(const AglVariation *v, void *ctx) {
    int arc = *(int *)ctx;
    nrec++;
    if (v->stage == 3) ncompute++;
    int want = v->stage == 0 ? 1 : v->stage == 1 ? 5 : v->stage == 2 ? 4 : -1;
    if (v->nvn_header && want >= 0 && (int)v->sph_type != want) sph_mismatch++;
    if (mode == 0) {
        char m[512];
        agl_combo_text(v->prog, v->combo, m, sizeof m);
        printf("%s\t%s\t%u\t%u\t%016llx\t%016llx\t%s\n", v->archive, v->prog->name, v->stage, v->combo, (unsigned long long)v->code_hash,
               (unsigned long long)(v->sph_type == 5 ? v->skip_hash : 0), m);
    } else if (mode == 1 && v->code_hash) {
        if (ncodes == capcodes) codes = realloc(codes, (capcodes = capcodes ? capcodes * 2 : 65536) * sizeof *codes);
        codes[ncodes++] = (Code){v->code_hash, (uint32_t)arc, v->stage};
    } else if (mode == 3) {
        if (v->index == v->prog->first) st_progs++;
        st_stage[v->stage & 3]++;
        if (!v->code_hash) st_nocode++;
        if (v->stage == 3 && !v->nvn_header) st_raw_compute++;
        if (v->stage != 3 && !v->nvn_header) st_nohdr_gfx++;
        for (int t = 0; t < AGL_NREFL; t++) {
            if (v->nrefl[t]) st_tabrec[t]++;
            st_ent[t] += v->nrefl[t];
            for (uint32_t i = 0; i < v->nrefl[t]; i++) {
                AglSymbol sy;
                if (agl_refl(v, t, i, &sy) && !sy.name) st_noname++;
            }
        }
    } else if (mode == 2) {
        if (!cur.prog || cur.pg.name != v->prog->name) {
            order_flush();
            cur.pg = *v->prog, cur.prog = &cur.pg, cur.stages = v->prog->count / v->prog->combos, cur.combos = v->prog->combos;
            cur.code = calloc(v->prog->count, sizeof *cur.code);
        }
        cur.code[v->index - v->prog->first] = v->code ? (uint64_t)(uintptr_t)v->code : 0;
    }
}
static void one_bahs(const uint8_t *d, size_t n) {
    if (narcs >= 256) return;
    snprintf(arcs[narcs], sizeof arcs[0], "%s", n > 0x150 ? (const char *)d + 0x150 : "?");
    int arc = narcs++;
    long before = nrec;
    int rc = agl_bahs_each(d, n, on_var, &arc);
    if (rc < 0) fprintf(stderr, "%s: skipped: %s\n", arcs[arc], agl_error(rc)), st_bad[-rc & 7]++, nrec = before;
    if (mode == 2) order_flush();
}
static void sarc_file(const char *name, const uint8_t *data, size_t size, void *ctx) {
    (void)ctx;
    size_t l = strlen(name);
    if (l > 7 && !strcmp(name + l - 7, ".sharcb")) one_bahs(data, size);
}
static void one_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 0 ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) == (size_t)n) {
        size_t un = agl_yaz0_size(d, (size_t)n);
        if (un) {
            uint8_t *u = malloc(un);
            if (u && agl_yaz0_decode(d, (size_t)n, u, un)) agl_sarc_each(u, un, sarc_file, NULL);
            else fprintf(stderr, "%s: Yaz0 failed\n", path);
            free(u);
        } else if (!memcmp(d, "SARC", 4)) agl_sarc_each(d, (size_t)n, sarc_file, NULL);
        else if (!memcmp(d, "BAHS", 4)) one_bahs(d, (size_t)n);
    }
    free(d);
    fclose(f);
}
static int namecmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void walk(const char *dir, int depth) {
    DIR *dd = depth < 8 ? opendir(dir) : NULL;
    if (!dd) return;
    char **names = NULL;
    size_t nn = 0;
    for (struct dirent *e; (e = readdir(dd));)
        if (e->d_name[0] != '.') names = realloc(names, (nn + 1) * sizeof *names), names[nn++] = strdup(e->d_name);
    closedir(dd);
    qsort(names, nn, sizeof *names, namecmp);
    for (size_t i = 0; i < nn; i++) {
        char p[2048];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        struct stat sb;
        size_t l = strlen(names[i]);
        if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) walk(p, depth + 1);
        else if ((l > 4 && !strcmp(names[i] + l - 4, ".szs")) || (l > 7 && !strcmp(names[i] + l - 7, ".sharcb"))) one_file(p);
        free(names[i]);
    }
    free(names);
}
static int codecmp(const void *a, const void *b) {
    uint64_t x = ((const Code *)a)->h, y = ((const Code *)b)->h;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: agl_names table|seen|order|stats <romfs> [shader_seen.txt ...]\n"); return 2; }
    mode = !strcmp(argv[1], "table") ? 0 : !strcmp(argv[1], "seen") ? 1 : !strcmp(argv[1], "order") ? 2 : !strcmp(argv[1], "stats") ? 3 : -1;
    if (mode < 0) return 2;
    walk(argv[2], 0);
    fprintf(stderr, "%d archives, %ld variation records (%ld compute), %ld stage / program-header mismatches\n", narcs, nrec, ncompute,
            sph_mismatch);
    if (mode == 2) {
        printf("order test: %ld program stages with an asymmetric macro radix list (%ld programs symmetric, skipped)\n"
               "  first listed macro major gives fewer dependent macro values: %ld; last listed major: %ld; equal: %ld\n"
               "  dependent macros in total: first-major %ld, last-major %ld\n",
               ord_progs, ord_sym, ord_fwd_better, ord_rev_better, ord_tie, dep_fwd_total, dep_rev_total);
        return 0;
    }
    if (mode == 3) {
        long bad = 0;
        for (int i = 1; i < 8; i++) bad += st_bad[i];
        printf("archives %d (parsed %ld, refused %ld)\n", narcs, narcs - bad, bad);
        for (int i = 1; i < 8; i++)
            if (st_bad[i]) printf("  refused %ld: %s\n", st_bad[i], agl_error(-i));
        printf("programs %ld, variation records %ld (vertex %ld, fragment %ld, geometry %ld, compute %ld)\n", st_progs, nrec,
               st_stage[0], st_stage[1], st_stage[2], st_stage[3]);
        printf("records without a usable code hash %ld; graphics records without the NVN code header %ld; raw compute %ld\n",
               st_nocode, st_nohdr_gfx, st_raw_compute);
        static const char *const tn[AGL_NREFL] = {"uniform blocks", "storage buffers", "attributes", "uniforms", "samplers", "images"};
        for (int t = 0; t < AGL_NREFL; t++) printf("  %-16s records %7ld entries %8ld\n", tn[t], st_tabrec[t], st_ent[t]);
        printf("reflection names outside the pool %ld\n", st_noname);
        return 0;
    }
    if (mode != 1) return 0;
    qsort(codes, ncodes, sizeof *codes, codecmp);
    // distinct runtime hashes over all lists
    size_t cap = 1 << 16, nh = 0;
    uint64_t *hs = malloc(cap * sizeof *hs);
    char *kinds = malloc(cap);
    for (int a = 3; a < argc; a++) {
        FILE *f = fopen(argv[a], "r");
        if (!f) { fprintf(stderr, "%s: cannot read\n", argv[a]); continue; }
        char line[4096];
        while (fgets(line, sizeof line, f)) {
            const char *keys[3] = {" vs=", " fs=", " cs="};
            for (int k = 0; k < 3; k++) {
                const char *p = strstr(line, keys[k]);
                if (!p) continue;
                uint64_t h = strtoull(p + 4, NULL, 16);
                if (!h) continue;
                if (nh == cap) hs = realloc(hs, (cap *= 2) * sizeof *hs), kinds = realloc(kinds, cap);
                hs[nh] = h, kinds[nh++] = k == 2 ? 'c' : k ? 'f' : 'v';
            }
        }
        fclose(f);
    }
    // dedupe
    size_t nd = 0;
    for (size_t i = 0; i < nh; i++) {
        bool dup = false;
        for (size_t j = 0; j < nd && !dup; j++) dup = hs[j] == hs[i];
        if (!dup) hs[nd] = hs[i], kinds[nd++] = kinds[i];
    }
    long found = 0, per[256][4] = {{0}}, kfound[3] = {0}, ktot[3] = {0};
    for (size_t i = 0; i < nd; i++) {
        int ki = kinds[i] == 'v' ? 0 : kinds[i] == 'f' ? 1 : 2;
        ktot[ki]++;
        Code key = {hs[i], 0, 0};
        Code *c = bsearch(&key, codes, ncodes, sizeof *codes, codecmp);
        if (!c) continue;
        while (c > codes && c[-1].h == hs[i]) c--;
        found++, kfound[ki]++;
        for (; c < codes + ncodes && c->h == hs[i]; c++) per[c->arc][c->stage & 3]++;
    }
    printf("runtime distinct code hashes %zu (vs %ld, fs %ld, compute %ld); in the AGL archives %ld (vs %ld, fs %ld, compute %ld)\n", nd,
           ktot[0], ktot[1], ktot[2], found, kfound[0], kfound[1], kfound[2]);
    for (int a = 0; a < narcs; a++)
        if (per[a][0] + per[a][1] + per[a][2] + per[a][3])
            printf("  %-28s vs %ld fs %ld gs %ld cs %ld (record hits)\n", arcs[a], per[a][0], per[a][1], per[a][2], per[a][3]);
    return 0;
}
