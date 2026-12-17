// sys-host: data mods (include/syshost_mods.h, CONTRACTS 4.12): the mods folder scan, the mod.toml manifest
// (format 1, a strict TOML subset parsed here), the state file (load order, switches, grants, options) and the RomFS
// layers for syshost_romfs_open. File reads and the state file's writes only: no instance, no Horizon calls.
// Folder layouts and the first-wins order follow Ryujinx ModLoader and Power Moon Recomp mods.c (both MIT; nothing
// copied); manifest key names follow the N64Recomp mod tool (MIT).
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#include "syshost_mods.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "internal.h"
#include "settings_desc.h"
#include "nxglue_debug.h"

#define API_HOST_DEFAULT 1u

// ---------------------------------------------------------------- strings: one arena per scan
typedef struct Chunk { struct Chunk *next; size_t used, cap; char data[]; } Chunk;
typedef struct { Chunk *head; bool oom; } Arena;
static char *a_alloc(Arena *a, size_t n) {
    if (!a->head || a->head->cap - a->head->used < n) {
        size_t cap = n > 16384 ? n : 16384;
        Chunk *c = malloc(sizeof *c + cap);
        if (!c) { a->oom = true; return NULL; }
        c->next = a->head, c->used = 0, c->cap = cap, a->head = c;
    }
    char *p = a->head->data + a->head->used;
    a->head->used += n;
    return p;
}
static char *a_dupn(Arena *a, const char *s, size_t n) {
    char *p = a_alloc(a, n + 1);
    if (p) memcpy(p, s, n), p[n] = 0;
    return p;
}
static char *a_dup(Arena *a, const char *s) { return a_dupn(a, s ? s : "", s ? strlen(s) : 0); }
static char *a_fmt(Arena *a, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return a_dup(a, buf);
}
static void a_free(Arena *a) {
    for (Chunk *c = a->head, *n; c; c = n) n = c->next, free(c);
    a->head = NULL;
}

static uint64_t fnv64(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}
#define FNV_BASIS 0xCBF29CE484222325ull

// ---------------------------------------------------------------- manifest: the TOML subset (docs/MODDING.md s3)
enum { V_STR, V_INT, V_BOOL, V_ARR };
typedef struct { const char *key, *val; int type; uint32_t line; } Kv;   // val: decoded; arrays: items joined by '\n'
typedef struct { const char *kind; bool array; uint32_t line; Kv *kv; uint32_t n, cap; } Tab;   // kind "": the top
typedef struct {
    Tab *tabs;
    uint32_t n, cap;
    char err[200];           // the first error ("line 3: ..."), "" none
    char warn[2048];         // warnings, one per line
    uint32_t n_warn;
} Manifest;

static void m_err(Manifest *m, uint32_t line, const char *fmt, ...) {
    if (m->err[0]) return;
    int k = snprintf(m->err, sizeof m->err, "line %u: ", line);
    va_list ap;
    va_start(ap, fmt);
    if (k > 0 && (size_t)k < sizeof m->err) vsnprintf(m->err + k, sizeof m->err - (size_t)k, fmt, ap);
    va_end(ap);
}
static void m_warn(Manifest *m, uint32_t line, const char *fmt, ...) {
    size_t k = strlen(m->warn);
    m->n_warn++;
    if (k + 8 >= sizeof m->warn) return;
    int w = snprintf(m->warn + k, sizeof m->warn - k, "%sline %u: ", k ? "\n" : "", line);
    if (w < 0) return;
    k += (size_t)w;
    va_list ap;
    va_start(ap, fmt);
    if (k < sizeof m->warn) vsnprintf(m->warn + k, sizeof m->warn - k, fmt, ap);
    va_end(ap);
}
static Tab *m_tab(Manifest *m, Arena *a, const char *kind, bool array, uint32_t line) {
    if (m->n == m->cap) {
        uint32_t c = m->cap ? m->cap * 2 : 8;
        Tab *t = realloc(m->tabs, sizeof *t * c);
        if (!t) { a->oom = true; return NULL; }
        m->tabs = t, m->cap = c;
    }
    Tab *t = &m->tabs[m->n++];
    *t = (Tab){.kind = a_dup(a, kind), .array = array, .line = line};
    return t;
}
static void m_free(Manifest *m) {
    for (uint32_t i = 0; i < m->n; i++) free(m->tabs[i].kv);
    free(m->tabs);
    m->tabs = NULL, m->n = m->cap = 0;
}
static const Kv *tab_get(const Tab *t, const char *key) {
    for (uint32_t i = 0; t && i < t->n; i++) if (!strcmp(t->kv[i].key, key)) return &t->kv[i];
    return NULL;
}

static bool utf8_ok(const uint8_t *s, size_t n) {
    for (size_t i = 0; i < n;) {
        uint8_t c = s[i];
        size_t k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!k || i + k > n || (k == 2 && c < 0xC2) || (k == 4 && c > 0xF4)) return false;
        for (size_t j = 1; j < k; j++) if ((s[i + j] & 0xC0) != 0x80) return false;
        i += k;
    }
    return true;
}
static size_t put_utf8(char *o, uint32_t cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6), o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | cp >> 12), o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | cp >> 18), o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)), o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}
// a basic string at *p (on the opening quote) into out (at most n - 1 bytes); false: bad
static bool p_string(const char **p, char *out, size_t n) {
    const char *s = *p + 1;
    size_t k = 0;
    for (;;) {
        char c = *s++;
        if (!c || c == '\n' || c == '\r') return false;
        if (c == '"') break;
        if (c == '\\') {
            char e = *s++;
            char u[4];
            size_t ul = 1;
            if (e == '"') u[0] = '"';
            else if (e == '\\') u[0] = '\\';
            else if (e == 'n') u[0] = '\n';
            else if (e == 't') u[0] = '\t';
            else if (e == 'u') {
                uint32_t cp = 0;
                for (int i = 0; i < 4; i++) {
                    char h = *s++;
                    if (!isxdigit((unsigned char)h)) return false;
                    cp = cp * 16 + (uint32_t)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                }
                if ((cp >= 0xD800 && cp <= 0xDFFF) || !cp) return false;
                ul = put_utf8(u, cp);
            } else {
                return false;
            }
            if (k + ul >= n) return false;
            memcpy(out + k, u, ul), k += ul;
            continue;
        }
        if ((unsigned char)c < 0x20 && c != '\t') return false;
        if (k + 1 >= n) return false;
        out[k++] = c;
    }
    out[k] = 0;
    *p = s;
    return true;
}
// an integer at *p: decimal or 0x hex, '_' between digits; into out as decimal text
static bool p_int(const char **p, char *out, size_t n) {
    const char *s = *p;
    bool neg = false;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    bool hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    if (hex) s += 2;
    unsigned long long v = 0;
    int digits = 0;
    char prev = 0;
    for (;; s++) {
        char c = *s;
        if (c == '_') { if (!digits || prev == '_') return false; prev = c; continue; }
        int d = isdigit((unsigned char)c) ? c - '0' : hex && isxdigit((unsigned char)c) ? tolower((unsigned char)c) - 'a' + 10 : -1;
        if (d < 0) break;
        unsigned long long nv = v * (hex ? 16u : 10u) + (unsigned)d;
        if (nv / (hex ? 16u : 10u) != v) return false;   // overflow
        v = nv, digits++, prev = c;
    }
    if (!digits || prev == '_' || (neg && v > 0x8000000000000000ull) || (!neg && v > 0x7FFFFFFFFFFFFFFFull)) return false;
    if (neg) snprintf(out, n, "-%llu", v);
    else snprintf(out, n, "%llu", v);
    *p = s;
    return true;
}
static const char *skip_ws(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }
static bool at_end(const char *s) { s = skip_ws(s); return !*s || *s == '#' || *s == '\r' || *s == '\n'; }

// one value at *p; out: decoded text
static int p_value(const char **p, char *out, size_t n, bool *ok) {
    const char *s = *p;
    *ok = false;
    if (*s == '"') {
        if (!p_string(&s, out, n)) return V_STR;
        *p = s, *ok = true;
        return V_STR;
    }
    if (!strncmp(s, "true", 4) || !strncmp(s, "false", 5)) {
        size_t l = s[0] == 't' ? 4 : 5;
        if (isalnum((unsigned char)s[l]) || s[l] == '_') return V_BOOL;
        snprintf(out, n, "%.*s", (int)l, s);
        *p = s + l, *ok = true;
        return V_BOOL;
    }
    if (*s == '[') {
        size_t k = 0;
        out[0] = 0;
        s = skip_ws(s + 1);
        int kind = -1;
        while (*s != ']') {
            char item[1024];
            bool iok;
            int t = p_value(&s, item, sizeof item, &iok);
            if (!iok || t == V_ARR || t == V_BOOL || (kind >= 0 && t != kind)) return V_ARR;   // strings or ints, one kind
            kind = t;
            size_t il = strlen(item);
            if (k + il + 2 >= n) return V_ARR;
            if (k) out[k++] = '\n';
            memcpy(out + k, item, il + 1), k += il;
            s = skip_ws(s);
            if (*s == ',') s = skip_ws(s + 1);
            else if (*s != ']') return V_ARR;
        }
        *p = s + 1, *ok = true;
        return V_ARR;
    }
    if (*s == '+' || *s == '-' || isdigit((unsigned char)*s)) {
        if (!p_int(&s, out, n)) return V_INT;
        if (isalnum((unsigned char)*s) || *s == '.' || *s == ':') return V_INT;   // (floats, dates: not in the subset)
        *p = s, *ok = true;
        return V_INT;
    }
    return V_STR;
}

static bool bare_ch(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

// Parse text (n bytes) into m. Errors stop at the first (m->err).
static void m_parse(Manifest *m, Arena *a, const char *text, size_t n) {
    if (n > SYSHOST_MODS_MANIFEST_MAX) { m_err(m, 0, "mod.toml is over %u bytes", SYSHOST_MODS_MANIFEST_MAX); return; }
    if (!utf8_ok((const uint8_t *)text, n) || memchr(text, 0, n)) { m_err(m, 0, "mod.toml is not UTF-8 text"); return; }
    char *buf = malloc(n + 1);
    if (!buf) { a->oom = true; return; }
    memcpy(buf, text, n), buf[n] = 0;
    Tab *cur = m_tab(m, a, "", false, 0);
    uint32_t line = 0;
    for (char *s = buf, *next; cur && s && *s && !m->err[0]; s = next) {
        line++;
        char *nl = strchr(s, '\n');
        next = nl ? nl + 1 : NULL;
        if (nl) *nl = 0;
        const char *p = skip_ws(s);
        if (at_end(p)) continue;
        if (*p == '[') {
            bool arr = p[1] == '[';
            p += arr ? 2 : 1;
            p = skip_ws(p);
            const char *k0 = p;
            while (bare_ch(*p) || *p == '.') p++;
            size_t kl = (size_t)(p - k0);
            p = skip_ws(p);
            bool bad = !kl || k0[0] == '.' || k0[kl - 1] == '.' || kl >= 128;
            for (size_t i = 0; !bad && i + 1 < kl; i++) bad = k0[i] == '.' && k0[i + 1] == '.';
            if (bad) { m_err(m, line, "bad table name"); break; }
            if (*p++ != ']' || (arr && *p++ != ']') || !at_end(p)) { m_err(m, line, "bad table header"); break; }
            char kind[128];
            snprintf(kind, sizeof kind, "%.*s", (int)kl, k0);
            if (!arr)
                for (uint32_t i = 0; i < m->n; i++)
                    if (!strcmp(m->tabs[i].kind, kind)) { m_err(m, line, "table [%s] defined twice", kind); break; }
            if (m->err[0]) break;
            for (uint32_t i = 0; i < m->n; i++)
                if (!strcmp(m->tabs[i].kind, kind) && m->tabs[i].array != arr) { m_err(m, line, "[%s] is both a table and an array of tables", kind); break; }
            if (m->err[0]) break;
            cur = m_tab(m, a, kind, arr, line);
            continue;
        }
        const char *k0 = p;
        while (bare_ch(*p)) p++;
        size_t kl = (size_t)(p - k0);
        if (*p == '.') { m_err(m, line, "dotted keys are not supported"); break; }
        if (*p == '"') { m_err(m, line, "quoted keys are not supported"); break; }
        p = skip_ws(p);
        if (!kl || *p != '=') { m_err(m, line, "expected key = value"); break; }
        p = skip_ws(p + 1);
        char key[128];
        if (kl >= sizeof key) { m_err(m, line, "key too long"); break; }
        snprintf(key, sizeof key, "%.*s", (int)kl, k0);
        if (tab_get(cur, key)) { m_err(m, line, "duplicate key '%s'", key); break; }
        char val[SYSHOST_MODS_MANIFEST_MAX > 8192 ? 8192 : SYSHOST_MODS_MANIFEST_MAX];
        bool ok;
        if (!strncmp(p, "\"\"\"", 3) || *p == '\'') { m_err(m, line, "only basic one-line strings are supported"); break; }
        if (*p == '{') { m_err(m, line, "inline tables are not supported"); break; }
        int t = p_value(&p, val, sizeof val, &ok);
        if (!ok || !at_end(p)) { m_err(m, line, "bad value for '%s'", key); break; }
        if (cur->n == cur->cap) {
            uint32_t c = cur->cap ? cur->cap * 2 : 8;
            Kv *kv = realloc(cur->kv, sizeof *kv * c);
            if (!kv) { a->oom = true; break; }
            cur->kv = kv, cur->cap = c;
        }
        cur->kv[cur->n++] = (Kv){a_dup(a, key), a_dup(a, val), t, line};
    }
    free(buf);
}

// ---------------------------------------------------------------- the scan's records
typedef struct {
    SyshostMod pub;
    char *idbuf;                   // the id (arena)
    Manifest man;
    bool has_manifest, has_romfs_files, ghost;
    uint32_t unsafe;               // unsafe entries seen counting its files
    uint32_t want_on;              // the state file's switch (1 for new mods)
    int32_t state_pos;             // its place in the state file's [order] (-1: new)
    SyshostRomfsAlias *aliases;    // from [[romfs.alias]]
} Mod;

typedef struct { char *id, *key, *val; } Opt;   // [option.<id>] key = value
typedef struct { char *id, *perm, *val; } Grant;  // [grant.<id>] perm = <version>:<hash>

struct SyshostMods {
    Arena a;
    Mod *mods;                     // load order
    uint32_t n, cap;
    uint32_t tier, tier_saved;     // the tier used; the state file's (SYSHOST_MODS_PROFILE: none)
    uint32_t features;             // SYSHOST_MODS_F_* read at the scan (profile [hos] mod_mem_watch, mod_hooks)
    char *state_file;
    bool scanned;                  // the mods folder was read (m->mods is the list): state_write may rewrite the file
    Opt *opts;
    uint32_t nopts, capopts;
    Grant *grants;
    uint32_t ngrants, capgrants;
    SyshostRomfsLayer *layers;
    uint32_t *layer_mod;
    uint32_t nlayers;
    uint32_t changed;
    uint32_t total_files;
    void *page;                    // the Mods page list (syshost_mods_settings; arena)
};

static const char *const status_names[] = {"OK", "OFF", "OTHER_GAME", "WRONG_BUILD", "API_TOO_NEW", "BAD_MANIFEST",
                                           "MISSING_DEP", "MOD_CONFLICT", "NEEDS_TIER", "NEEDS_GRANT", "NEEDS_REGEN",
                                           "CODE_ONLY", "TOO_BIG", "UNSAFE_PATH", "FAILED"};
const char *syshost_mods_status_name(uint32_t st) {
    return st < sizeof status_names / sizeof *status_names ? status_names[st] : "?";
}
int syshost_mods_tier_parse(const char *s) {
    if (!s) return -1;
    if (!strcmp(s, "off") || !strcmp(s, "0")) return (int)SYSHOST_MODS_OFF;
    if (!strcmp(s, "data") || !strcmp(s, "1")) return (int)SYSHOST_MODS_DATA;
    if (!strcmp(s, "full") || !strcmp(s, "2")) return (int)SYSHOST_MODS_FULL;
    return -1;
}
static const char *tier_word(uint32_t t) { return t == SYSHOST_MODS_OFF ? "off" : t == SYSHOST_MODS_FULL ? "full" : "data"; }

// A setting through the environment (the port alias first: the caller's prefix, else the profile's [port] prefix;
// then the library name; port name wins), then the port profile's [hos] value (as sysdata.c reads its own).
static const char *syshost__setting_pfx(const char *prefix, const char *name) {
    if (nxglue_debug_is_key(name)) return nxglue_debug_key(name);   // (a library constant: its developer list id alone, no port alias, no profile value)
    int nx = !strncmp(name, "NXGLUE_", 7);   // (name: SYSHOST_<X>, or NXGLUE_<X>: a player setting, no port alias)
    const char *v, *x = name + (nx ? 7 : 8);
    if (!prefix || !*prefix) prefix = syshost__profile_prefix();
    if (!nx && prefix && *prefix) {
        char alias[96];
        snprintf(alias, sizeof alias, "%s_%s", prefix, x);
        if ((v = getenv(alias))) return v;
    }
    if ((v = getenv(name))) return v;
    return syshost__profile_get(x);
}

// ---------------------------------------------------------------- the state file (mods-state.ini)
static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
    size_t k = 0;
    while (s[k] == ' ' || s[k] == '\t') k++;
    if (k) memmove(s, s + k, n - k + 1);
}
typedef struct { char *id; bool on; } OrderRow;
static bool push_opt(SyshostMods *m, const char *id, const char *key, const char *val) {
    for (uint32_t i = 0; i < m->nopts; i++)
        if (!strcmp(m->opts[i].id, id) && !strcmp(m->opts[i].key, key)) { m->opts[i].val = a_dup(&m->a, val); return !m->a.oom; }
    if (m->nopts == m->capopts) {
        uint32_t c = m->capopts ? m->capopts * 2 : 16;
        Opt *o = realloc(m->opts, sizeof *o * c);
        if (!o) return false;
        m->opts = o, m->capopts = c;
    }
    m->opts[m->nopts++] = (Opt){a_dup(&m->a, id), a_dup(&m->a, key), a_dup(&m->a, val)};
    return !m->a.oom;
}
static bool push_grant(SyshostMods *m, const char *id, const char *perm, const char *val) {
    for (uint32_t i = 0; i < m->ngrants; i++)
        if (!strcmp(m->grants[i].id, id) && !strcmp(m->grants[i].perm, perm)) { m->grants[i].val = a_dup(&m->a, val); return !m->a.oom; }
    if (m->ngrants == m->capgrants) {
        uint32_t c = m->capgrants ? m->capgrants * 2 : 16;
        Grant *g = realloc(m->grants, sizeof *g * c);
        if (!g) return false;
        m->grants = g, m->capgrants = c;
    }
    m->grants[m->ngrants++] = (Grant){a_dup(&m->a, id), a_dup(&m->a, perm), a_dup(&m->a, val)};
    return !m->a.oom;
}
static OrderRow *state_read(SyshostMods *m, uint32_t *n_order) {
    *n_order = 0;
    if (!m->state_file) return NULL;
    FILE *f = fopen(m->state_file, "rb");
    if (!f) return NULL;
    OrderRow *order = NULL;
    uint32_t cap = 0;
    char line[2048], sect[160] = "";
    while (fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        trim(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            char *e = strchr(line, ']');
            if (e) *e = 0;
            if (strlen(line + 1) >= sizeof sect) { sect[0] = 0; continue; }
            memcpy(sect, line + 1, strlen(line + 1) + 1);
            trim(sect);
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        trim(k), trim(v);
        if (!strcmp(sect, "mods")) {
            if (!strcmp(k, "tier") && syshost_mods_tier_parse(v) >= 0) m->tier_saved = (uint32_t)syshost_mods_tier_parse(v);
        } else if (!strcmp(sect, "order")) {
            bool dup = false;
            for (uint32_t i = 0; i < *n_order; i++) dup = dup || !strcmp(order[i].id, k);
            if (dup) continue;
            if (*n_order == cap) {
                cap = cap ? cap * 2 : 32;
                OrderRow *o = realloc(order, sizeof *o * cap);
                if (!o) break;
                order = o;
            }
            order[(*n_order)++] = (OrderRow){a_dup(&m->a, k), strcmp(v, "off") != 0 && strcmp(v, "0") != 0};
        } else if (!strncmp(sect, "grant.", 6) && sect[6]) {
            push_grant(m, sect + 6, k, v);
        } else if (!strncmp(sect, "option.", 7) && sect[7]) {
            push_opt(m, sect + 7, k, v);
        }
    }
    fclose(f);
    return order;
}
static void put_val(FILE *f, const char *v) {   // (one line: newlines become spaces)
    for (; *v; v++) fputc(*v == '\n' || *v == '\r' ? ' ' : *v, f);
}
static int state_write(SyshostMods *m) {
    m->changed = 1;
    if (!m->state_file) return 0;
    char tmp[4200];
    snprintf(tmp, sizeof tmp, "%s.tmp", m->state_file);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    fprintf(f, "# mods-state.ini: the Mods page's choices (sys-host CONTRACTS 4.12); top of [order] wins a file\n");
    if (m->tier_saved != SYSHOST_MODS_PROFILE) fprintf(f, "[mods]\ntier = %s\n", tier_word(m->tier_saved));
    fprintf(f, "[order]\n");
    for (uint32_t i = 0; i < m->n; i++) fprintf(f, "%s = %s\n", m->mods[i].pub.id, m->mods[i].pub.on ? "on" : "off");
    for (uint32_t i = 0; i < m->n; i++) {
        bool hdr = false;
        for (uint32_t g = 0; g < m->ngrants; g++) {
            if (strcmp(m->grants[g].id, m->mods[i].pub.id)) continue;
            if (!hdr) fprintf(f, "[grant.%s]\n", m->mods[i].pub.id), hdr = true;
            fprintf(f, "%s = ", m->grants[g].perm), put_val(f, m->grants[g].val), fputc('\n', f);
        }
        hdr = false;
        for (uint32_t o = 0; o < m->nopts; o++) {
            if (strcmp(m->opts[o].id, m->mods[i].pub.id)) continue;
            if (!hdr) fprintf(f, "[option.%s]\n", m->mods[i].pub.id), hdr = true;
            fprintf(f, "%s = ", m->opts[o].key), put_val(f, m->opts[o].val), fputc('\n', f);
        }
    }
    bool bad = ferror(f) != 0;
    if (fclose(f) != 0 || bad) { remove(tmp); return -1; }
#ifdef _WIN32
    remove(m->state_file);
#endif
    if (rename(tmp, m->state_file) != 0) { remove(tmp); return -1; }
    return 0;
}

// set_tier on an instance that never scanned (opened with the tier off, or the state file said off): m->mods holds
// nothing, so the state file is rewritten line by line with only its [mods] tier changed - load order, off
// switches, grants and options stay (review F10, 11-21).
static int state_patch_tier(SyshostMods *m) {
    m->changed = 1;
    if (!m->state_file) return 0;
    char tmp[4200];
    snprintf(tmp, sizeof tmp, "%s.tmp", m->state_file);
    FILE *in = fopen(m->state_file, "rb");
    FILE *f = fopen(tmp, "wb");
    if (!f) { if (in) fclose(in); return -1; }
    bool done = false, in_mods = false;
    char line[2048];
    if (!in) fprintf(f, "# mods-state.ini: the Mods page's choices (sys-host CONTRACTS 4.12); top of [order] wins a file\n");
    while (in && fgets(line, sizeof line, in)) {
        char t[2048];
        snprintf(t, sizeof t, "%s", line);
        char *nl = strchr(t, '\n');
        if (nl) *nl = 0;
        trim(t);
        if (t[0] == '[') {
            char *e = strchr(t, ']');
            if (e) *e = 0;
            char *s = t + 1;
            trim(s);
            in_mods = !strcmp(s, "mods");
            if (!done) {
                if (m->tier_saved != SYSHOST_MODS_PROFILE) fprintf(f, "[mods]\ntier = %s\n", tier_word(m->tier_saved));
                done = true;
            }
            if (in_mods) continue;
        } else if (in_mods) continue;   // (the old [mods] rows: tier is the only one)
        fputs(line, f);
        if (!strchr(line, '\n')) fputc('\n', f);
    }
    if (!done && m->tier_saved != SYSHOST_MODS_PROFILE) fprintf(f, "[mods]\ntier = %s\n", tier_word(m->tier_saved));
    if (!in) fprintf(f, "[order]\n");
    bool bad = ferror(f) != 0 || (in && ferror(in));
    if (in) fclose(in);
    if (fclose(f) != 0 || bad) { remove(tmp); return -1; }
#ifdef _WIN32
    remove(m->state_file);
#endif
    if (rename(tmp, m->state_file) != 0) { remove(tmp); return -1; }
    return 0;
}

// ---------------------------------------------------------------- the folder walk
static char *path_join(Arena *a, const char *x, const char *y) { return a_fmt(a, "%s/%s", x, y); }
static bool is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static bool is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }
// a/b into out; false (out "") when it does not fit
static bool pj(char *out, size_t n, const char *a, const char *b) {
    int k = snprintf(out, n, "%s/%s", a, b);
    if (k < 0 || (size_t)k >= n) { out[0] = 0; return false; }
    return true;
}
static bool hex16(const char *s) {
    if (strlen(s) != 16) return false;
    for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)s[i])) return false;
    return true;
}

// count the regular files under a romfs/ folder (the scan's limits); unsafe: names the merge will skip
static void count_files(const char *dir, int depth, size_t rel_len, uint32_t *files, uint32_t *unsafe, bool *over) {
    if (depth > (int)SYSHOST_MODS_DEPTH_MAX) { *over = true; return; }
    DIR *dh = opendir(dir);
    if (!dh) return;
    struct dirent *e;
    while ((e = readdir(dh)) && !*over) {
        if (e->d_name[0] == '.') continue;
        size_t nl = strlen(e->d_name);
        if (nl > 255 || strchr(e->d_name, '\\') || rel_len + 1 + nl >= SYSHOST_MODS_PATH_MAX) { (*unsafe)++; continue; }
        char p[4096];
        if ((size_t)snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= sizeof p) { (*unsafe)++; continue; }
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) count_files(p, depth + 1, rel_len + 1 + nl, files, unsafe, over);
        else if (S_ISREG(st.st_mode)) {
            if (nl > 13 && !strcmp(e->d_name + nl - 13, ".nxmod-delete")) { (*unsafe)++; continue; }
            if (++*files > SYSHOST_MODS_FILES_PER_MOD) *over = true;
        }
    }
    closedir(dh);
}

static Mod *new_mod(SyshostMods *m) {
    if (m->n == m->cap) {
        uint32_t c = m->cap ? m->cap * 2 : 16;
        Mod *n = realloc(m->mods, sizeof *n * c);
        if (!n) { m->a.oom = true; return NULL; }
        m->mods = n, m->cap = c;
    }
    Mod *d = &m->mods[m->n++];
    memset(d, 0, sizeof *d);
    d->pub.size = sizeof d->pub;
    d->state_pos = -1;
    d->want_on = 1;
    const char *e = "";
    d->pub.id = d->pub.name = d->pub.version = d->pub.authors = d->pub.description = d->pub.why = e;
    d->pub.warnings = d->pub.title = e;
    return d;
}

static void id_from_folder(char *out, size_t n, const char *name) {
    size_t k = 0;
    for (const char *s = name; *s && k + 1 < n && k < 64; s++) {
        unsigned char c = (unsigned char)*s;
        c = (unsigned char)tolower(c);
        out[k++] = (isalnum(c) && c < 0x80) || c == '.' || c == '_' || c == '-' ? (char)c : '-';
    }
    out[k] = 0;
    if (!k) snprintf(out, n, "mod");
}
static bool id_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 64) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

// dotted integers: <0, 0, >0
static int ver_cmp(const char *a, const char *b) {
    while (*a || *b) {
        unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        while (*a && *a != '.') a++;
        while (*b && *b != '.') b++;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

static void set_status(SyshostMods *m, Mod *d, uint32_t st, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    d->pub.status = st;
    d->pub.why = a_dup(&m->a, buf);
}

static const char *const top_keys[] = {"api", "id", "name", "version", "authors", "description", "title", "build",
                                       "priority", "requires", "conflicts", "permissions", "saves", NULL};
typedef struct { const char *kind; const char *const keys[10]; } KindKeys;
static const KindKeys kinds[] = {
    {"romfs.alias", {"path", "from", NULL}},
    {"option", {"key", "type", "choices", "default", "live", "name", "description", NULL}},
    {"watch", {"at", "size", "on_change", "text", "if_option", NULL}},
    {"hud", {"text", "anchor", "if_option", NULL}},
    {"hook", {"at", "when", "action", "text", "if_option", "priority", "value", "bytes", "option", NULL}},
};
static const KindKeys *kind_of(const char *k) {
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) if (!strcmp(kinds[i].kind, k)) return &kinds[i];
    return NULL;
}
static bool in_list(const char *const *l, const char *k) {
    for (; *l; l++) if (!strcmp(*l, k)) return true;
    return false;
}
static uint32_t table_n(const Manifest *mf, const char *kind) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < mf->n; i++) c += !strcmp(mf->tabs[i].kind, kind);
    return c;
}
static const Tab *table_at(const Manifest *mf, const char *kind, uint32_t j) {
    for (uint32_t i = 0; i < mf->n; i++)
        if (!strcmp(mf->tabs[i].kind, kind) && !j--) return &mf->tabs[i];
    return NULL;
}
static bool want_type(Manifest *mf, const Kv *kv, int type) {
    if (!kv || kv->type == type) return true;
    static const char *const tn[] = {"a string", "an integer", "true or false", "an array"};
    m_err(mf, kv->line, "'%s' must be %s", kv->key, tn[type]);
    return false;
}
static bool want_str_list(Manifest *mf, const Kv *kv) {
    if (!kv) return true;
    if (kv->type != V_ARR) { m_err(mf, kv->line, "'%s' must be an array of strings", kv->key); return false; }
    // (an int array decodes to digits; a string array may hold digits too, so only reject a mixed / bad one at parse)
    return true;
}

// Read and check a mod's mod.toml; fills d's public fields. false: BAD_MANIFEST (status set)
static bool read_manifest(SyshostMods *m, Mod *d, const char *path, const SyshostModsScan *s, uint32_t api_host) {
    FILE *f = fopen(path, "rb");
    if (!f) return true;
    d->has_manifest = true;
    char *text = malloc(SYSHOST_MODS_MANIFEST_MAX + 1);
    if (!text) { fclose(f); m->a.oom = true; return false; }
    size_t n = fread(text, 1, SYSHOST_MODS_MANIFEST_MAX + 1, f);
    fclose(f);
    d->pub.manifest_hash = fnv64(FNV_BASIS, text, n);
    if (!d->pub.manifest_hash) d->pub.manifest_hash = 1;
    Manifest *mf = &d->man;
    m_parse(mf, &m->a, text, n);
    free(text);
    const Tab *top = mf->n ? &mf->tabs[0] : NULL;
    for (uint32_t i = 0; top && i < top->n && !mf->err[0]; i++)
        if (!in_list(top_keys, top->kv[i].key)) m_warn(mf, top->kv[i].line, "unknown key '%s'", top->kv[i].key);
    for (uint32_t t = 1; t < mf->n && !mf->err[0]; t++) {
        const Tab *tb = &mf->tabs[t];
        const KindKeys *kk = kind_of(tb->kind);
        if (!kk) {
            bool later = !strcmp(tb->kind, "texture") || !strcmp(tb->kind, "shader");
            m_warn(mf, tb->line, later ? "[[%s]] needs a newer host" : "unknown table [%s]", tb->kind);
            continue;
        }
        if (!tb->array) { m_err(mf, tb->line, "[%s] must be an array of tables ([[%s]])", tb->kind, tb->kind); break; }
        for (uint32_t i = 0; i < tb->n; i++)
            if (!in_list(kk->keys, tb->kv[i].key)) m_warn(mf, tb->kv[i].line, "unknown key '%s' in [[%s]]", tb->kv[i].key, tb->kind);
    }
    const Kv *api = tab_get(top, "api"), *id = tab_get(top, "id"), *name = tab_get(top, "name"), *ver = tab_get(top, "version");
    const Kv *authors = tab_get(top, "authors"), *desc = tab_get(top, "description"), *title = tab_get(top, "title");
    const Kv *build = tab_get(top, "build"), *prio = tab_get(top, "priority"), *req = tab_get(top, "requires");
    const Kv *conf = tab_get(top, "conflicts"), *perms = tab_get(top, "permissions"), *saves = tab_get(top, "saves");
    if (!mf->err[0]) {
        want_type(mf, api, V_INT), want_type(mf, id, V_STR), want_type(mf, name, V_STR), want_type(mf, ver, V_STR);
        want_str_list(mf, authors), want_type(mf, desc, V_STR), want_type(mf, title, V_STR), want_type(mf, build, V_STR);
        want_type(mf, prio, V_INT), want_str_list(mf, req), want_str_list(mf, conf), want_str_list(mf, perms);
        want_type(mf, saves, V_STR);
    }
    if (!mf->err[0] && id && !id_ok(id->val)) m_err(mf, id->line, "id must be 1-64 of a-z 0-9 . _ -");
    if (!mf->err[0] && title && !hex16(title->val)) m_err(mf, title->line, "title must be 16 hex digits");
    if (!mf->err[0] && build) {
        size_t bl = strlen(build->val);
        bool hex = bl >= 16 && bl <= 64;
        for (size_t i = 0; hex && i < bl; i++) hex = isxdigit((unsigned char)build->val[i]) != 0;
        if (!hex) m_err(mf, build->line, "build must be 16 to 64 hex digits");
    }
    if (!mf->err[0] && saves && strcmp(saves->val, "shared") && strcmp(saves->val, "own")) m_err(mf, saves->line, "saves must be \"shared\" or \"own\"");
    uint32_t pw = 0;
    if (!mf->err[0] && perms && perms->val[0]) {
        const char *p = perms->val;
        while (*p) {
            size_t l = strcspn(p, "\n");
            if (l == 9 && !strncmp(p, "mem_write", 9)) pw |= SYSHOST_MOD_PERM_MEM_WRITE;
            else if (l == 5 && !strncmp(p, "hooks", 5)) pw |= SYSHOST_MOD_PERM_HOOKS;
            else if (l == 13 && !strncmp(p, "hook_override", 13)) pw |= SYSHOST_MOD_PERM_HOOK_OVERRIDE;
            else { m_err(mf, perms->line, "unknown permission '%.*s'", (int)l, p); break; }
            p += l;
            if (*p) p++;
        }
    }
    // the tables' own required keys and types
    for (uint32_t j = 0, na = table_n(mf, "romfs.alias"); j < na && !mf->err[0]; j++) {
        const Tab *t = table_at(mf, "romfs.alias", j);
        const Kv *pa = tab_get(t, "path"), *fr = tab_get(t, "from");
        if (!pa || !fr) m_err(mf, t->line, "[[romfs.alias]] needs path and from");
        else want_type(mf, pa, V_STR), want_type(mf, fr, V_STR);
    }
    for (uint32_t j = 0, no = table_n(mf, "option"); j < no && !mf->err[0]; j++) {
        const Tab *t = table_at(mf, "option", j);
        const Kv *k = tab_get(t, "key"), *ty = tab_get(t, "type");
        if (!k || k->type != V_STR || !k->val[0]) { m_err(mf, t->line, "[[option]] needs a key string"); break; }
        for (uint32_t i = 0; i < j; i++)
            if (!strcmp(tab_get(table_at(mf, "option", i), "key")->val, k->val)) m_err(mf, k->line, "option '%s' defined twice", k->val);
        if (ty && (ty->type != V_STR || (strcmp(ty->val, "bool") && strcmp(ty->val, "choice") && strcmp(ty->val, "int"))))
            m_err(mf, ty->line, "option type must be bool, choice or int");
    }
    uint32_t addr_tables = table_n(mf, "watch") + table_n(mf, "hud") + table_n(mf, "hook");
    if (!mf->err[0] && addr_tables && !build) m_err(mf, mf->n > 1 ? mf->tabs[1].line : 0, "build is required with [[watch]], [[hud]] or [[hook]]");
    if (!mf->err[0] && table_n(mf, "hook") && !(pw & SYSHOST_MOD_PERM_HOOKS)) m_err(mf, table_at(mf, "hook", 0)->line, "[[hook]] needs permissions = [\"hooks\"]");

    d->pub.warnings = a_dup(&m->a, mf->warn);
    d->pub.n_warnings = mf->n_warn;
    if (mf->err[0]) { set_status(m, d, SYSHOST_MOD_ST_BAD_MANIFEST, "mod.toml %s", mf->err); return false; }
    if (id) d->pub.id = a_dup(&m->a, id->val);
    if (name) d->pub.name = a_dup(&m->a, name->val);
    if (ver) d->pub.version = a_dup(&m->a, ver->val);
    if (desc) d->pub.description = a_dup(&m->a, desc->val);
    if (authors) {
        char *s2 = a_dup(&m->a, authors->val);
        for (char *c = s2; c && *c; c++) if (*c == '\n') *c = ',';
        d->pub.authors = s2;
    }
    if (title) d->pub.title = a_dup(&m->a, title->val);
    if (prio) d->pub.priority = (int32_t)strtol(prio->val, NULL, 10);
    d->pub.perms_wanted = pw;
    d->pub.saves_own = saves && !strcmp(saves->val, "own");
    d->pub.n_aliases = table_n(mf, "romfs.alias");
    d->pub.n_options = table_n(mf, "option");
    d->pub.n_watches = table_n(mf, "watch");
    d->pub.n_huds = table_n(mf, "hud");
    d->pub.n_hooks = table_n(mf, "hook");
    if (d->pub.n_aliases) {
        d->aliases = (SyshostRomfsAlias *)(void *)a_alloc(&m->a, sizeof *d->aliases * d->pub.n_aliases + 8);
        if (!d->aliases) return false;
        for (uint32_t j = 0; j < d->pub.n_aliases; j++) {
            const Tab *t = table_at(mf, "romfs.alias", j);
            d->aliases[j] = (SyshostRomfsAlias){tab_get(t, "path")->val, tab_get(t, "from")->val};
        }
    }
    // the statuses a manifest alone decides (in this order)
    long long a = api ? strtoll(api->val, NULL, 10) : 1;
    if (a < 1) { set_status(m, d, SYSHOST_MOD_ST_BAD_MANIFEST, "mod.toml line %u: api must be 1 or more", api->line); return false; }
    if ((unsigned long long)a > api_host) { set_status(m, d, SYSHOST_MOD_ST_API_TOO_NEW, "written for modding API %lld, this game has %u", a, api_host); return true; }
    if (title && (!s->title_id || strtoull(title->val, NULL, 16) != s->title_id)) {
        set_status(m, d, SYSHOST_MOD_ST_OTHER_GAME, "for another game (%s)", title->val);
        return true;
    }
    if (build) {
        size_t bl = strlen(build->val);
        bool match = s->build_id_hex && strlen(s->build_id_hex) >= bl;
        for (size_t i = 0; match && i < bl; i++) match = tolower((unsigned char)build->val[i]) == tolower((unsigned char)s->build_id_hex[i]);
        if (!match) { set_status(m, d, SYSHOST_MOD_ST_WRONG_BUILD, "made for another version of the game (build %.16s)", build->val); return true; }
    }
    return true;
}

// One mod folder found (folder: the mod's own folder; romfs: its romfs/ or NULL; tid: the title id folder or NULL)
static void add_mod(SyshostMods *m, const SyshostModsScan *s, const char *folder, const char *fname, const char *romfs,
                    const char *tid, bool code, uint32_t layout, uint32_t api_host) {
    if (m->n >= SYSHOST_MODS_MAX) return;
    Mod *d = new_mod(m);
    if (!d) return;
    char id[80];
    id_from_folder(id, sizeof id, fname);
    d->pub.id = a_dup(&m->a, id);
    d->pub.name = a_dup(&m->a, fname);
    d->pub.folder = a_dup(&m->a, folder);
    d->pub.romfs = romfs ? a_dup(&m->a, romfs) : NULL;
    d->pub.layout = layout;
    d->pub.has_code = code;
    char *mt = layout == SYSHOST_MOD_LAYOUT_LOOSE ? NULL : path_join(&m->a, folder, "mod.toml");   // (loose: none)
    bool ok = layout == SYSHOST_MOD_LAYOUT_LOOSE || (mt && read_manifest(m, d, mt, s, api_host));
    if (!ok || d->pub.status != SYSHOST_MOD_ST_OK) return;
    if (tid && (!s->title_id || strtoull(tid, NULL, 16) != s->title_id)) {
        set_status(m, d, SYSHOST_MOD_ST_OTHER_GAME, "for another game (%s)", tid);
        return;
    }
    if (romfs) {
        uint32_t files = 0, unsafe = 0;
        bool over = false;
        count_files(romfs, 0, 0, &files, &unsafe, &over);
        d->pub.files = files, d->unsafe = unsafe;
        if (over) {
            set_status(m, d, SYSHOST_MOD_ST_TOO_BIG, "over the limits (%u files a mod, %u folders deep)", SYSHOST_MODS_FILES_PER_MOD, SYSHOST_MODS_DEPTH_MAX);
            return;
        }
        if (m->total_files + files > SYSHOST_MODS_FILES_TOTAL) {
            set_status(m, d, SYSHOST_MOD_ST_TOO_BIG, "over the limit of %u mod files in all", SYSHOST_MODS_FILES_TOTAL);
            return;
        }
        m->total_files += files;
        d->has_romfs_files = files > 0;
    }
    bool data = d->has_romfs_files || d->pub.n_aliases || d->pub.n_options || d->pub.n_watches || d->pub.n_huds || d->pub.n_hooks;
    if (!data && d->unsafe) { set_status(m, d, SYSHOST_MOD_ST_UNSAFE_PATH, "every file has an unsafe name or path"); return; }
    if (!data && code) { set_status(m, d, SYSHOST_MOD_ST_CODE_ONLY, "code patches are not supported: the game code is rebuilt from your dump"); return; }
}

static bool code_part(const char *dir) {
    char p[4200];
    pj(p, sizeof p, dir, "exefs");
    if (is_dir(p)) return true;
    pj(p, sizeof p, dir, "exefs_patches");
    return is_dir(p);
}

typedef struct { char name[256]; } Name;
static int by_name(const void *a, const void *b) { return strcmp(((const Name *)a)->name, ((const Name *)b)->name); }
// the sub-folders of dir, sorted (names starting with '.' left out); NULL none
static Name *subdirs(const char *dir, uint32_t *n) {
    *n = 0;
    DIR *dh = opendir(dir);
    if (!dh) return NULL;
    Name *v = NULL;
    uint32_t cap = 0;
    struct dirent *e;
    while ((e = readdir(dh))) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof v->name) continue;
        char p[4400];
        pj(p, sizeof p, dir, e->d_name);
        if (!is_dir(p)) continue;
        if (*n == cap) {
            cap = cap ? cap * 2 : 32;
            Name *nv = realloc(v, sizeof *nv * cap);
            if (!nv) break;
            v = nv;
        }
        snprintf(v[(*n)++].name, sizeof v->name, "%s", e->d_name);
    }
    closedir(dh);
    if (*n) qsort(v, *n, sizeof *v, by_name);
    return v;
}

// a mod folder in one of the console layouts: mods/<Mod>/[atmosphere/]contents/<tid>/{romfs,exefs}
static bool console_layout(SyshostMods *m, const SyshostModsScan *s, const char *folder, const char *fname, uint32_t api_host) {
    const char *bases[2] = {"contents", "atmosphere/contents"};
    for (int b = 0; b < 2; b++) {
        char c[4200];
        pj(c, sizeof c, folder, bases[b]);
        uint32_t nt;
        Name *tids = subdirs(c, &nt);
        if (!tids) continue;
        // the game's own title id first; else the first one (listed as for another game)
        int pick = -1;
        for (uint32_t i = 0; i < nt; i++) {
            if (!hex16(tids[i].name)) continue;
            if (pick < 0) pick = (int)i;
            if (s->title_id && strtoull(tids[i].name, NULL, 16) == s->title_id) { pick = (int)i; break; }
        }
        if (pick >= 0) {
            char t[4500], r[4600];
            pj(t, sizeof t, c, tids[pick].name);
            pj(r, sizeof r, t, "romfs");
            add_mod(m, s, folder, fname, is_dir(r) ? r : NULL, tids[pick].name, code_part(t), SYSHOST_MOD_LAYOUT_CONTENTS, api_host);
            free(tids);
            return true;
        }
        free(tids);
    }
    return false;
}

static void scan_dir(SyshostMods *m, const SyshostModsScan *s, const char *dir, uint32_t api_host) {
    uint32_t n;
    Name *v = subdirs(dir, &n);
    for (uint32_t i = 0; i < n && !m->a.oom; i++) {
        char folder[4400];
        pj(folder, sizeof folder, dir, v[i].name);
        if (!strcmp(v[i].name, "romfs")) {   // loose files
            uint32_t before = m->n;
            add_mod(m, s, folder, "loose", folder, NULL, false, SYSHOST_MOD_LAYOUT_LOOSE, api_host);
            if (m->n > before) m->mods[m->n - 1].pub.folder = a_dup(&m->a, dir);
            continue;
        }
        if (!strcmp(v[i].name, "contents")) {   // Ryujinx: mods/contents/<tid>/<Mod>/
            uint32_t nt;
            Name *tids = subdirs(folder, &nt);
            for (uint32_t t = 0; t < nt; t++) {
                if (!hex16(tids[t].name)) continue;
                char td[4700];
                pj(td, sizeof td, folder, tids[t].name);
                uint32_t nm;
                Name *mods = subdirs(td, &nm);
                for (uint32_t k = 0; k < nm; k++) {
                    char md[5000], r[5100];
                    pj(md, sizeof md, td, mods[k].name);
                    pj(r, sizeof r, md, "romfs");
                    bool rd = is_dir(r), code = code_part(md);
                    char mt[5100];
                    snprintf(mt, sizeof mt, "%s/mod.toml", md);
                    if (!rd && !code && !is_file(mt)) continue;
                    add_mod(m, s, md, mods[k].name, rd ? r : NULL, tids[t].name, code, SYSHOST_MOD_LAYOUT_RYUJINX, api_host);
                }
                free(mods);
            }
            free(tids);
            continue;
        }
        char r[4500], mt[4500];
        pj(r, sizeof r, folder, "romfs");
        snprintf(mt, sizeof mt, "%s/mod.toml", folder);
        if (is_dir(r)) { add_mod(m, s, folder, v[i].name, r, NULL, code_part(folder), SYSHOST_MOD_LAYOUT_PLAIN, api_host); continue; }
        if (console_layout(m, s, folder, v[i].name, api_host)) continue;
        bool code = code_part(folder);
        if (code || is_file(mt)) add_mod(m, s, folder, v[i].name, NULL, NULL, code, SYSHOST_MOD_LAYOUT_PLAIN, api_host);
    }
    free(v);
}

// ---------------------------------------------------------------- order, switches, grants, dependencies
static bool usable(const Mod *d) {
    return d->pub.status == SYSHOST_MOD_ST_OK || d->pub.status == SYSHOST_MOD_ST_NEEDS_GRANT;
}
static uint32_t granted(const SyshostMods *m, const Mod *d) {
    uint32_t g = 0;
    char want[200];
    snprintf(want, sizeof want, "%s:%016llx", d->pub.version, (unsigned long long)d->pub.manifest_hash);
    static const char *const pn[3] = {"mem_write", "hooks", "hook_override"};
    for (uint32_t i = 0; i < m->ngrants; i++) {
        if (strcmp(m->grants[i].id, d->pub.id) || strcmp(m->grants[i].val, want)) continue;
        for (int b = 0; b < 3; b++) if (!strcmp(m->grants[i].perm, pn[b])) g |= 1u << b;
    }
    return g;
}

static void order_mods(SyshostMods *m, OrderRow *order, uint32_t n_order) {
    // known mods by their state file place; new ones after, by priority (high first) then id, each placed above the
    // first known mod with a lower priority
    for (uint32_t i = 0; i < m->n; i++)
        for (uint32_t k = 0; k < n_order; k++)
            if (!strcmp(order[k].id, m->mods[i].pub.id)) { m->mods[i].state_pos = (int32_t)k, m->mods[i].want_on = order[k].on; break; }
    Mod *v = malloc(sizeof *v * (m->n ? m->n : 1));
    if (!v) { m->a.oom = true; return; }
    uint32_t nv = 0;
    for (uint32_t k = 0; k < n_order; k++)
        for (uint32_t i = 0; i < m->n; i++) if (m->mods[i].state_pos == (int32_t)k) v[nv++] = m->mods[i];
    // new mods sorted by priority desc, id
    for (;;) {
        int best = -1;
        for (uint32_t i = 0; i < m->n; i++) {
            Mod *d = &m->mods[i];
            if (d->state_pos != -1) continue;
            if (best < 0 || d->pub.priority > m->mods[best].pub.priority ||
                (d->pub.priority == m->mods[best].pub.priority && strcmp(d->pub.id, m->mods[best].pub.id) < 0))
                best = (int)i;
        }
        if (best < 0) break;
        Mod d = m->mods[best];
        m->mods[best].state_pos = -2;
        uint32_t at = nv;
        for (uint32_t k = 0; k < nv; k++) if (v[k].state_pos >= 0 && v[k].pub.priority < d.pub.priority) { at = k; break; }
        memmove(v + at + 1, v + at, sizeof *v * (nv - at));
        d.state_pos = -1;
        v[at] = d;
        nv++;
    }
    memcpy(m->mods, v, sizeof *v * nv);
    free(v);
}

static void resolve(SyshostMods *m) {
    for (uint32_t i = 0; i < m->n; i++) {
        Mod *d = &m->mods[i];
        d->pub.on = d->want_on;
        if (d->pub.status != SYSHOST_MOD_ST_OK) continue;
        if (!d->pub.on) { set_status(m, d, SYSHOST_MOD_ST_OFF, "switched off"); continue; }
        d->pub.perms_granted = granted(m, d) & d->pub.perms_wanted;
        if (d->pub.perms_wanted && m->tier < SYSHOST_MODS_FULL) {
            // (data parts of a mod asking for more than the tier still do not load: the mod is all or nothing here)
            set_status(m, d, SYSHOST_MOD_ST_NEEDS_TIER, "needs the Full mods setting");
            continue;
        }
        if (d->pub.perms_wanted & ~d->pub.perms_granted) set_status(m, d, SYSHOST_MOD_ST_NEEDS_GRANT, "needs your permission");
    }
    // requires: until nothing changes (a missing dependency can knock out the mods needing that one)
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < m->n; i++) {
            Mod *d = &m->mods[i];
            const Kv *req = d->has_manifest && d->man.n ? tab_get(&d->man.tabs[0], "requires") : NULL;
            if (!usable(d) || !req || !req->val[0]) continue;
            const char *p = req->val;
            while (*p && usable(d)) {
                size_t l = strcspn(p, "\n");
                char item[200];
                snprintf(item, sizeof item, "%.*s", (int)(l < sizeof item ? l : sizeof item - 1), p);
                char *ge = strstr(item, ">=");
                const char *minv = NULL;
                if (ge) *ge = 0, minv = ge + 2;
                trim(item);
                int found = -1;
                for (uint32_t k = 0; k < m->n; k++) if (!strcmp(m->mods[k].pub.id, item)) { found = (int)k; break; }
                if (found < 0 || !usable(&m->mods[found])) {
                    set_status(m, d, SYSHOST_MOD_ST_MISSING_DEP, "needs the mod %s", item), again = true;
                } else if (minv && ver_cmp(m->mods[found].pub.version, minv) < 0) {
                    set_status(m, d, SYSHOST_MOD_ST_MISSING_DEP, "needs %s %s or newer (found %s)", item, minv, m->mods[found].pub.version), again = true;
                }
                p += l;
                if (*p) p++;
            }
        }
    }
    // conflicts: both usable -> the lower one is out
    for (uint32_t i = 0; i < m->n; i++) {
        for (uint32_t j = i + 1; j < m->n; j++) {
            Mod *a = &m->mods[i], *b = &m->mods[j];
            if (!usable(a) || !usable(b)) continue;
            bool hit = false;
            for (int side = 0; side < 2 && !hit; side++) {
                const Mod *x = side ? b : a, *y = side ? a : b;
                const Kv *c = x->has_manifest && x->man.n ? tab_get(&x->man.tabs[0], "conflicts") : NULL;
                for (const char *p = c ? c->val : ""; *p && !hit;) {
                    size_t l = strcspn(p, "\n");
                    hit = strlen(y->pub.id) == l && !strncmp(p, y->pub.id, l);
                    p += l;
                    if (*p) p++;
                }
            }
            if (hit) set_status(m, b, SYSHOST_MOD_ST_MOD_CONFLICT, "conflicts with %s (higher in the list)", a->pub.id);
        }
    }
}

static bool build_layers(SyshostMods *m) {
    free(m->layers), free(m->layer_mod);
    m->layers = calloc(m->n ? m->n : 1, sizeof *m->layers);
    m->layer_mod = calloc(m->n ? m->n : 1, sizeof *m->layer_mod);
    m->nlayers = 0;
    if (!m->layers || !m->layer_mod) return false;
    for (uint32_t i = 0; i < m->n; i++) {
        Mod *d = &m->mods[i];
        if (!usable(d) || !d->pub.on || (!d->has_romfs_files && !d->pub.n_aliases)) continue;
        m->layers[m->nlayers] = (SyshostRomfsLayer){d->has_romfs_files ? d->pub.romfs : NULL, d->pub.id, d->aliases, d->pub.n_aliases, 0};
        m->layer_mod[m->nlayers++] = i;
    }
    return true;
}

// ---------------------------------------------------------------- the calls
SyshostMods *syshost_mods_scan(const SyshostModsScan *s, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!s || s->size < offsetof(SyshostModsScan, prefix)) {
        if (why && why_size) snprintf(why, why_size, "bad arguments");
        return NULL;
    }
    const char *prefix = s->size >= offsetof(SyshostModsScan, prefix) + sizeof s->prefix ? s->prefix : NULL;
    SyshostMods *m = calloc(1, sizeof *m);
    if (!m) { if (why && why_size) snprintf(why, why_size, "out of memory"); return NULL; }
    m->tier_saved = SYSHOST_MODS_PROFILE;
    uint32_t tier = s->tier;
    if (tier == SYSHOST_MODS_PROFILE) {
        int t = syshost_mods_tier_parse(syshost__setting_pfx(prefix, "NXGLUE_DEBUG_TEST:mods_tier"));
        tier = t >= 0 ? (uint32_t)t : SYSHOST_MODS_DATA;
    }
    if (tier > SYSHOST_MODS_FULL) tier = SYSHOST_MODS_DATA;
    m->tier = tier;
    if (tier != SYSHOST_MODS_OFF) {   // the runtime switches for nxmod (off by default; read once, here)
        const char *w = syshost__setting_pfx(prefix, "NXGLUE_DEBUG_TEST:mod_mem_watch"), *h = syshost__setting_pfx(prefix, "NXGLUE_DEBUG_TEST:mod_hooks");
        if (w && (!strcmp(w, "1") || !strcmp(w, "on") || !strcmp(w, "true"))) m->features |= SYSHOST_MODS_F_MEM_WATCH;
        if (h && (!strcmp(h, "1") || !strcmp(h, "on") || !strcmp(h, "true"))) m->features |= SYSHOST_MODS_F_HOOKS;
    }
    if (s->state_file && s->state_file[0]) m->state_file = a_dup(&m->a, s->state_file);
    if (tier == SYSHOST_MODS_OFF) return m;   // (nothing read: today's behaviour)
    uint32_t n_order = 0;
    OrderRow *order = state_read(m, &n_order);
    if (m->tier_saved != SYSHOST_MODS_PROFILE) m->tier = m->tier_saved;
    if (m->tier != SYSHOST_MODS_OFF) {
        const char *dir = syshost__setting_pfx(prefix, "NXGLUE_MODS_DIR");
        if (!dir || !*dir) dir = s->dir;
        uint32_t api = s->api ? s->api : API_HOST_DEFAULT;
        if (dir && *dir) scan_dir(m, s, dir, api), m->scanned = true;
        // ids are unique: a later folder with a taken id is a bad manifest (named)
        for (uint32_t i = 0; i < m->n; i++)
            for (uint32_t j = 0; j < i; j++)
                if (!strcmp(m->mods[i].pub.id, m->mods[j].pub.id) && m->mods[i].pub.status == SYSHOST_MOD_ST_OK) {
                    set_status(m, &m->mods[i], SYSHOST_MOD_ST_BAD_MANIFEST, "id %s is already used by %s", m->mods[i].pub.id, m->mods[j].pub.folder);
                    m->mods[i].pub.id = a_fmt(&m->a, "%s~%u", m->mods[i].pub.id, i);
                    break;
                }
        order_mods(m, order, n_order);
        resolve(m);
    }
    free(order);
    if (m->a.oom || !build_layers(m)) {
        syshost_mods_free(m);
        if (why && why_size) snprintf(why, why_size, "out of memory");
        return NULL;
    }
    return m;
}

void syshost_mods_free(SyshostMods *m) {
    if (!m) return;
    for (uint32_t i = 0; i < m->n; i++) m_free(&m->mods[i].man);
    free(m->mods), free(m->opts), free(m->grants), free(m->layers), free(m->layer_mod);
    a_free(&m->a);
    free(m);
}

uint32_t syshost_mods_count(const SyshostMods *m) { return m ? m->n : 0; }
int syshost_mods_get(const SyshostMods *m, uint32_t i, SyshostMod *out) {
    if (!m || !out || i >= m->n || out->size < offsetof(SyshostMod, files)) return -1;
    uint32_t sz = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    memcpy(out, &m->mods[i].pub, sz);
    out->size = sz;
    return 0;
}
int64_t syshost_mods_find(const SyshostMods *m, const char *id) {
    for (uint32_t i = 0; m && id && i < m->n; i++) if (!strcmp(m->mods[i].pub.id, id)) return i;
    return -1;
}
uint32_t syshost_mods_tier(const SyshostMods *m) { return m ? m->tier : SYSHOST_MODS_OFF; }
uint32_t syshost_mods_features(const SyshostMods *m) { return m && m->tier != SYSHOST_MODS_OFF ? m->features : 0; }

int syshost_mods_set_on(SyshostMods *m, uint32_t i, uint32_t on) {
    if (!m || i >= m->n) return -1;
    m->mods[i].pub.on = on != 0;
    return state_write(m);
}
int syshost_mods_move(SyshostMods *m, uint32_t i, uint32_t to) {
    if (!m || i >= m->n || to >= m->n) return -1;
    if (i != to) {
        Mod d = m->mods[i];
        if (i < to) memmove(m->mods + i, m->mods + i + 1, sizeof d * (to - i));
        else memmove(m->mods + to + 1, m->mods + to, sizeof d * (i - to));
        m->mods[to] = d;
        if (!build_layers(m)) return -1;   // (the list now; the open of this run keeps its layers)
    }
    return state_write(m);
}
int syshost_mods_grant(SyshostMods *m, uint32_t i, uint32_t perms) {
    if (!m || i >= m->n || (perms & ~7u)) return -1;
    Mod *d = &m->mods[i];
    static const char *const pn[3] = {"mem_write", "hooks", "hook_override"};
    char val[200];
    snprintf(val, sizeof val, "%s:%016llx", d->pub.version, (unsigned long long)d->pub.manifest_hash);
    for (int b = 0; b < 3; b++) {
        if (perms & (1u << b)) { if (!push_grant(m, d->pub.id, pn[b], val)) return -1; continue; }
        for (uint32_t g = 0; g < m->ngrants; g++)
            if (!strcmp(m->grants[g].id, d->pub.id) && !strcmp(m->grants[g].perm, pn[b]))
                m->grants[g] = m->grants[--m->ngrants], g--;
    }
    d->pub.perms_granted = perms & d->pub.perms_wanted;
    return state_write(m);
}
int syshost_mods_set_tier(SyshostMods *m, uint32_t tier) {
    if (!m || tier > SYSHOST_MODS_FULL) return -1;
    m->tier_saved = tier;
    return m->scanned ? state_write(m) : state_patch_tier(m);
}
uint32_t syshost_mods_changed(const SyshostMods *m) { return m ? m->changed : 0; }

static const Tab *option_tab(const SyshostMods *m, uint32_t i, const char *key) {
    if (!m || i >= m->n || !key) return NULL;
    const Manifest *mf = &m->mods[i].man;
    for (uint32_t j = 0, n = table_n(mf, "option"); j < n; j++) {
        const Tab *t = table_at(mf, "option", j);
        const Kv *k = tab_get(t, "key");
        if (k && !strcmp(k->val, key)) return t;
    }
    return NULL;
}
int syshost_mods_option_get(const SyshostMods *m, uint32_t i, const char *key, char *buf, size_t n) {
    const Tab *t = option_tab(m, i, key);
    if (!t || !buf || !n) return -1;
    for (uint32_t o = 0; o < m->nopts; o++)
        if (!strcmp(m->opts[o].id, m->mods[i].pub.id) && !strcmp(m->opts[o].key, key)) {
            snprintf(buf, n, "%s", m->opts[o].val);
            return 0;
        }
    const Kv *def = tab_get(t, "default");
    snprintf(buf, n, "%s", def ? def->val : "");
    return 0;
}
int syshost_mods_option_set(SyshostMods *m, uint32_t i, const char *key, const char *value) {
    const Tab *t = option_tab(m, i, key);
    if (!t || !value) return -1;
    const Kv *ty = tab_get(t, "type"), *ch = tab_get(t, "choices");
    const char *type = ty ? ty->val : "";
    if (!strcmp(type, "bool") && strcmp(value, "true") && strcmp(value, "false")) return -1;
    if (!strcmp(type, "int")) {
        char *e;
        errno = 0;
        (void)strtoll(value, &e, 0);
        if (!*value || *e || errno) return -1;
    }
    if (!strcmp(type, "choice") && ch) {
        bool ok = false;
        for (const char *p = ch->val; *p && !ok;) {
            size_t l = strcspn(p, "\n");
            ok = strlen(value) == l && !strncmp(p, value, l);
            p += l;
            if (*p) p++;
        }
        if (!ok) return -1;
    }
    if (!push_opt(m, m->mods[i].pub.id, key, value)) return -1;
    return state_write(m);
}

uint32_t syshost_mods_table_count(const SyshostMods *m, uint32_t i, const char *kind) {
    if (!m || i >= m->n || !kind || !*kind) return 0;
    return table_n(&m->mods[i].man, kind);
}
const char *syshost_mods_table_value(const SyshostMods *m, uint32_t i, const char *kind, uint32_t j, const char *key) {
    if (!m || i >= m->n || !kind || !*kind || !key) return NULL;
    const Kv *kv = tab_get(table_at(&m->mods[i].man, kind, j), key);
    return kv ? kv->val : NULL;
}

int syshost_mods_layers(const SyshostMods *m, const SyshostRomfsLayer **layers, uint32_t *n) {
    if (!layers || !n) return -1;
    *layers = m && m->nlayers ? m->layers : NULL;
    *n = m ? m->nlayers : 0;
    return 0;
}
int64_t syshost_mods_layer_mod(const SyshostMods *m, uint32_t layer) {
    return m && layer < m->nlayers ? (int64_t)m->layer_mod[layer] : -1;
}

void syshost_mods_describe(const SyshostMods *m, char *buf, size_t n) {
    if (!buf || !n) return;
    if (!m) { snprintf(buf, n, "mods: none"); return; }
    if (m->tier == SYSHOST_MODS_OFF) { snprintf(buf, n, "mods: off"); return; }
    uint32_t on = 0, grant = 0, off = 0, err = 0;
    char names[512] = "";
    for (uint32_t i = 0; i < m->n; i++) {
        uint32_t st = m->mods[i].pub.status;
        if (st == SYSHOST_MOD_ST_OK) {
            size_t k = strlen(names);
            if (k + strlen(m->mods[i].pub.id) + 6 < sizeof names) snprintf(names + k, sizeof names - k, "%s%s", on ? ", " : "", m->mods[i].pub.id);
            else if (k + 5 < sizeof names && !strstr(names, "...")) snprintf(names + k, sizeof names - k, ", ...");
            on++;
        } else if (st == SYSHOST_MOD_ST_NEEDS_GRANT || st == SYSHOST_MOD_ST_NEEDS_TIER) grant++;
        else if (st == SYSHOST_MOD_ST_OFF) off++;
        else err++;
    }
    snprintf(buf, n, "mods: %u found, %u on%s%s%s, %u need%s permission, %u off, %u not used (tier %s)", m->n, on,
             on ? " (" : "", names, on ? ")" : "", grant, grant == 1 ? "s" : "", off, err, tier_word(m->tier));
}

uint64_t syshost_mods_set_hash(const SyshostMods *m) {
    uint64_t h = FNV_BASIS;
    for (uint32_t i = 0; m && i < m->n; i++) {
        const Mod *d = &m->mods[i];
        if (!usable(d) || !d->pub.on) continue;
        h = fnv64(h, d->pub.id, strlen(d->pub.id) + 1);
        h = fnv64(h, d->pub.version, strlen(d->pub.version) + 1);
        uint8_t b[8];
        for (int k = 0; k < 8; k++) b[k] = (uint8_t)(d->pub.manifest_hash >> (8 * k));
        h = fnv64(h, b, 8);
    }
    return h;
}

// ---------------------------------------------------------------- the Mods page (settings_desc.h list)
// One SetdescList (owner "syshost", section "mods", page "mods": the menu's Gameplay tab, section "Mods"): row 0 the
// tier, row 1 the mods folder (read-only text), then one switch per mod in load order. Every row is NO_PERSIST (the
// state file holds the choices, not the ini) and RESTART (the RomFS layers are made at the open): a changed row is
// pending until the next start. A mod the scan could not use (another game, a bad manifest ...) is shown off and
// locked, with its status in the description panel's text.
#define MS_ROW_TIER   0u
#define MS_ROW_FOLDER 1u
#define MS_ROW_MOD0   2u
typedef struct {
    SetdescList list;
    SetdescItem *items;
    const SyshostMods *owner;
    uint32_t tier_start;
    const char *folder;
} ModsPage;
static const SetdescChoice ms_tiers[3] = {
    {SYSHOST_MODS_OFF, "Off", "off"}, {SYSHOST_MODS_DATA, "Data only", "data"}, {SYSHOST_MODS_FULL, "Full", "full"}};
static const char *const ms_status_words[] = {"On", "Off", "For another game", "Wrong game version", "Needs a newer port",
                                              "Error in mod.toml", "Missing another mod", "Conflict", "Needs Full mods",
                                              "Needs permission", "Needs rebuild", "Code only", "Too big", "Unsafe paths",
                                              "Error"};
static uint32_t ms_tier_now(const SyshostMods *m) { return m->tier_saved != SYSHOST_MODS_PROFILE ? m->tier_saved : m->tier; }
static int32_t ms_get(void *ctx, uint32_t id, int32_t *v) {
    ModsPage *p = ctx;
    SyshostMods *m = (SyshostMods *)p->owner;
    if (!v) return SETDESC_E_INVALID;
    if (id == MS_ROW_TIER) return *v = (int32_t)ms_tier_now(m), SETDESC_OK;
    if (id >= MS_ROW_MOD0 && id - MS_ROW_MOD0 < m->n) {
        const Mod *d = &m->mods[id - MS_ROW_MOD0];
        return *v = (usable(d) || d->pub.status == SYSHOST_MOD_ST_OFF) && d->pub.on ? 1 : 0, SETDESC_OK;
    }
    return SETDESC_E_INVALID;
}
static int32_t ms_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    ModsPage *p = ctx;
    SyshostMods *m = (SyshostMods *)p->owner;
    (void)origin;
    if (id == MS_ROW_TIER) {
        if (v < (int32_t)SYSHOST_MODS_OFF || v > (int32_t)SYSHOST_MODS_FULL) return SETDESC_E_RANGE;
        if ((uint32_t)v == ms_tier_now(m)) return SETDESC_OK;
        return syshost_mods_set_tier(m, (uint32_t)v) == 0 ? SETDESC_PENDING : SETDESC_E_INVALID;
    }
    if (id >= MS_ROW_MOD0 && id - MS_ROW_MOD0 < m->n) {
        uint32_t i = id - MS_ROW_MOD0;
        const Mod *d = &m->mods[i];
        if (v != 0 && v != 1) return SETDESC_E_RANGE;
        if (!usable(d) && d->pub.status != SYSHOST_MOD_ST_OFF) return SETDESC_E_LOCKED;
        if ((uint32_t)v == d->pub.on) return SETDESC_OK;
        return syshost_mods_set_on(m, i, (uint32_t)v) == 0 ? SETDESC_PENDING : SETDESC_E_INVALID;
    }
    return SETDESC_E_INVALID;
}
static int32_t ms_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    ModsPage *p = ctx;
    int32_t v = 0;
    const char *t;
    if (id == MS_ROW_FOLDER) t = p->folder;
    else if (ms_get(ctx, id, &v) != SETDESC_OK) return SETDESC_E_INVALID;
    else if (id == MS_ROW_TIER) t = ms_tiers[v].text;
    else t = v ? "1" : "0";
    int k = snprintf(buf, buf ? n : 0, "%s", t);
    return k;
}
static int32_t ms_set_text(void *ctx, uint32_t id, const char *text, uint32_t origin) {
    if (!text) return SETDESC_E_INVALID;
    if (id == MS_ROW_FOLDER) return SETDESC_E_LOCKED;
    if (id == MS_ROW_TIER) {
        int t = syshost_mods_tier_parse(text);
        return t < 0 ? SETDESC_E_RANGE : ms_set(ctx, id, t, origin);
    }
    if (!strcmp(text, "1") || !strcmp(text, "on") || !strcmp(text, "true")) return ms_set(ctx, id, 1, origin);
    if (!strcmp(text, "0") || !strcmp(text, "off") || !strcmp(text, "false")) return ms_set(ctx, id, 0, origin);
    return SETDESC_E_RANGE;
}
static int32_t ms_state(void *ctx, uint32_t id, SetdescState *out) {
    ModsPage *p = ctx;
    const SyshostMods *m = p->owner;
    if (!out || out->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    SetdescState s = {.size = out->size, .available = 1};
    if (id == MS_ROW_TIER) s.pending = ms_tier_now(m) != p->tier_start;
    else if (id == MS_ROW_FOLDER) s.locked = 1;
    else if (id >= MS_ROW_MOD0 && id - MS_ROW_MOD0 < m->n) {
        const Mod *d = &m->mods[id - MS_ROW_MOD0];
        bool can = usable(d) || d->pub.status == SYSHOST_MOD_ST_OFF;
        s.locked = !can;
        s.pending = can && d->pub.on != d->want_on;
    } else return SETDESC_E_INVALID;
    memcpy(out, &s, out->size < sizeof s ? out->size : sizeof s);
    return SETDESC_OK;
}
static int32_t ms_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)ctx, (void)id, (void)out, (void)cap;
    if (n) *n = 0;
    return SETDESC_E_INVALID;   // (no DYNENUM rows)
}
static uint32_t ms_generation(void *ctx) { (void)ctx; return 1; }

// printable ASCII, at most max bytes (UTF-8 and control characters -> '?', runs of them collapsed)
static char *ms_ascii(Arena *a, const char *s, size_t max) {
    char *o = a_alloc(a, max + 1);
    if (!o) return NULL;
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p && k < max; p++) {
        if (*p >= 0x20 && *p < 0x7f) o[k++] = (char)*p;
        else if (*p >= 0xc0 || *p < 0x80) { if (!k || o[k - 1] != '?') o[k++] = '?'; }   // (one per character)
    }
    if (k == max && s && strlen(s) > max && max > 2) o[max - 2] = '.', o[max - 1] = '.';
    o[k] = 0;
    return o;
}

// an ini-style key for a mod's row: "mod_" + the id with characters other than [a-z0-9_] as '_'
static char *ms_key(Arena *a, const char *id) {
    char *k = a_fmt(a, "mod_%s", id);
    for (char *c = k ? k + 4 : NULL; c && *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) *c = '_';
    return k;
}

const SetdescList *syshost_mods_settings(SyshostMods *m, const char *folder) {
    if (!m) return NULL;
    if (m->page) return &((ModsPage *)m->page)->list;
    ModsPage *p = (ModsPage *)a_alloc(&m->a, sizeof *p);
    uint32_t count = MS_ROW_MOD0 + m->n;
    SetdescItem *it = (SetdescItem *)a_alloc(&m->a, sizeof *it * count);
    if (!p || !it) return NULL;
    memset(p, 0, sizeof *p), memset(it, 0, sizeof *it * count);
    p->owner = m, p->items = it, p->tier_start = ms_tier_now(m);
    p->folder = a_dup(&m->a, folder && *folder ? folder : "mods");
    it[0] = (SetdescItem){.size = sizeof *it, .id = MS_ROW_TIER, .type = SETDESC_ENUM,
                          .flags = SETDESC_F_RESTART | SETDESC_F_NO_PERSIST, .audience = SETDESC_AUD_PLAYER, .order = 0,
                          .key = "tier", .label = "Mods", .page = "mods",
                          .help = "mods tier: off | data | full (saved in mods-state.ini; NXGLUE_DEBUG_TEST=mods_tier)",
                          .def = SYSHOST_MODS_DATA, .choices = ms_tiers, .choice_count = 3,
                          .player_help = "Off: only the game's own files. Data only: mods that replace or add game files "
                                         "(the default). Full: also mods that change game memory or run actions, each "
                                         "after you allow it. Applies at the next start."};
    it[1] = (SetdescItem){.size = sizeof *it, .id = MS_ROW_FOLDER, .type = SETDESC_STRING,
                          .flags = SETDESC_F_NO_PERSIST, .audience = SETDESC_AUD_PLAYER, .order = 1,
                          .key = "folder", .label = "Mods folder", .page = "mods",
                          .help = "the mods folder (NXGLUE_MODS_DIR)", .def_text = "",
                          .player_help = "Put each mod in its own folder here (a romfs folder inside it, as for the "
                                         "console or an emulator), then start the game again."};
    for (uint32_t i = 0; i < m->n; i++) {
        const Mod *d = &m->mods[i];
        uint32_t st = d->pub.status < sizeof ms_status_words / sizeof ms_status_words[0] ? d->pub.status : SYSHOST_MOD_ST_FAILED;
        const char *word = st == SYSHOST_MOD_ST_OFF ? "Off" : ms_status_words[st];
        char *help = a_fmt(&m->a, "%s%s%s. %s%s%s%s%s%s", word, d->pub.why && *d->pub.why ? ": " : "",
                           d->pub.why ? d->pub.why : "", d->pub.version && *d->pub.version ? "Version " : "",
                           d->pub.version ? d->pub.version : "", d->pub.version && *d->pub.version ? ". " : "",
                           d->pub.authors && *d->pub.authors ? "By " : "", d->pub.authors ? d->pub.authors : "",
                           d->pub.authors && *d->pub.authors ? ". " : "");
        char *full = help ? a_fmt(&m->a, "%s%s", help, d->pub.description ? d->pub.description : "") : NULL;
        it[MS_ROW_MOD0 + i] = (SetdescItem){.size = sizeof *it, .id = MS_ROW_MOD0 + i, .type = SETDESC_BOOL,
                                            .flags = SETDESC_F_RESTART | SETDESC_F_NO_PERSIST,
                                            .audience = SETDESC_AUD_PLAYER, .order = 10 + i,
                                            .key = ms_key(&m->a, d->pub.id),
                                            .label = ms_ascii(&m->a, d->pub.name && *d->pub.name ? d->pub.name : d->pub.id, SETDESC_LABEL_MAX),
                                            .page = "mods", .help = "a mod's switch (mods-state.ini [order])",
                                            .def = 1, .player_help = full ? ms_ascii(&m->a, full, 240) : NULL};
    }
    if (m->a.oom) return NULL;
    p->list = (SetdescList){.size = sizeof p->list, .version = NXGLUE_ABI, .owner = "syshost", .section = "mods",
                            .items = it, .count = count, .item_stride = sizeof *it, .ctx = p, .get = ms_get, .set = ms_set,
                            .get_text = ms_get_text, .set_text = ms_set_text, .state = ms_state, .choices = ms_choices,
                            .generation = ms_generation};
    m->page = p;
    return &p->list;
}
