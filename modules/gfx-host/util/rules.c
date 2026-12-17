// gfx-host util: the rules text form, GFXHOST_RULES_FMT_V1 (CONTRACTS §1.11; gfxhost_util.h). Port side: the core takes
// GfxhostShaderRule arrays, never files. Two passes: every line is parsed and every replace= path checked first,
// then the replacement files are read, so a bad line is refused before anything is read (all or nothing).
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cwk_names.h"
#include "../third_party/cwalk/cwalk.h"
#include "util.h"

typedef struct Tok {
    const char *s;
    size_t n;
} Tok;

typedef struct Line {
    GfxhostShaderRule r;
    Tok replace;                         // the path as written (n 0: none)
    uint32_t line_no;
    char *note;                          // its comment (r12), owned; moved into the result
} Line;

// the text of a comment: after the '#', without the blanks around it
static Tok comment_text(const char *hash, const char *end) {
    const char *s = hash + 1, *e = end;
    while (s < e && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
    return (Tok){ s, (size_t)(e - s) };
}
// appends t to the growing note (*buf, *len), a space between pieces; 0 when out of memory
static int note_add(char **buf, size_t *len, Tok t) {
    if (!t.n) return 1;
    char *g = realloc(*buf, *len + t.n + 2);
    if (!g) return 0;
    if (*len) g[(*len)++] = ' ';
    memcpy(g + *len, t.s, t.n);
    *len += t.n;
    g[*len] = 0;
    *buf = g;
    return 1;
}

static int tok_eq_ci(Tok t, const char *w) {
    size_t l = strlen(w);
    if (t.n != l) return 0;
    for (size_t i = 0; i < l; i++)
        if (tolower((unsigned char)t.s[i]) != w[i]) return 0;
    return 1;
}
static int tok_starts(Tok t, const char *p) {
    size_t l = strlen(p);
    return t.n >= l && memcmp(t.s, p, l) == 0;
}

// 1-16 hex digits, optional 0x / 0X
static int parse_hex64(Tok t, uint64_t *out) {
    if (t.n >= 2 && t.s[0] == '0' && (t.s[1] == 'x' || t.s[1] == 'X')) t.s += 2, t.n -= 2;
    if (t.n == 0 || t.n > 16) return 0;
    uint64_t v = 0;
    for (size_t i = 0; i < t.n; i++) {
        int c = (unsigned char)t.s[i];
        if (!isxdigit(c)) return 0;
        v = (v << 4) | (uint64_t)(isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    *out = v;
    return 1;
}
static int parse_u32(Tok t, uint32_t *out) {   // "0x" hex or decimal
    uint64_t v = 0;
    if (t.n >= 2 && t.s[0] == '0' && (t.s[1] == 'x' || t.s[1] == 'X')) {
        if (!parse_hex64(t, &v) || v > 0xFFFFFFFFu) return 0;
    } else {
        if (t.n == 0 || t.n > 10) return 0;
        for (size_t i = 0; i < t.n; i++) {
            if (!isdigit((unsigned char)t.s[i])) return 0;
            v = v * 10 + (uint64_t)(t.s[i] - '0');
        }
        if (v > 0xFFFFFFFFu) return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

static int stage_of(Tok t, uint32_t *stage) {
    static const struct { const char *name; uint32_t stage; } k[] = {
        { "vs", GFXHOST_STAGE_VS }, { "tcs", GFXHOST_STAGE_TCS }, { "tes", GFXHOST_STAGE_TES }, { "gs", GFXHOST_STAGE_GS },
        { "fs", GFXHOST_STAGE_FS }, { "cs", GFXHOST_STAGE_CS }, { "any", GFXHOST_STAGE_ANY },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (tok_eq_ci(t, k[i].name)) return *stage = k[i].stage, 1;
    return 0;
}

static int quirks_of(Tok t, uint32_t *q) {
    static const struct { const char *name; uint32_t bit; } k[] = {
        { "skip", GFXHOST_Q_SKIP }, { "hook", GFXHOST_Q_HOOK }, { "no_opt", GFXHOST_Q_NO_OPT },
        { "async_only", GFXHOST_Q_ASYNC_ONLY }, { "blocking", GFXHOST_Q_BLOCKING }, { "precise", GFXHOST_Q_PRECISE },
    };
    *q = 0;
    const char *p = t.s, *end = t.s + t.n;
    while (p <= end) {
        const char *c = memchr(p, ',', (size_t)(end - p));
        if (!c) c = end;
        Tok w = { p, (size_t)(c - p) };
        size_t i = 0;
        for (; i < sizeof k / sizeof k[0]; i++)
            if (w.n == strlen(k[i].name) && memcmp(w.s, k[i].name, w.n) == 0) break;
        if (i == sizeof k / sizeof k[0]) return 0;
        *q |= k[i].bit;
        p = c + 1;
    }
    return 1;
}

// §1.11 r6: relative, forward slashes; absolute (Unix, drive, UNC) or a ".." segment is refused
static const char *bad_path(Tok t) {
    if (t.n == 0) return "an empty path";
    if (t.s[0] == '/') return "an absolute path";
    if (t.n >= 2 && t.s[0] == '\\' && t.s[1] == '\\') return "a UNC path";
    if (t.n >= 2 && isalpha((unsigned char)t.s[0]) && t.s[1] == ':') return "a drive path";
    const char *p = t.s, *end = t.s + t.n;
    while (p <= end) {
        const char *c = memchr(p, '/', (size_t)(end - p));
        if (!c) c = end;
        if (c - p == 2 && p[0] == '.' && p[1] == '.') return "a \"..\" segment";
        p = c + 1;
    }
    return NULL;
}

#define BAD(line, fmt, ...) (gfxhost__fail(GFXHOST_E_INVALID, call, "line %u: " fmt, line, ##__VA_ARGS__), GFXHOST_E_INVALID)

static GfxhostResult parse_line(const char *call, uint32_t line_no, Tok *t, size_t nt, Line *out) {
    memset(out, 0, sizeof *out);
    out->line_no = line_no;
    GfxhostShaderRule *r = &out->r;
    r->size = (uint32_t)sizeof *r;
    r->enabled = 1;
    if (!stage_of(t[0], &r->stage)) return BAD(line_no, "unknown stage \"%.*s\"", (int)t[0].n, t[0].s);
    if (nt < 2) return BAD(line_no, "no hash");
    if (!parse_hex64(t[1], &r->hash)) return BAD(line_no, "bad hash \"%.*s\"", (int)t[1].n, t[1].s);
    int seen_q = 0, seen_v = 0, seen_r = 0, seen_off = 0;
    for (size_t i = 2; i < nt; i++) {
        Tok o = t[i];
        if (tok_starts(o, "q=")) {
            if (seen_q++) return BAD(line_no, "q= given twice");
            Tok v = { o.s + 2, o.n - 2 };
            if (!quirks_of(v, &r->quirks)) return BAD(line_no, "unknown quirk in \"%.*s\"", (int)o.n, o.s);
        } else if (tok_starts(o, "v=")) {
            if (seen_v++) return BAD(line_no, "v= given twice");
            Tok v = { o.s + 2, o.n - 2 };
            if (!parse_u32(v, &r->variant)) return BAD(line_no, "bad variant bits \"%.*s\"", (int)o.n, o.s);
        } else if (tok_starts(o, "replace=")) {
            if (seen_r++) return BAD(line_no, "replace= given twice");
            Tok v = { o.s + 8, o.n - 8 };
            const char *why = bad_path(v);
            if (why) return BAD(line_no, "replace=%.*s: %s", (int)v.n, v.s, why);
            out->replace = v;
        } else if (o.n == 3 && memcmp(o.s, "off", 3) == 0) {
            if (seen_off++) return BAD(line_no, "off given twice");
            r->enabled = 0;
        } else {
            return BAD(line_no, "unknown option \"%.*s\"", (int)o.n, o.s);
        }
    }
    if (r->hash == 0) return gfxhost__fail(GFXHOST_E_HASH_ZERO, call, "line %u: hash 0 is refused", line_no);
    return GFXHOST_OK;
}

void gfxhost_util_rules_free(GfxhostUtilRules *r) {
    if (!r) return;
    for (uint32_t i = 0; r->rules && i < r->count; i++) free((char *)r->rules[i].replace), free((char *)r->rules[i].note);
    free(r->rules);
    r->rules = NULL;
    r->count = 0;
}

GfxhostResult gfxhost_util_rules_parse(const GfxhostUtilFiles *files, const char *base_dir, const char *text, uint64_t len,
                                   GfxhostUtilRules *out) {
    static const char *call = "gfxhost_util_rules_parse";
    if (!out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out is NULL");
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    if (!files) return gfxhost__fail(GFXHOST_E_INVALID, call, "files is NULL");
    if (files->size < sizeof *files) return gfxhost__fail(GFXHOST_E_INVALID, call, "files->size %u too small", files->size);
    if (!text && len) return gfxhost__fail(GFXHOST_E_INVALID, call, "text is NULL with len %llu", (unsigned long long)len);
    out->hash_version = GFXHOST_HASH_V1;
    out->rules = NULL;
    out->count = 0;
    const int strict = (out->flags & GFXHOST_UTIL_RULES_STRICT) != 0;

    Line *lines = NULL;
    uint32_t n = 0, cap = 0, line_no = 0;
    int any_line = 0;   // a non-comment line was seen (the header may only be the first)
    char *block = NULL; // the comment lines directly above the current line (r12 notes)
    size_t block_len = 0;
    GfxhostResult res = GFXHOST_OK;
    const char *p = text, *end = text ? text + len : NULL;
    while (p && p < end) {
        const char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e) e = end;
        line_no++;
        const char *le = e;
        const char *hash = memchr(p, '#', (size_t)(le - p));
        if (hash) le = hash;
        Tok t[16];
        size_t nt = 0;
        const char *q = p;
        while (q < le) {
            while (q < le && (*q == ' ' || *q == '\t' || *q == '\r')) q++;
            if (q >= le) break;
            const char *s = q;
            while (q < le && *q != ' ' && *q != '\t' && *q != '\r') q++;
            if (nt == sizeof t / sizeof t[0]) { res = BAD(line_no, "too many tokens"); goto fail; }
            t[nt++] = (Tok){ s, (size_t)(q - s) };
        }
        const char *line_end = e;
        p = e < end ? e + 1 : end;
        if (!nt) {
            if (hash) {   // a whole-line comment: it joins the block above the next rule
                if (!note_add(&block, &block_len, comment_text(hash, line_end))) { res = gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "line %u: a note", line_no); goto fail; }
            } else {      // a blank line ends the block
                free(block), block = NULL, block_len = 0;
            }
            continue;
        }
        if (tok_starts(t[0], "hash=")) {
            free(block), block = NULL, block_len = 0;
            if (any_line) { res = BAD(line_no, "the hash= header must be the first line"); goto fail; }
            any_line = 1;
            if (nt != 1) { res = BAD(line_no, "text after the hash= header"); goto fail; }
            Tok v = { t[0].s + 5, t[0].n - 5 };
            uint32_t hv = 0;
            if (v.n == 2 && (v.s[0] == 'v' || v.s[0] == 'V') && v.s[1] == '1') hv = GFXHOST_HASH_V1;
            else if (!(v.n && v.n <= 10 && isdigit((unsigned char)v.s[0]) && parse_u32(v, &hv))) {
                res = BAD(line_no, "bad hash= header \"%.*s\"", (int)t[0].n, t[0].s);
                goto fail;
            }
            if (hv != GFXHOST_HASH_V1) {
                res = gfxhost__fail(GFXHOST_E_HASH_VERSION, call, "line %u: hash version %u is not known", line_no, hv);
                goto fail;
            }
            out->hash_version = hv;
            continue;
        }
        any_line = 1;
        if (n == cap) {
            uint32_t c = cap ? cap * 2 : 16;
            Line *g = realloc(lines, c * sizeof *g);
            if (!g) { res = gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "%u rules", c); goto fail; }
            lines = g, cap = c;
        }
        res = parse_line(call, line_no, t, nt, &lines[n]);
        if (res) goto fail;
        if (strict && !block_len) { res = BAD(line_no, "no # comment directly above the rule (strict mode)"); goto fail; }
        if (hash && !note_add(&block, &block_len, comment_text(hash, line_end))) {
            res = gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "line %u: a note", line_no);
            goto fail;
        }
        if (block_len > GFXHOST_MAX_RULE_NOTE_BYTES) {
            res = gfxhost__fail(GFXHOST_E_LIMIT, call, "line %u: the note is %zu bytes (GFXHOST_MAX_RULE_NOTE_BYTES %u)", line_no,
                              block_len, GFXHOST_MAX_RULE_NOTE_BYTES);
            goto fail;
        }
        lines[n].note = block;   // (NULL: no comment)
        lines[n].r.note = block;
        block = NULL, block_len = 0;
        n++;
    }
    free(block), block = NULL;

    // pass 2: the replacement files
    GfxhostShaderRule *rules = n ? calloc(n, sizeof *rules) : NULL;
    if (n && !rules) { res = gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "%u rules", n); goto fail; }
    for (uint32_t i = 0; i < n; i++) {
        rules[i] = lines[i].r;
        Tok rp = lines[i].replace;
        if (!rp.n) continue;
        char rel[1024], path[2048];
        if (rp.n >= sizeof rel) {
            res = gfxhost__fail(GFXHOST_E_LIMIT, call, "line %u: replace path too long", lines[i].line_no);
            goto fail_rules;
        }
        memcpy(rel, rp.s, rp.n);
        rel[rp.n] = 0;
        size_t pl = base_dir && *base_dir ? cwk_path_join(base_dir, rel, path, sizeof path) : (size_t)snprintf(path, sizeof path, "%s", rel);
        if (pl >= sizeof path) {
            res = gfxhost__fail(GFXHOST_E_LIMIT, call, "line %u: replace path too long", lines[i].line_no);
            goto fail_rules;
        }
        uint64_t bl = 0;
        void *buf = files->read ? files->read(files->ctx, path, &bl) : NULL;
        if (!buf) {
            res = gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "line %u: can't read replace file %s", lines[i].line_no, path);
            goto fail_rules;
        }
        char *copy = bl <= 0xFFFFFFFFu ? malloc(bl + 1) : NULL;
        if (copy) memcpy(copy, buf, bl), copy[bl] = 0;
        if (files->free_fn) files->free_fn(files->ctx, buf);
        if (!copy) {
            res = gfxhost__fail(bl > 0xFFFFFFFFu ? GFXHOST_E_LIMIT : GFXHOST_E_NO_MEMORY, call, "line %u: replace file %s (%llu bytes)",
                              lines[i].line_no, path, (unsigned long long)bl);
            goto fail_rules;
        }
        rules[i].replace = copy;
        rules[i].replace_len = (uint32_t)bl;
    }
    free(lines);
    out->rules = rules;
    out->count = n;
    return gfxhost__ok(GFXHOST_OK);
fail_rules:
    for (uint32_t i = 0; i < n; i++) free((char *)rules[i].replace);
    free(rules);
fail:
    for (uint32_t i = 0; i < n; i++) free(lines[i].note);
    free(block);
    free(lines);
    out->hash_version = GFXHOST_HASH_V1;
    return res;
}

GfxhostResult gfxhost_util_rules_load(const GfxhostUtilFiles *files, const char *path, GfxhostUtilRules *out) {
    static const char *call = "gfxhost_util_rules_load";
    if (!files || !path || !out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", !files ? "files" : !path ? "path" : "out");
    if (files->size < sizeof *files) return gfxhost__fail(GFXHOST_E_INVALID, call, "files->size %u too small", files->size);
    if (out->size < sizeof *out) return gfxhost__fail(GFXHOST_E_INVALID, call, "out->size %u too small", out->size);
    uint64_t len = 0;
    void *buf = files->read ? files->read(files->ctx, path, &len) : NULL;
    if (!buf) return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "can't read %s", path);
    char dir[2048];
    size_t dl = 0;
    cwk_path_get_dirname(path, &dl);
    if (dl >= sizeof dir) dl = 0;
    memcpy(dir, path, dl);
    dir[dl] = 0;
    GfxhostResult r = gfxhost_util_rules_parse(files, dl ? dir : ".", buf, len, out);
    if (files->free_fn) files->free_fn(files->ctx, buf);
    return r;
}
