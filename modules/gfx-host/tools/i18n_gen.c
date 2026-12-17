// tools/i18n_gen: the UI string tables (UI i18n M1 step 5, plan 1.1). Reads strings/<lang>.tsv files (key, text, flags, budget;
// format in strings/en.tsv's header) and writes the C tables src/nvn/i18n.c looks texts up in: per language a sorted array of
// (FNV-1a hash of the key, key, text) over one string blob. Built by the host compiler like tools/bin2c; no generated file is
// kept in git. The same run is the tables' lint (make i18n-check runs it with -c): it fails on
//   - a file without a "#! lang=<code>" header, or two headers in one file (two modules' files of one language merge;
//     a key both give must have the same text);
//   - a key twice in one file;
//   - a key in another language that English (en.tsv) does not have;
//   - a translation whose printf slots (%1$s, %2$d, %1$.1f ...) are not exactly the English key's (number and type);
//   - a malformed line (no text column), or a slot that is not positional.
// English is the source: its text column is "=" (the key itself); other languages give the text, or "=" to keep the English.
// A language's missing keys fall back to English at run time (lookup order lang, en, the key itself). -c also prints per
// language its counts (keys, reviewed, short forms) and, as warnings only, the translations longer than their length budget:
// the budget column (characters), else for a text whose English is at most 26 characters (a label or value) 26 or the
// English length + 50%, whichever is more (help texts: none). The menu's overflow ladder (step 8) still draws a longer text.
//   i18n_gen [-c] [-o out.c] file.tsv ...
// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *key, *text; uint32_t hash; int line, file, budget; char flags[8]; } Ent;
static const char *files[256];   // (the input paths, for the messages)
static int nfiles;
typedef struct { char code[16], path[512]; Ent *e; int n, cap; } Lang;
static Lang langs[64];
static int nlangs, errors;

static void err(const char *path, int line, const char *msg, const char *what) {
    fprintf(stderr, "i18n_gen: %s:%d: %s%s%s\n", path, line, msg, what ? ": " : "", what ? what : "");
    errors++;
}
static uint32_t fnv1a(const char *s) {   // (the same hash as src/nvn/i18n.c)
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
// the TSV escapes: \n \t \\ \" and a leading \# (a key cannot start with '#', the comment mark)
static char *unescape(const char *s) {
    char *o = malloc(strlen(s) + 1), *d = o;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            *d++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
        } else *d++ = *s;
    }
    *d = 0;
    return o;
}
// the printf slots of a text: a sorted list of "<n><type>" (type s, d or f; precision ignored). -1: a slot that is not positional
static int slots(const char *s, char out[][8], int max) {
    int n = 0;
    for (const char *p = s; (p = strchr(p, '%'));) {
        p++;
        if (*p == '%') { p++; continue; }
        char *e;
        long k = strtol(p, &e, 10);
        if (e == p || *e != '$' || k < 1 || k > 9) {
            // ("25% of display", "1%lo": a literal % that is not a conversion; a conversion has a letter right after its flags)
            const char *q = p;
            while (*q == '-' || *q == '.' || (*q >= '0' && *q <= '9')) q++;
            if (q > p || *q == 's' || *q == 'd' || *q == 'f' || *q == 'u' || *q == 'i') return -1;
            continue;
        }
        p = e + 1;
        if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
        if (*p != 's' && *p != 'd' && *p != 'f') return -1;
        if (n < max) snprintf(out[n++], 8, "%ld%c", k, *p);
        p++;
    }
    for (int i = 0; i < n; i++)   // (sorted: the order of the slots in the text may change)
        for (int j = i + 1; j < n; j++)
            if (strcmp(out[j], out[i]) < 0) { char t[8]; memcpy(t, out[i], 8), memcpy(out[i], out[j], 8), memcpy(out[j], t, 8); }
    return n;
}
static int same_slots(const char *a, const char *b) {
    char sa[16][8], sb[16][8];
    int na = slots(a, sa, 16), nb = slots(b, sb, 16);
    if (na < 0 || nb < 0 || na != nb) return 0;
    for (int i = 0; i < na; i++)
        if (strcmp(sa[i], sb[i])) return 0;
    return 1;
}

static void read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { err(path, 0, "cannot read", NULL); return; }
    int fi = nfiles < 256 ? nfiles++ : 255;
    files[fi] = path;
    Lang *L = NULL;
    char buf[16384];
    int ln = 0;
    while (fgets(buf, sizeof buf, f)) {
        ln++;
        size_t l = strlen(buf);
        while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0;
        if (!strncmp(buf, "#! ", 3)) {
            const char *c = strstr(buf, "lang=");
            if (!c || L) { err(path, ln, "bad or second header", buf); continue; }
            char code[16];
            if (sscanf(c + 5, "%15[a-zA-Z_-]", code) != 1) { err(path, ln, "bad lang code", buf); continue; }
            for (int i = 0; i < nlangs; i++)   // (a second module's file of a language: merged, see main)
                if (!strcmp(langs[i].code, code)) L = &langs[i];
            if (!L && nlangs >= 64) { err(path, ln, "too many languages", NULL); break; }
            if (!L) L = &langs[nlangs++], snprintf(L->code, sizeof L->code, "%s", code), snprintf(L->path, sizeof L->path, "%s", path);
            continue;
        }
        if (buf[0] == '#' || !buf[0]) continue;
        if (!L) { err(path, ln, "no \"#! lang=\" header before the first line", NULL); break; }
        char *t1 = strchr(buf, '\t');
        if (!t1) { err(path, ln, "no text column", buf); continue; }
        *t1++ = 0;
        char *t2 = strchr(t1, '\t'), *flags = "";
        int budget = 0;
        if (t2) {
            *t2++ = 0, flags = t2;
            char *t3 = strchr(t2, '\t');
            if (t3) *t3++ = 0, budget = atoi(t3);
        }
        if (L->n == L->cap) L->cap = L->cap ? 2 * L->cap : 256, L->e = realloc(L->e, (size_t)L->cap * sizeof(Ent));
        Ent *e = &L->e[L->n++];
        e->key = unescape(buf);
        if (strchr(flags, 's')) {   // (a short form: kept under "short|<key>", looked up by gfxhost__tr_short; its text is its own)
            if (!strcmp(t1, "=")) err(path, ln, "a short form (flag s) needs its own text", buf);
            size_t kl = strlen(e->key) + 7;
            char *k2 = malloc(kl);
            snprintf(k2, kl, "short|%s", e->key);
            free(e->key), e->key = k2;
        }
        e->text = strcmp(t1, "=") ? unescape(t1) : strdup(e->key);
        e->hash = fnv1a(e->key), e->line = ln, e->file = fi;
        e->budget = budget;
        snprintf(e->flags, sizeof e->flags, "%s", flags);
    }
    fclose(f);
}

static int ent_cmp(const void *a, const void *b) {
    const Ent *x = a, *y = b;
    return x->hash != y->hash ? (x->hash < y->hash ? -1 : 1) : strcmp(x->key, y->key);
}
static const Ent *find(const Lang *L, const char *key) {
    Ent k = {.key = (char *)key, .hash = fnv1a(key)};
    return bsearch(&k, L->e, (size_t)L->n, sizeof(Ent), ent_cmp);
}
static int cps(const char *s) {   // the codepoints of a UTF-8 text (continuation bytes not counted)
    int n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}
static void blob_str(FILE *o, const char *s) {   // one C string literal piece, with its NUL
    fputc('"', o);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(o, "\\%c", *p);
        else if (*p == '?' ) fputs("\\?", o);   // (no trigraphs)
        else if (*p < 32 || *p >= 127) fprintf(o, "\\%03o", *p);
        else fputc(*p, o);
    }
    fputs("\\0\"\n", o);
}

int main(int argc, char **argv) {
    const char *out = NULL;
    int check = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-c")) check = 1;
        else read_file(argv[i]);
    }
    Lang *en = NULL;
    for (int i = 0; i < nlangs; i++) {
        Lang *L = &langs[i];
        qsort(L->e, (size_t)L->n, sizeof(Ent), ent_cmp);
        int w = 0;   // (a key twice: an error, unless two modules' files give it the same text: kept once)
        for (int k = 0; k < L->n; k++) {
            if (w && L->e[k].hash == L->e[w - 1].hash && !strcmp(L->e[k].key, L->e[w - 1].key)) {
                if (L->e[k].file == L->e[w - 1].file || strcmp(L->e[k].text, L->e[w - 1].text)) err(files[L->e[k].file], L->e[k].line, "duplicate key", L->e[k].key);
                continue;
            }
            L->e[w++] = L->e[k];
        }
        L->n = w;
        if (!strcmp(L->code, "en")) en = L;
    }
    if (!en && nlangs) { fprintf(stderr, "i18n_gen: no en.tsv among the inputs\n"); errors++; }
    for (int i = 0; en && i < nlangs; i++) {
        Lang *L = &langs[i];
        int have = 0, rev = 0, shorts = 0, over = 0;
        for (int k = 0; k < L->n; k++) {
            const Ent *e = &L->e[k];
            char sl[16][8];
            if (slots(e->key, sl, 16) < 0) err(files[e->file], e->line, "a printf slot that is not positional (%1$s, %2$d)", e->key);
            const Ent *ee = find(en, strncmp(e->key, "short|", 6) ? e->key : e->key + 6);
            if (!ee) err(files[e->file], e->line, "a key English does not have", e->key);
            if (!same_slots(e->key, e->text)) err(files[e->file], e->line, "the text's slots differ from the key's", e->text);
            int sh = !strncmp(e->key, "short|", 6);
            if (sh) { shorts++; continue; }
            have++, rev += strchr(e->flags, 'r') != NULL;
            if (!check || L == en || !ee) continue;
            int el = cps(ee->text), b = e->budget;   // (the length budget, see the top: a warning only)
            if (!b && el <= 26) b = el + el / 2 > 26 ? el + el / 2 : 26;
            if (b && cps(e->text) > b && over++ < 8)
                fprintf(stderr, "i18n: warning: %s:%d: %d characters, budget %d: %s\n", files[e->file], e->line, cps(e->text), b, e->text);
        }
        int nen = 0;
        for (int k = 0; k < en->n; k++) nen += strncmp(en->e[k].key, "short|", 6) != 0;
        if (check && L != en)
            fprintf(stderr, "i18n: %s %d/%d keys, %d reviewed (%d%%), %d short forms, %d over budget\n", L->code, have, nen, rev,
                    have ? 100 * rev / have : 0, shorts, over);
    }
    if (errors) { fprintf(stderr, "i18n_gen: %d error(s)\n", errors); return 1; }
    if (!out) return 0;
    FILE *o = fopen(out, "w");
    if (!o) { fprintf(stderr, "i18n_gen: cannot write %s\n", out); return 1; }
    fprintf(o, "// Generated by tools/i18n_gen from strings/*.tsv (UI i18n M1): do not edit, not kept in git.\n#include \"i18n.h\"\n\n");
    // the blob: per language its keys and texts; English is the identity and needs no table unless a text differs
    uint32_t off = 0;
    fprintf(o, "static const char blob[] =\n");
    int nt = 0;
    for (int i = 0; i < nlangs; i++) {
        Lang *L = &langs[i];
        int diff = 0;
        for (int k = 0; k < L->n; k++) diff += strcmp(L->e[k].key, L->e[k].text) != 0;
        if (!diff) { L->n = -L->n - 1; continue; }   // (marked: no table)
        nt++;
        for (int k = 0; k < L->n; k++) {
            Ent *e = &L->e[k];
            blob_str(o, e->key), e->line = (int)off, off += (uint32_t)strlen(e->key) + 1;   // (line: now the key's offset)
            blob_str(o, e->text), off += (uint32_t)strlen(e->text) + 1;
        }
    }
    fprintf(o, "\"\";\n\n");
    for (int i = 0; i < nlangs; i++) {
        Lang *L = &langs[i];
        if (L->n < 0) continue;
        fprintf(o, "static const GfxhostI18nEnt ents_%d[] = {\n", i);
        for (int k = 0; k < L->n; k++)
            fprintf(o, "    {0x%08xu, %uu, %uu},\n", L->e[k].hash, (unsigned)L->e[k].line, (unsigned)(L->e[k].line + (int)strlen(L->e[k].key) + 1));
        fprintf(o, "};\n");
    }
    fprintf(o, "const GfxhostI18nLang gfxhost__i18n_tables[] = {\n");
    for (int i = 0; i < nlangs; i++)
        if (langs[i].n >= 0) fprintf(o, "    {\"%s\", ents_%d, %d},\n", langs[i].code, i, langs[i].n);
    fprintf(o, "    {0, 0, 0}};\nconst int gfxhost__i18n_ntables = %d;\nconst char *const gfxhost__i18n_blob = blob;\n", nt);
    if (fclose(o)) return 1;
    return 0;
}
