// gfx-host: the GFXHOST_GLSL_ABI 1 check for plugin GLSL (snippets, replacement stages; gfxhost_next.h, CONTRACTS §5.4).
// A lexical check: comments are skipped, then preprocessor lines and identifiers are matched against what the
// fixed language leaves out (a #version / #extension line, subgroup operations, images, doubles, 64-bit integers,
// descriptor set / binding and push-constant layouts, uniform and buffer blocks).
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <stdlib.h>

#include "api.h"

static int is_id0(int c) { return isalpha(c) || c == '_'; }
static int is_id(int c) { return isalnum(c) || c == '_'; }

static int starts(const char *s, size_t n, const char *p) {
    size_t l = strlen(p);
    return n >= l && memcmp(s, p, l) == 0;
}
static int eq(const char *s, size_t n, const char *p) { return strlen(p) == n && memcmp(s, p, n) == 0; }

static const char *banned_id(const char *s, size_t n) {
    if (eq(s, n, "double") || ((starts(s, n, "dvec") || starts(s, n, "dmat")) && n >= 5)) return "double";
    if (eq(s, n, "int64_t") || eq(s, n, "uint64_t") || starts(s, n, "i64vec") || starts(s, n, "u64vec"))
        return "int64_t";
    if (starts(s, n, "subgroup") || starts(s, n, "gl_Subgroup") || starts(s, n, "gl_NumSubgroups"))
        return "subgroup operation";
    static const char *const image_dims[] = { "1D", "2D", "3D", "Cube", "2DRect", "Buffer", "1DArray", "2DArray",
                                              "CubeArray", "2DMS", "2DMSArray" };
    size_t k = (n > 1 && (s[0] == 'i' || s[0] == 'u') && starts(s + 1, n - 1, "image")) ? 1 : 0;
    if (starts(s + k, n - k, "image"))
        for (size_t i = 0; i < sizeof image_dims / sizeof image_dims[0]; i++)
            if (eq(s + k + 5, n - k - 5, image_dims[i])) return "image type";
    if (starts(s, n, "imageLoad") || starts(s, n, "imageStore") || starts(s, n, "imageAtomic") ||
        eq(s, n, "imageSize") || eq(s, n, "imageSamples"))
        return "image access";
    if (eq(s, n, "push_constant")) return "push_constant";
    return NULL;
}

const char *gfxhost__glsl_abi_violation(const char *text, uint32_t len) {
    if (!text) return NULL;
    const char *p = text, *end = text + len;
    int line_start = 1, in_layout = 0, layout_depth = 0;
    // the last two identifiers before a '{' ("uniform Name {" is a block)
    const char *prev_s = NULL, *prev2_s = NULL;
    size_t prev_n = 0, prev2_n = 0;
    while (p < end) {
        char c = *p;
        if (c == '/' && p + 1 < end && p[1] == '/') {
            while (p < end && *p != '\n') p++;
            continue;
        }
        if (c == '/' && p + 1 < end && p[1] == '*') {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) p++;
            p = p + 2 <= end ? p + 2 : end;
            continue;
        }
        if (c == '\n') { line_start = 1; p++; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { p++; continue; }
        if (c == '#' && line_start) {
            const char *q = p + 1;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            const char *w = q;
            while (q < end && is_id(*q)) q++;
            if (eq(w, (size_t)(q - w), "version")) return "#version";
            if (eq(w, (size_t)(q - w), "extension")) return "#extension";
            while (p < end && *p != '\n') p++;   // other directives (#define, #if ...) are allowed
            continue;
        }
        line_start = 0;
        if (is_id0((unsigned char)c)) {
            const char *s = p;
            while (p < end && is_id((unsigned char)*p)) p++;
            size_t n = (size_t)(p - s);
            const char *b = banned_id(s, n);
            if (b) return b;
            if (in_layout && (eq(s, n, "set") || eq(s, n, "binding"))) return "layout(set, binding)";
            if (eq(s, n, "layout")) in_layout = 1, layout_depth = 0;
            prev2_s = prev_s, prev2_n = prev_n, prev_s = s, prev_n = n;
            continue;
        }
        if (in_layout) {
            if (c == '(') layout_depth++;
            else if (c == ')' && --layout_depth <= 0) in_layout = 0;
        }
        if (c == '{' && prev2_s && (eq(prev2_s, prev2_n, "uniform") || eq(prev2_s, prev2_n, "buffer")))
            return eq(prev2_s, prev2_n, "uniform") ? "uniform block" : "buffer block";
        if (c == ';' || c == '{' || c == '}' || c == '(' || c == ')' || c == ',' || c == '=') prev_s = prev2_s = NULL;
        p++;
    }
    return NULL;
}

// The variant record text (GFXHOST_VARIANTS_FMT_V1, shader_prep.c): one record per line, G (graphics: vs= and fs=
// hex hashes) or C (compute: cs= hash and l= local size); blank lines and # comments are skipped.
static const char *field(const char *line, const char *line_end, const char *key) {
    size_t k = strlen(key);
    for (const char *p = line; p + k + 1 <= line_end; p++)
        if ((p == line || p[-1] == ' ' || p[-1] == '\t') && memcmp(p, key, k) == 0 && p[k] == '=') return p + k + 1;
    return NULL;
}
static int hex_nonzero(const char *v, const char *line_end) {
    int any = 0, nonzero = 0;
    for (; v < line_end && isxdigit((unsigned char)*v); v++) any = 1, nonzero |= *v != '0';
    return any && nonzero && (v == line_end || *v == ' ' || *v == '\t' || *v == '\r');
}

uint64_t gfxhost__variants_bad_line(const char *text, uint64_t len) {
    if (!len) return 0;   // empty text (text may be NULL then: no pointer arithmetic on it)
    uint64_t line_no = 0;
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        line_no++;
        const char *s = p;
        while (s < e && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        if (s < e && *s != '#') {
            if ((*s != 'G' && *s != 'C') || s + 1 >= e || (s[1] != ' ' && s[1] != '\t')) return line_no;
            if (*s == 'G') {
                const char *vs = field(s, e, "vs"), *fs = field(s, e, "fs");
                if (!vs || !fs || !hex_nonzero(vs, e) || !hex_nonzero(fs, e)) return line_no;
            } else {
                const char *cs = field(s, e, "cs"), *l = field(s, e, "l");
                if (!cs || !l || !hex_nonzero(cs, e) || !isdigit((unsigned char)*l)) return line_no;
            }
        }
        p = e < end ? e + 1 : end;
    }
    return 0;
}

// The v1 stage interface a replacement declares: each `layout(... location = k ...) <qualifiers>
// in|out` declaration sets bit k of *in / *out (k < 32). Lexical, like the ABI check: comments skipped; a location
// that isn't a decimal or hex literal is ignored.
void gfxhost__glsl_interface(const char *text, uint32_t len, uint32_t *in, uint32_t *out) {
    *in = *out = 0;
    if (!text) return;
    const char *p = text, *end = text + len;
    int state = 0;   // 0 none, 1 after "layout", 2 inside its (), 3 after ")": qualifiers until in / out
    int64_t loc = -1, want_num = 0;
    while (p < end) {
        char c = *p;
        if (c == '/' && p + 1 < end && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
        if (c == '/' && p + 1 < end && p[1] == '*') {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) p++;
            p = p + 2 <= end ? p + 2 : end;
            continue;
        }
        if (is_id0((unsigned char)c)) {
            const char *s = p;
            while (p < end && is_id((unsigned char)*p)) p++;
            size_t n = (size_t)(p - s);
            if (eq(s, n, "layout")) state = 1, loc = -1, want_num = 0;
            else if (state == 2 && eq(s, n, "location")) want_num = 1;
            else if (state == 3 && (eq(s, n, "in") || eq(s, n, "out"))) {
                if (loc >= 0 && loc < 32) *(s[0] == 'i' ? in : out) |= 1u << loc;
                state = 0;
            }
            continue;
        }
        if (c >= '0' && c <= '9') {
            char *q;
            long long v = strtoll(p, &q, 0);
            if (state == 2 && want_num == 2) loc = v, want_num = 0;
            p = q > p ? q : p + 1;
            continue;
        }
        if (state == 1 && c == '(') state = 2;
        else if (state == 2 && c == '=' && want_num == 1) want_num = 2;
        else if (state == 2 && c == ')') state = 3;
        else if (state == 2 && c == ',') want_num = 0;
        else if (c == ';' || c == '{') state = 0;
        p++;
    }
}
