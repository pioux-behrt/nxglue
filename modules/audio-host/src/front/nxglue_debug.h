/* nxglue_debug.h: one parser for the developer setting lists NXGLUE_DEBUG_<FAMILY> (lib-rename S2L F1b; owner
 * settings-audit-devfamily 12-06). Players never need them; ports never set them.
 *
 *   NXGLUE_DEBUG_<FAMILY>=<item>[,<item>]...      families: FEATURE TUNE LOG TRACE TEST FACT SHOT SCRIPT
 *   item:  <id>              on      (the value "1")
 *          +<id>             on      ("1")
 *          -<id>             off     ("0")
 *          <id>=<value>      the value; a value with commas in it is written in brackets: quirks=[+a,-b]
 *   e.g.   NXGLUE_DEBUG_FEATURE=-recorder,+gpl   NXGLUE_DEBUG_LOG=dynres,fps_interval=5   NXGLUE_DEBUG_SHOT=shot_at=[600,1200]
 *   Blanks around items are ignored; the last item of an id wins; an id the libraries do not know is ignored.
 *
 * In code a developer setting is named by its key "NXGLUE_DEBUG_<FAMILY>:<id>" (the settings tables' name column):
 *   nxglue_debug_key(key)       the value ("1", "0" or the text), or NULL when the list does not name the id
 *   nxglue_getenv(name)         a key through nxglue_debug_key, any other name through getenv
 *   nxglue_debug_is_key(name)   1 for a key
 *   nxglue_debug_setenv(key, v) tests: set (v) or drop (v NULL) the id in its family's list (setenv)
 *   nxglue_debug_find(list, id, &len)  the parser itself (no environment)
 * Returned values stay valid for the process (interned; one copy per distinct value).
 *
 * Vendored: the canonical copy is shared/debug/nxglue_debug.h; each module carries the same bytes (COPIES.tsv,
 * tools/sync_shared.sh). Static inline, header only: two libraries in one process never share a symbol.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NXGLUE_DEBUG_H_V1
#define NXGLUE_DEBUG_H_V1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NXGLUE_DEBUG_PREFIX "NXGLUE_DEBUG_"

static inline int nxglue_debug_is_key(const char *k) {
    return k && !strncmp(k, NXGLUE_DEBUG_PREFIX, sizeof NXGLUE_DEBUG_PREFIX - 1) && strchr(k, ':') != NULL;
}

/* the item of id in list: its value and length ("1" / "0" for a bare / +id / -id item), NULL when absent */
static inline const char *nxglue_debug_find(const char *list, const char *id, size_t *len) {
    const char *found = NULL;
    size_t flen = 0, il = id ? strlen(id) : 0;
    if (!list || !il) return NULL;
    const char *p = list;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        char sign = 0;
        if (*p == '+' || *p == '-') sign = *p++;
        const char *s = p;
        while (*p && *p != '=' && *p != ',') p++;
        const char *e = p;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        const char *v = NULL;
        size_t vl = 0;
        if (*p == '=') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '[') {   /* a bracketed value runs to its matching ']' */
                int depth = 0;
                v = ++p;
                while (*p && !(*p == ']' && depth == 0)) { if (*p == '[') depth++; else if (*p == ']') depth--; p++; }
                vl = (size_t)(p - v);
                if (*p == ']') p++;
                while (*p && *p != ',') p++;
            } else {
                v = p;
                while (*p && *p != ',') p++;
                vl = (size_t)(p - v);
                while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
            }
        }
        if ((size_t)(e - s) == il && !memcmp(s, id, il)) {
            if (v) found = v, flen = vl;
            else found = sign == '-' ? "0" : "1", flen = 1;
        }
    }
    if (found && len) *len = flen;
    return found;
}

/* one copy per distinct value for the process (the values stay valid like getenv's) */
static inline const char *nxglue_debug__intern(const char *v, size_t n) {
    struct node { struct node *next; char s[1]; };
    static struct node *head;
    static char lock;
    while (__atomic_test_and_set(&lock, __ATOMIC_ACQUIRE)) {}
    const char *r = NULL;
    for (struct node *q = head; q && !r; q = q->next)
        if (!strncmp(q->s, v, n) && q->s[n] == 0) r = q->s;
    if (!r) {
        struct node *q = (struct node *)malloc(sizeof *q + n);
        if (q) { memcpy(q->s, v, n), q->s[n] = 0, q->next = head, head = q, r = q->s; }
    }
    __atomic_clear(&lock, __ATOMIC_RELEASE);
    return r;
}

/* "NXGLUE_DEBUG_<FAMILY>:<id>" -> the value in the environment's NXGLUE_DEBUG_<FAMILY>, or NULL */
static inline const char *nxglue_debug_key(const char *key) {
    if (!nxglue_debug_is_key(key)) return NULL;
    const char *c = strchr(key, ':');
    char var[48];
    size_t n = (size_t)(c - key);
    if (n >= sizeof var) return NULL;
    memcpy(var, key, n), var[n] = 0;
    size_t len = 0;
    const char *v = nxglue_debug_find(getenv(var), c + 1, &len);
    if (!v) return NULL;
    if (len == 1 && (*v == '1' || *v == '0')) return *v == '1' ? "1" : "0";
    return nxglue_debug__intern(v, len);
}

static inline const char *nxglue_getenv(const char *name) {
    return nxglue_debug_is_key(name) ? nxglue_debug_key(name) : name ? getenv(name) : NULL;
}

#if defined(_POSIX_C_SOURCE) || defined(_GNU_SOURCE) || defined(_DEFAULT_SOURCE) || defined(__APPLE__) || defined(_WIN32)
/* tests: set (v) or drop (v NULL) one id in its family's list; 0 ok, -1 not a key / no memory */
static inline int nxglue_debug_setenv(const char *key, const char *v) {
    if (!nxglue_debug_is_key(key)) return -1;
    const char *c = strchr(key, ':'), *id = c + 1;
    char var[48];
    size_t n = (size_t)(c - key), il = strlen(id);
    if (n >= sizeof var) return -1;
    memcpy(var, key, n), var[n] = 0;
    const char *old = getenv(var);
    size_t cap = (old ? strlen(old) : 0) + il + (v ? strlen(v) : 0) + 8;
    char *out = (char *)malloc(cap), *o = out;
    if (!out) return -1;
    *o = 0;
    for (const char *p = old; p && *p;) {   /* copy every item but the id's */
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *s = p, *q = p;
        if (*q == '+' || *q == '-') q++;
        const char *ids = q;
        while (*q && *q != '=' && *q != ',') q++;
        const char *ide = q;
        while (ide > ids && (ide[-1] == ' ' || ide[-1] == '\t')) ide--;
        p = q;
        if (*p == '=') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '[') { int d = 0; p++; while (*p && !(*p == ']' && d == 0)) { if (*p == '[') d++; else if (*p == ']') d--; p++; } if (*p) p++; }
            while (*p && *p != ',') p++;
        }
        if ((size_t)(ide - ids) == il && !memcmp(ids, id, il)) continue;
        if (o != out) *o++ = ',';
        memcpy(o, s, (size_t)(p - s)), o += p - s, *o = 0;
    }
    if (v) {
        int br = strchr(v, ',') != NULL;
        o += sprintf(o, "%s%s=%s%s%s", o != out ? "," : "", id, br ? "[" : "", v, br ? "]" : "");
    }
#ifdef _WIN32
    int rc = _putenv_s(var, out);   /* (Windows: an empty value removes the variable) */
#else
    int rc = *out ? setenv(var, out, 1) : unsetenv(var);
#endif
    free(out);
    return rc;
}
#endif
#endif
