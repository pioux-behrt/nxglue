// tools/vspos_census.c: which vertex shaders of a shader dump have a position slice the library can run a second
// time with last frame's constant buffers (the generated motion vectors of research/mv-hook-design-20261121.md, 3.1).
// No GPU, no game data in the tree. Reads every *.nvsh under <dir> (the shader_extract corpus or an
// NXGLUE_DEBUG_TRACE=dump_shaders folder), translates each vertex stage to GLSL (structured control flow), parses main() and
// walks back from the four gl_Position components (flow-sensitive over if / else and loops; a switch(pc) fallback
// program is walked without kills). The slice's statements are then classed by what they read:
//   cb      constant-buffer words at fixed offsets and vertex attributes: computable from cb history
//   cbdyn   also an indexed constant-buffer read (bone palettes, instance arrays in a cb): computable, the whole
//           indexed range needs history (src= says what the index comes from: attr, iid, cb, vid, other)
//   nocb    no constant buffer at all (full-screen passes, pre-transformed 2D): zero motion, camera independent
//   gmem    a storage-buffer (global memory) read: needs the storage range's history (not in the first version)
//   tex     a texture read: not computable by the slice
//   fail    the translator refused the stage, or the GLSL did not parse
// usage: vspos_census [-v] [-g <hash>] <dir>   -v: one TSV row per vertex stage; -g: that stage's GLSL, slice
// lines marked '*'. The last lines (# ...) are the totals. Hashes: the corpus hash (FNV-1a over the code and
// constants, xor the stage) and rt = the runtime's stats label hash (0x200 code bytes after the 0x30 prefix).
// SPDX-License-Identifier: MIT
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "shader.h"

static uint64_t hmix(uint64_t h, const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}

// ---- tokens
enum { T_ID, T_NUM, T_P };
typedef struct { int k; int s, n; } Tok;  // kind, offset into the source, length
static const char *src;
static Tok *tk; static int ntk, captk;
static bool teq(int i, const char *s) { return i < ntk && tk[i].n == (int)strlen(s) && !memcmp(src + tk[i].s, s, (size_t)tk[i].n); }
static void tpush(int k, int s, int n) {
    if (ntk == captk) { captk = captk ? 2 * captk : 4096; tk = realloc(tk, sizeof *tk * (size_t)captk); }
    tk[ntk++] = (Tok){k, s, n};
}
static bool isid0(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool isdig(char c) { return c >= '0' && c <= '9'; }
static void tokenize(const char *b, const char *e) {
    static const char *P2[] = {"==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "+=", "-=", "*=", "/=", "|=", "&=", "^=", "++", "--"};
    ntk = 0;
    for (const char *p = b; p < e;) {
        char c = *p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { p++; continue; }
        if (c == '/' && p[1] == '*') { const char *q = strstr(p + 2, "*/"); p = q ? q + 2 : e; continue; }
        if (c == '/' && p[1] == '/') { while (p < e && *p != '\n') p++; continue; }
        if (isid0(c)) { const char *q = p; while (q < e && (isid0(*q) || isdig(*q))) q++; tpush(T_ID, (int)(p - src), (int)(q - p)); p = q; continue; }
        if (isdig(c) || (c == '.' && isdig(p[1]))) {
            const char *q = p; bool hex = c == '0' && (p[1] == 'x' || p[1] == 'X');
            while (q < e && (isid0(*q) || isdig(*q) || *q == '.' || (!hex && (*q == '+' || *q == '-') && (q[-1] == 'e' || q[-1] == 'E')))) q++;
            tpush(T_NUM, (int)(p - src), (int)(q - p)); p = q; continue;
        }
        int n = 1;
        for (size_t j = 0; j < sizeof P2 / sizeof *P2; j++) if (p[0] == P2[j][0] && p[1] == P2[j][1]) { n = 2; break; }
        tpush(T_P, (int)(p - src), n); p += n;
    }
}

// ---- variables (interned names) and sets
static char **vn; static int nv, capv;
static int vfind(const char *s, int n) {
    for (int i = 0; i < nv; i++) if ((int)strlen(vn[i]) == n && !memcmp(vn[i], s, (size_t)n)) return i;
    if (nv == capv) { capv = capv ? 2 * capv : 256; vn = realloc(vn, sizeof *vn * (size_t)capv); }
    vn[nv] = strndup(s, (size_t)n);
    return nv++;
}
#define MAXV 2048
typedef struct { uint64_t w[MAXV / 64]; } Set;
static void sadd(Set *s, int v) { if (v >= 0 && v < MAXV) s->w[v >> 6] |= 1ull << (v & 63); }
static void sdel(Set *s, int v) { if (v >= 0 && v < MAXV) s->w[v >> 6] &= ~(1ull << (v & 63)); }
static bool shas(const Set *s, int v) { return v >= 0 && v < MAXV && (s->w[v >> 6] >> (v & 63) & 1); }
static bool sor(Set *d, const Set *a) { bool ch = false; for (int i = 0; i < MAXV / 64; i++) { uint64_t o = d->w[i]; d->w[i] |= a->w[i]; ch |= o != d->w[i]; } return ch; }
static bool sint(const Set *a, const Set *b) { for (int i = 0; i < MAXV / 64; i++) if (a->w[i] & b->w[i]) return true; return false; }

// ---- what a statement reads
enum { F_CB = 1, F_CBDYN = 2, F_TEX = 4, F_GMEM = 8, F_ATTR = 16, F_IID = 32, F_VID = 64, F_LMEM = 128 };
typedef struct {
    Set uses, defs; bool kill; uint32_t f, cbmask, attrmask; uint16_t cbhi[18];  // cbhi: bytes read (constant offsets)
    Set dynidx; uint32_t dynmask;  // the variables an indexed cb read's index is made of
} Uses;

// ---- statements
enum { S_EXPR, S_BLOCK, S_IF, S_LOOP, S_SWITCH, S_RET, S_NOP };
typedef struct Node { int kind, id, t0, t1; Uses *u; struct Node **kid; int nkid; } Node;  // S_IF: kid[0] then, kid[1] else
static Node **allx; static int nallx;   // the S_EXPR and condition nodes, by id
static bool *mark; static int pidx[4], gpos;   // gl_Position components
static bool parse_fail;

static bool is_type(int i) {
    static const char *T[] = {"uint", "int", "float", "bool", "vec2", "vec3", "vec4", "uvec2", "uvec3", "uvec4", "ivec2", "ivec3", "ivec4",
                              "bvec2", "bvec3", "bvec4", "uint64_t", "int64_t", "u64vec2", "precise", "highp", "const", "mediump", "lowp", "double"};
    for (size_t j = 0; j < sizeof T / sizeof *T; j++) if (teq(i, T[j])) return true;
    return false;
}
static bool is_kw(int i) {
    static const char *K[] = {"true", "false", "if", "else", "for", "while", "do", "break", "continue", "return", "discard", "switch", "case", "default"};
    for (size_t j = 0; j < sizeof K / sizeof *K; j++) if (teq(i, K[j])) return true;
    return is_type(i);
}
static int match(int i, const char *o, const char *c) {  // the index of the token closing the one at i
    int d = 0;
    for (int j = i; j < ntk; j++) { if (teq(j, o)) d++; else if (teq(j, c) && --d == 0) return j; }
    return ntk;
}
static int numval(int i) { char b[40]; int n = tk[i].n < 39 ? tk[i].n : 39; memcpy(b, src + tk[i].s, (size_t)n); b[n] = 0; return (int)strtol(b, NULL, 0); }
static int idnum(int i, const char *pre) {  // "cb12" with pre "cb" -> 12; -1 when not that form
    size_t l = strlen(pre); if (i >= ntk || tk[i].k != T_ID || tk[i].n <= (int)l || memcmp(src + tk[i].s, pre, l)) return -1;
    int v = 0; for (int j = (int)l; j < tk[i].n; j++) { char c = src[tk[i].s + j]; if (!isdig(c)) return -1; v = v * 10 + (c - '0'); }
    return v;
}
static int comp_of(int i) {  // gl_Position[<n>] or .x.. after the token at i; -1: the whole vector
    if (teq(i + 1, "[") && i + 2 < ntk && tk[i + 2].k == T_NUM && teq(i + 3, "]")) return numval(i + 2) & 3;
    if (teq(i + 1, ".") && i + 2 < ntk && tk[i + 2].n == 1) { char c = src[tk[i + 2].s]; return c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : c == 'w' ? 3 : -1; }
    return -1;
}
// the reads of tokens [a, b) into u
static void scan_uses(int a, int b, Uses *u) {
    for (int i = a; i < b; i++) {
        if (tk[i].k != T_ID || is_kw(i)) continue;
        if (teq(i - 1, ".") && i > a) continue;  // a swizzle or member
        if (teq(i + 1, "(")) {
            const char *s = src + tk[i].s; int n = tk[i].n;
            if (teq(i, "GMR")) u->f |= F_GMEM;
            else if ((n >= 7 && !memcmp(s, "texture", 7)) || (n >= 5 && !memcmp(s, "texel", 5)) || (n >= 5 && !memcmp(s, "tsize", 5)) ||
                     (n >= 5 && !memcmp(s, "image", 5))) u->f |= F_TEX;
            else if (teq(i, "cbr")) {  // cbr(cbN, <offset expression>)
                int cbn = idnum(i + 2, "cb"), e = match(i + 1, "(", ")");
                if (cbn >= 0 && cbn < 18) { u->f |= F_CBDYN | F_CB; u->cbmask |= 1u << cbn; u->dynmask |= 1u << cbn; }
                Uses x; memset(&x, 0, sizeof x); scan_uses(i + 4, e, &x);  // the index's own reads
                sor(&u->dynidx, &x.uses); u->f |= x.f & ~(uint32_t)(F_CB); u->attrmask |= x.attrmask;
                if (x.f & (F_ATTR | F_IID | F_VID)) u->f |= x.f & (F_ATTR | F_IID | F_VID);
                sor(&u->uses, &x.uses);
                for (int j = i + 4; j < e; j++) if (idnum(j, "a") >= 0) sadd(&u->dynidx, vfind("@attr", 5));
                for (int j = i + 4; j < e; j++) if (teq(j, "gl_InstanceIndex")) sadd(&u->dynidx, vfind("@iid", 4));
                for (int j = i + 4; j < e; j++) if (teq(j, "gl_VertexIndex")) sadd(&u->dynidx, vfind("@vid", 4));
                for (int j = i + 4; j < e; j++) if (idnum(j, "cb") >= 0) sadd(&u->dynidx, vfind("@cb", 3));
                i = e; continue;
            }
            continue;  // other calls and constructors: their arguments are scanned as the loop goes on
        }
        int cbn = idnum(i, "cb");
        if (cbn >= 0 && teq(i + 1, "[")) {
            int e1 = match(i + 1, "[", "]");
            if (cbn < 18) { u->f |= F_CB; u->cbmask |= 1u << cbn; }
            bool cst = e1 == i + 3 && tk[i + 2].k == T_NUM;
            if (cst && cbn < 18) {
                int row = numval(i + 2), w = teq(e1 + 1, "[") && e1 + 2 < ntk && tk[e1 + 2].k == T_NUM ? numval(e1 + 2) : 3;
                int hi = row * 16 + w * 4 + 4; if (hi > u->cbhi[cbn]) u->cbhi[cbn] = (uint16_t)(hi > 65535 ? 65535 : hi);
            } else if (!cst && cbn < 18) { u->f |= F_CBDYN; u->dynmask |= 1u << cbn; Uses x; memset(&x, 0, sizeof x); scan_uses(i + 2, e1, &x); sor(&u->dynidx, &x.uses); }
            continue;
        }
        int an = idnum(i, "a");
        if (an >= 0) { u->f |= F_ATTR; if (an < 32) u->attrmask |= 1u << an; continue; }
        if (idnum(i, "t") >= 0 || teq(i, "gmem_")) { if (teq(i, "gmem_")) u->f |= F_GMEM; continue; }
        if (teq(i, "gl_InstanceIndex") || teq(i, "gl_InstanceID")) { u->f |= F_IID; continue; }
        if (teq(i, "gl_VertexIndex") || teq(i, "gl_VertexID")) { u->f |= F_VID; continue; }
        if (teq(i, "lmem")) u->f |= F_LMEM;
        if (teq(i, "gl_Position")) { int c = comp_of(i); if (c >= 0) sadd(&u->uses, pidx[c]); else for (int k = 0; k < 4; k++) sadd(&u->uses, pidx[k]); continue; }
        sadd(&u->uses, vfind(src + tk[i].s, tk[i].n));
    }
}
static Node *nnew(int kind, int t0, int t1) {
    Node *n = calloc(1, sizeof *n); n->kind = kind; n->t0 = t0; n->t1 = t1; n->id = -1;
    return n;
}
static void nkid(Node *p, Node *k) { p->kid = realloc(p->kid, sizeof *p->kid * (size_t)(p->nkid + 1)); p->kid[p->nkid++] = k; }
static void nreg(Node *n) { n->id = nallx; allx = realloc(allx, sizeof *allx * (size_t)(nallx + 1)); allx[nallx++] = n; }
static int top_assign(int a, int b) {  // the top-level assignment operator in [a, b), or -1
    int d = 0;
    for (int i = a; i < b; i++) {
        if (teq(i, "(") || teq(i, "[")) d++; else if (teq(i, ")") || teq(i, "]")) d--;
        else if (d == 0 && tk[i].k == T_P && (teq(i, "=") || teq(i, "+=") || teq(i, "-=") || teq(i, "*=") || teq(i, "/=") || teq(i, "|=") || teq(i, "&=") || teq(i, "^="))) return i;
    }
    return -1;
}
static Node *expr_stmt(int a, int b) {  // one declarator / assignment / expression in [a, b)
    Node *n = nnew(S_EXPR, a, b); n->u = calloc(1, sizeof *n->u); nreg(n);
    while (a < b && is_type(a)) a++;
    int op = top_assign(a, b);
    if (op < 0) { scan_uses(a, b, n->u); return n; }
    if (op > a && tk[a].k == T_ID) {
        if (teq(a, "gl_Position")) {
            int c = comp_of(a);
            if (c >= 0) sadd(&n->u->defs, pidx[c]); else for (int k = 0; k < 4; k++) sadd(&n->u->defs, pidx[k]);
            n->u->kill = true;
        } else {
            sadd(&n->u->defs, vfind(src + tk[a].s, tk[a].n));
            n->u->kill = op == a + 1;  // a plain name; an element or member store keeps the rest live
            if (op > a + 1) scan_uses(a + 1, op, n->u);  // the index
        }
        if (!teq(op, "=")) { n->u->kill = false; scan_uses(a, a + 1, n->u); }
    }
    scan_uses(op + 1, b, n->u);
    return n;
}
static int find_semi(int i) { int d = 0; for (; i < ntk; i++) { if (teq(i, "(") || teq(i, "[")) d++; else if (teq(i, ")") || teq(i, "]")) d--; else if (d == 0 && teq(i, ";")) return i; } return ntk; }
static Node *cond_node(int a, int b) { Node *n = nnew(S_EXPR, a, b); n->u = calloc(1, sizeof *n->u); nreg(n); scan_uses(a, b, n->u); return n; }
static Node *stmt(int *pi);
static Node *block(int *pi) {  // at '{'
    Node *n = nnew(S_BLOCK, *pi, 0); (*pi)++;
    while (*pi < ntk && !teq(*pi, "}")) { int o = *pi; Node *k = stmt(pi); if (k) nkid(n, k); if (*pi == o) { parse_fail = true; (*pi)++; } }
    (*pi)++;
    return n;
}
static Node *stmt(int *pi) {
    int i = *pi;
    if (i >= ntk) return NULL;
    if (teq(i, "{")) return block(pi);
    if (teq(i, ";")) { *pi = i + 1; return NULL; }
    if (teq(i, "if") && teq(i + 1, "(")) {
        int e = match(i + 1, "(", ")"); Node *n = nnew(S_IF, i, e);
        Node *c = cond_node(i + 2, e); *pi = e + 1;
        Node *t = stmt(pi), *el = NULL;
        if (teq(*pi, "else")) { (*pi)++; el = stmt(pi); }
        nkid(n, t ? t : nnew(S_NOP, 0, 0)); nkid(n, el ? el : nnew(S_NOP, 0, 0)); nkid(n, c);
        return n;
    }
    if ((teq(i, "for") || teq(i, "while")) && teq(i + 1, "(")) {
        int e = match(i + 1, "(", ")"); Node *n = nnew(S_LOOP, i, e);
        Node *hdr = nnew(S_BLOCK, i, e);  // for (init; cond; step): each part an expression
        int a = i + 2;
        while (a < e) { int s = a; int d = 0; for (; s < e; s++) { if (teq(s, "(")) d++; else if (teq(s, ")")) d--; else if (d == 0 && teq(s, ";")) break; } if (s > a) nkid(hdr, expr_stmt(a, s)); a = s + 1; }
        *pi = e + 1; Node *body = stmt(pi);
        nkid(n, body ? body : nnew(S_NOP, 0, 0)); nkid(n, hdr);
        return n;
    }
    if (teq(i, "do")) {
        Node *n = nnew(S_LOOP, i, i); *pi = i + 1; Node *body = stmt(pi);
        Node *hdr = nnew(S_BLOCK, *pi, *pi);
        if (teq(*pi, "while") && teq(*pi + 1, "(")) { int e = match(*pi + 1, "(", ")"); nkid(hdr, cond_node(*pi + 2, e)); *pi = e + 1; if (teq(*pi, ";")) (*pi)++; }
        else parse_fail = true;
        nkid(n, body ? body : nnew(S_NOP, 0, 0)); nkid(n, hdr);
        return n;
    }
    if (teq(i, "switch") && teq(i + 1, "(")) {
        int e = match(i + 1, "(", ")"); Node *n = nnew(S_SWITCH, i, e);
        Node *c = cond_node(i + 2, e); *pi = e + 1;
        Node *body = stmt(pi); nkid(n, body ? body : nnew(S_NOP, 0, 0)); nkid(n, c);
        return n;
    }
    if (teq(i, "case") || teq(i, "default")) { int j = i; while (j < ntk && !teq(j, ":")) j++; *pi = j + 1; return NULL; }
    if (teq(i, "break") || teq(i, "continue")) { *pi = i + 1; if (teq(*pi, ";")) (*pi)++; return NULL; }
    if (teq(i, "return") || teq(i, "discard")) { int s = find_semi(i); *pi = s + 1; return nnew(S_RET, i, s); }
    int s = find_semi(i);
    *pi = s + 1;
    if (is_type(i)) {  // a declaration: one node per declarator
        Node *b = nnew(S_BLOCK, i, s); int t = i; while (t < s && is_type(t)) t++;
        int a = t, d = 0;
        for (int j = t; j <= s; j++) {
            if (j < s && (teq(j, "(") || teq(j, "["))) d++; else if (j < s && (teq(j, ")") || teq(j, "]"))) d--;
            else if (j == s || (d == 0 && teq(j, ","))) { if (j > a) nkid(b, expr_stmt(a, j)); a = j + 1; }
        }
        return b;
    }
    return expr_stmt(i, s);
}

// ---- the backward walk
static Set seeds; static bool nokill;
static bool back(Node *n, Set *live);
static void use_cond(Node *c, Set *live) { if (c->id >= 0) mark[c->id] = true; sor(live, &c->u->uses); }
static bool back(Node *n, Set *live) {
    bool hit = false;
    switch (n->kind) {
    case S_EXPR:
        if (sint(&n->u->defs, live)) {
            mark[n->id] = true; hit = true;
            if (n->u->kill && !nokill) for (int v = 0; v < nv && v < MAXV; v++) if (shas(&n->u->defs, v)) sdel(live, v);
            sor(live, &n->u->uses);
        }
        return hit;
    case S_BLOCK:
        for (int k = n->nkid - 1; k >= 0; k--) hit |= back(n->kid[k], live);
        return hit;
    case S_IF: {
        Set a = *live, b = *live;
        bool h0 = back(n->kid[0], &a), h1 = back(n->kid[1], &b);
        *live = a; sor(live, &b);
        if (h0 || h1) use_cond(n->kid[2], live);
        return h0 || h1;
    }
    case S_LOOP: case S_SWITCH: {
        bool save = nokill; if (n->kind == S_SWITCH) nokill = true;
        Set exit = *live, cur = *live;
        for (int it = 0; it < 64; it++) {
            Set l = cur; bool h = back(n->kid[0], &l);
            hit |= h;
            if (h) { if (n->kind == S_SWITCH) use_cond(n->kid[1], &l); else { Set dummy = l; back(n->kid[1], &dummy); sor(&l, &dummy); for (int k = 0; k < n->kid[1]->nkid; k++) use_cond(n->kid[1]->kid[k], &l); } }
            sor(&l, &exit);
            if (!sor(&cur, &l) && it) break;
        }
        *live = cur; nokill = save;
        return hit;
    }
    case S_RET: *live = seeds; return false;
    default: return false;
    }
}

// ---- one stage
typedef struct { const char *cls; int nst, nslice; uint32_t f, cbmask, attrmask, dynmask; int cbbytes; bool w1; char dynsrc[40]; } Res;
static void collect(Node *n, Res *r, Uses *acc) {
    if (n->kind == S_EXPR) {
        r->nst++;
        if (n->id >= 0 && mark[n->id]) {
            r->nslice++; acc->f |= n->u->f; acc->cbmask |= n->u->cbmask; acc->attrmask |= n->u->attrmask; acc->dynmask |= n->u->dynmask;
            for (int k = 0; k < 18; k++) if (n->u->cbhi[k] > acc->cbhi[k]) acc->cbhi[k] = n->u->cbhi[k];
            sor(&acc->dynidx, &n->u->dynidx);
        }
    }
    for (int k = 0; k < n->nkid; k++) collect(n->kid[k], r, acc);
}
static void nfree(Node *n) { for (int k = 0; k < n->nkid; k++) nfree(n->kid[k]); free(n->kid); free(n->u); free(n); }
// what the dynamic index is made of: follow the index variables back through the slice's own statements
static void dyn_source(Set *idx, char *out, size_t on) {
    Set s = *idx; bool ch = true;
    for (int it = 0; ch && it < 64; it++) { ch = false; for (int k = 0; k < nallx; k++) if (mark[k] && allx[k]->u && sint(&allx[k]->u->defs, &s)) {
        ch |= sor(&s, &allx[k]->u->uses); ch |= sor(&s, &allx[k]->u->dynidx);
        if (allx[k]->u->f & F_ATTR) { int v = vfind("@attr", 5); if (!shas(&s, v)) { sadd(&s, v); ch = true; } }
        if (allx[k]->u->f & F_IID) { int v = vfind("@iid", 4); if (!shas(&s, v)) { sadd(&s, v); ch = true; } }
        if (allx[k]->u->f & F_VID) { int v = vfind("@vid", 4); if (!shas(&s, v)) { sadd(&s, v); ch = true; } }
        if (allx[k]->u->f & F_CB) { int v = vfind("@cb", 3); if (!shas(&s, v)) { sadd(&s, v); ch = true; } }
        if (allx[k]->u->f & F_GMEM) { int v = vfind("@gmem", 5); if (!shas(&s, v)) { sadd(&s, v); ch = true; } }
        if (allx[k]->u->f & F_TEX) { int v = vfind("@tex", 4); if (!shas(&s, v)) { sadd(&s, v); ch = true; } }
    } }
    out[0] = 0; size_t l = 0;
    static const char *N[] = {"attr", "iid", "vid", "cb", "gmem", "tex"};
    for (int j = 0; j < 6; j++) { char b[8]; snprintf(b, sizeof b, "@%s", N[j]); if (shas(&s, vfind(b, (int)strlen(b)))) l += (size_t)snprintf(out + l, l < on ? on - l : 0, "%s%s", l ? "+" : "", N[j]); }
    if (!l) snprintf(out, on, "const");
}
static bool analyse(const char *glsl, Res *r, bool show) {
    memset(r, 0, sizeof *r);
    const char *m = strstr(glsl, "void main()");
    if (!m) { r->cls = "fail"; return false; }
    const char *ob = strchr(m, '{');
    src = glsl; for (int i = 0; i < nv; i++) free(vn[i]); nv = 0; nallx = 0; free(allx); allx = NULL; parse_fail = false;
    tokenize(ob, glsl + strlen(glsl));
    for (int k = 0; k < 4; k++) { char b[16]; snprintf(b, sizeof b, "gl_Position[%d]", k); pidx[k] = vfind(b, (int)strlen(b)); }
    gpos = 0; int i = 0;
    Node *root = block(&i);
    if (parse_fail || nv >= MAXV) { nfree(root); r->cls = "fail"; return false; }
    mark = calloc((size_t)nallx + 1, 1);
    memset(&seeds, 0, sizeof seeds); for (int k = 0; k < 4; k++) sadd(&seeds, pidx[k]);
    Set live = seeds; nokill = false;
    back(root, &live);
    // w: is gl_Position[3] ever written after the initial vec4(0, 0, 0, 1)?
    int wdefs = 0; for (int k = 0; k < nallx; k++) if (allx[k]->u && shas(&allx[k]->u->defs, pidx[3]) && allx[k]->u->kill) wdefs++;
    r->w1 = wdefs <= 1;
    Uses acc; memset(&acc, 0, sizeof acc);
    collect(root, r, &acc);
    r->f = acc.f; r->cbmask = acc.cbmask; r->attrmask = acc.attrmask; r->dynmask = acc.dynmask;
    for (int k = 0; k < 18; k++) if (!(acc.dynmask >> k & 1)) r->cbbytes += acc.cbhi[k];
    if (acc.f & F_CBDYN) dyn_source(&acc.dynidx, r->dynsrc, sizeof r->dynsrc); else strcpy(r->dynsrc, "-");
    r->cls = acc.f & F_TEX ? "tex" : acc.f & F_GMEM ? "gmem" : acc.f & F_CBDYN ? "cbdyn" : acc.f & F_CB ? "cb" : "nocb";
    if (show) for (int k = 0; k < nallx; k++) {
        Node *n = allx[k];
        printf("%c ", mark[k] ? '*' : ' ');
        for (int t = n->t0; t < n->t1; t++) printf("%.*s ", tk[t].n, src + tk[t].s);
        printf("\n");
    }
    free(mark); mark = NULL; nfree(root);
    return true;
}

// ---- the walk over a dump
enum { C_CB, C_CBDYN, C_NOCB, C_GMEM, C_TEX, C_FAIL, NC };
static const char *CN[NC] = {"cb", "cbdyn", "nocb", "gmem", "tex", "fail"};
static unsigned cnt[NC], n_vs, n_iid, n_vid, n_w1, n_lmem, n_sm, dyn_attr, dyn_iid, dyn_cbonly, gmem_iid, slice_sum, st_sum;
static unsigned long long cbbytes_sum; static unsigned cbbytes_n;
static bool verbose; static uint64_t want;
static uint64_t *seen; static size_t seen_n = 1u << 20;
static bool seen_new(uint64_t h) {
    if (!seen) seen = calloc(seen_n, 8);
    h |= 1;
    for (size_t j = h & (seen_n - 1);; j = (j + 1) & (seen_n - 1)) { if (seen[j] == h) return false; if (!seen[j]) { seen[j] = h; return true; } }
}
static void stage_file(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = sz >= 0x20 ? malloc((size_t)sz) : NULL;
    if (!d || fread(d, 1, (size_t)sz, f) != (size_t)sz || memcmp(d, "NVSH", 4)) { fclose(f); free(d); return; }
    fclose(f);
    uint32_t stage, coff, cs; memcpy(&stage, d + 8, 4); memcpy(&coff, d + 12, 4); memcpy(&cs, d + 16, 4);
    uint32_t len = (uint32_t)sz - 0x20;
    if (stage != 0 || coff > len || cs > len - coff) { free(d); return; }
    const uint8_t *code = d + 0x20; uint32_t clen = coff + cs;
    uint64_t h = hmix(0xcbf29ce484222325ull, code, clen) ^ stage;
    if (!seen_new(h)) { free(d); return; }
    uint8_t *buf = calloc(1, (size_t)clen + 0x1000); memcpy(buf, code, clen);
    uint64_t rt = hmix(1469598103934665603ull, buf + 0x30, 0x200);
    maxwell_const_data = coff < clen ? buf + coff : NULL; maxwell_const_size = coff < clen ? clen - coff : 0;
    ShaderKey key; memset(&key, 0, sizeof key); key.glsl = 1;
    ShaderInfo *si = maxwell_translate(buf, coff, STAGE_VERTEX, &key);
    Res r; memset(&r, 0, sizeof r); r.cls = "fail";
    bool show = want && (h == want || rt == want);
    if (si && si->msl) {
        if (show) printf("%s\n// ---- statements (* = position slice)\n", si->msl);
        if (strstr(si->msl, "switch (pc)")) n_sm++;
        analyse(si->msl, &r, show);
    }
    int c = 0; while (c < NC - 1 && strcmp(CN[c], r.cls)) c++;
    cnt[c]++; n_vs++;
    if (c != C_FAIL) {
        n_iid += !!(r.f & F_IID); n_vid += !!(r.f & F_VID); n_w1 += r.w1; n_lmem += !!(r.f & F_LMEM);
        if (c == C_GMEM) gmem_iid += !!(r.f & F_IID);
        slice_sum += (unsigned)r.nslice; st_sum += (unsigned)r.nst;
        if (c == C_CB || c == C_CBDYN) { cbbytes_sum += (unsigned)r.cbbytes; cbbytes_n++; }
        if (c == C_CBDYN) { if (strstr(r.dynsrc, "attr")) dyn_attr++; else if (strstr(r.dynsrc, "iid")) dyn_iid++; else dyn_cbonly++; }
    }
    if (verbose)
        printf("%016llx\t%016llx\t%s\t%d\t%d\t%#x\t%#x\t%#x\t%d\t%s\t%s%s%s%s\n", (unsigned long long)h, (unsigned long long)rt, r.cls, r.nst, r.nslice,
               r.cbmask, r.dynmask, r.attrmask, r.cbbytes, r.dynsrc, r.f & F_IID ? "iid," : "", r.f & F_VID ? "vid," : "", r.w1 ? "w1," : "",
               r.f & F_LMEM ? "lmem" : "");
    if (si) maxwell_free(si);
    free(buf); free(d);
}
static int cmpn(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void walk(const char *p, int depth) {
    DIR *dd = depth < 8 ? opendir(p) : NULL; if (!dd) return;
    char **names = NULL; int nn = 0; struct dirent *e;
    while ((e = readdir(dd))) { if (e->d_name[0] == '.') continue; names = realloc(names, sizeof *names * (size_t)(nn + 1)); names[nn++] = strdup(e->d_name); }
    closedir(dd); qsort(names, (size_t)nn, sizeof *names, cmpn);
    for (int i = 0; i < nn; i++) {
        char q[4096]; snprintf(q, sizeof q, "%s/%s", p, names[i]); size_t l = strlen(names[i]); struct stat sb;
        if (l > 5 && !strcmp(names[i] + l - 5, ".nvsh")) { if (!strstr(names[i], ".fs.") && !strstr(names[i], ".cs.")) stage_file(q); }
        else if (stat(q, &sb) == 0 && S_ISDIR(sb.st_mode)) walk(q, depth + 1);
        free(names[i]);
    }
    free(names);
}
int main(int argc, char **argv) {
    const char *dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = true;
        else if (!strcmp(argv[i], "-g") && i + 1 < argc) want = strtoull(argv[++i], NULL, 16);
        else dir = argv[i];
    }
    if (!dir) { fprintf(stderr, "usage: vspos_census [-v] [-g hash] <nvsh dir>\n"); return 2; }
    maxwell_glsl_structured = true;  // (the census's Mali set: structured control flow, no push promotion)
    maxwell_gmem_base = 0x1000000000ull; maxwell_gmem_size = 0xC0000000ull; maxwell_glsl_stack_vars = false;
    if (verbose) printf("hash\trt_hash\tclass\tstmts\tslice\tcb_slots\tdyn_slots\tattrs\tcb_bytes\tdyn_src\tflags\n");
    walk(dir, 0);
    if (want) return 0;
    unsigned ok = n_vs - cnt[C_FAIL];
    printf("# vs %u, translated %u\n# class", n_vs, ok);
    for (int c = 0; c < NC; c++) printf(" %s %u (%.1f%%)", CN[c], cnt[c], n_vs ? 100.0 * cnt[c] / n_vs : 0.0);
    printf("\n# computable from cb history (cb + cbdyn + nocb): %u (%.1f%% of translated)\n", cnt[C_CB] + cnt[C_CBDYN] + cnt[C_NOCB],
           ok ? 100.0 * (cnt[C_CB] + cnt[C_CBDYN] + cnt[C_NOCB]) / ok : 0.0);
    printf("# cbdyn index from: attr %u (skinning-like), iid %u (instance array), cb/const only %u\n", dyn_attr, dyn_iid, dyn_cbonly);
    printf("# gmem stages whose slice also reads gl_InstanceIndex (per-instance data in a storage buffer): %u\n", gmem_iid);
    printf("# slice reads gl_InstanceIndex %u, gl_VertexIndex %u, local memory %u; w constant 1 (2D / ortho) %u; switch(pc) programs %u\n",
           n_iid, n_vid, n_lmem, n_w1, n_sm);
    printf("# slice size: %.1f%% of statements (%u of %u); fixed-offset cb bytes per cb/cbdyn stage: mean %.0f\n",
           st_sum ? 100.0 * slice_sum / st_sum : 0.0, slice_sum, st_sum, cbbytes_n ? (double)cbbytes_sum / cbbytes_n : 0.0);
    return 0;
}
