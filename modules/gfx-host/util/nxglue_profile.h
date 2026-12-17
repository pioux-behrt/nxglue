/* nxglue_profile.h: the port profile file, nxglue.profile (framework CONTRACTS.md section 3.1). Shared source:
 * shared/profile/; each module keeps a byte-identical copy (shared/profile/COPIES.tsv, tools/sync_shared.sh) and
 * includes it from ONE .c file with NXGLUE_PROFILE_IMPL defined. Everything is static: every library has its own
 * reader, so two libraries in one process never share a symbol.
 *
 * The file. One per port, owned by the port's repository; the libraries hold only generic keys and their defaults.
 *
 *     # comment (also after a value: " #" starts a comment)
 *     [port]                  # the port itself
 *     prefix = MYPORT         # the port's environment prefix: MYPORT_<X> is read for a library's <LIB>_<X>
 *     [<library>]             # one section per library: its setting names without the library prefix, any case
 *     some_setting = 1280x720,1920x1080*
 *
 * The section names and which library reads which section: shared/profile/README.md.
 * A value is the text after '=' with blanks trimmed; "..." quotes are removed (to keep a '#' or edge blanks). A key
 * given twice in one section: the first wins (a warning). A line that is no section and no key = value: a warning,
 * skipped. Precedence of a value: environment > player (menu, ini) > port profile > library default.
 * The profile sits where a port's compiled default sat (ORIGIN_PORT) and wins over one.
 *
 * Where it is found, once per process (the first lookup): NXGLUE_PROFILE = a path (empty or "none": no profile),
 * else the file the embedder gave (nxglue_profile_use: an app of many port units gives the selected unit's file),
 * else nxglue.profile in the executable's folder, else none. A missing file is not an error.
 * SPDX-License-Identifier: MIT */
#ifndef NXGLUE_PROFILE_H_V1
#define NXGLUE_PROFILE_H_V1
#include <stddef.h>

typedef struct NxglueProfileEntry {
    const char *section;      /* the section name, lower-cased */
    const char *key;          /* as written */
    const char *value;
    unsigned line;
} NxglueProfileEntry;

#ifdef NXGLUE_PROFILE_IMPL
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  include <windows.h>
#elif defined(__APPLE__)
#  include <mach-o/dyld.h>
#  include <stdint.h>
#else
#  include <sys/types.h>
#  include <unistd.h>
/* (a module built with -std=c11 and no feature macro before its first include gets no POSIX prototypes) */
ssize_t readlink(const char *__restrict path, char *__restrict buf, size_t n);
#endif

#define NXGLUE_PROFILE_MAX 512u
static NxglueProfileEntry nxp__e[NXGLUE_PROFILE_MAX];
static unsigned nxp__n;
static char *nxp__text;
static char nxp__path[1024];
static pthread_mutex_t nxp__mu = PTHREAD_MUTEX_INITIALIZER;
static int nxp__loaded;
static char nxp__use[1024];                     /* nxglue_profile_use: the embedder's file */
static int nxp__use_set;                        /* 1: nxp__use holds it ("none": no profile) */
static const char *nxp__tag = "[profile]";     /* the log tag of the library (nxglue_profile_set_tag) */
static void (*nxp__log)(const char *line);      /* NULL: stderr */

static void nxp__say(const char *fmt, const char *a, unsigned n, const char *b) {
    char line[1400];
    snprintf(line, sizeof line, fmt, nxp__tag, a, n, b);
    if (nxp__log) nxp__log(line);
    else fprintf(stderr, "%s\n", line);
}

static int nxp__exe_dir(char *out, size_t n) {
    char p[1024];
#if defined(_WIN32)
    DWORD k = GetModuleFileNameA(NULL, p, (DWORD)sizeof p);
    if (!k || k >= sizeof p) return 0;
    p[k] = 0;
#elif defined(__APPLE__)
    uint32_t sz = (uint32_t)sizeof p;
    if (_NSGetExecutablePath(p, &sz) != 0) return 0;
#else
    ssize_t k = readlink("/proc/self/exe", p, sizeof p - 1);
    if (k <= 0) return 0;
    p[k] = 0;
#endif
    char *s = strrchr(p, '/');
#if defined(_WIN32)
    char *b = strrchr(p, '\\');
    if (!s || (b && b > s)) s = b;
#endif
    if (!s) return 0;
    *s = 0;
    return snprintf(out, n, "%s", p) < (int)n;
}

static int nxp__casecmp(const char *a, const char *b) {   /* ASCII, no locale (strcasecmp is POSIX) */
    for (;; a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}

static char *nxp__trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

static void nxp__parse(char *t) {
    char *sec = (char *)"";
    unsigned ln = 0;
    for (char *l = t; l && *l;) {
        char *nl = strchr(l, '\n');
        if (nl) *nl = 0;
        ln++;
        char *s = nxp__trim(l);
        l = nl ? nl + 1 : NULL;
        if (!*s || *s == '#' || *s == ';') continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (!e) { nxp__say("%s %s:%u: no ']' (%s): skipped", nxp__path, ln, s); continue; }
            *e = 0;
            sec = nxp__trim(s + 1);
            for (char *c = sec; *c; c++) *c = (char)tolower((unsigned char)*c);
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) { nxp__say("%s %s:%u: not key = value (%s): skipped", nxp__path, ln, s); continue; }
        *eq = 0;
        char *k = nxp__trim(s), *v = nxp__trim(eq + 1);
        if (*v == '"') {
            char *q = strchr(v + 1, '"');
            if (q) { *q = 0; v++; }
        } else {
            for (char *c = v; *c; c++)
                if (*c == '#' && (c == v || c[-1] == ' ' || c[-1] == '\t')) { *c = 0; break; }
            v = nxp__trim(v);
        }
        if (!*k || !*sec) { nxp__say("%s %s:%u: a key outside a [section] (%s): skipped", nxp__path, ln, k); continue; }
        int dup = 0;
        for (unsigned i = 0; i < nxp__n && !dup; i++)
            dup = !strcmp(nxp__e[i].section, sec) && !nxp__casecmp(nxp__e[i].key, k);
        if (dup) { nxp__say("%s %s:%u: %s given twice in its section: the first wins", nxp__path, ln, k); continue; }
        if (nxp__n == NXGLUE_PROFILE_MAX) { nxp__say("%s %s:%u: more than 512 values: %s and later skipped", nxp__path, ln, k); break; }
        nxp__e[nxp__n++] = (NxglueProfileEntry){sec, k, v, ln};
    }
}

static void nxp__load(void) {
    const char *env = getenv("NXGLUE_PROFILE");
    char dir[960];
    if (env) {
        if (!*env || !strcmp(env, "none")) return;
        snprintf(nxp__path, sizeof nxp__path, "%s", env);
    } else if (nxp__use_set) {
        if (!strcmp(nxp__use, "none")) return;
        snprintf(nxp__path, sizeof nxp__path, "%s", nxp__use);
    } else if (nxp__exe_dir(dir, sizeof dir)) {
        snprintf(nxp__path, sizeof nxp__path, "%s/nxglue.profile", dir);
    } else {
        return;
    }
    FILE *f = fopen(nxp__path, "rb");
    if (!f) {
        if (env) nxp__say("%s %s: cannot open (NXGLUE_PROFILE, line %u)%s", nxp__path, 0, "");
        else if (nxp__use_set) nxp__say("%s %s: cannot open (the embedder's profile, line %u)%s", nxp__path, 0, "");
        nxp__path[0] = 0;
        return;
    }
    size_t cap = 4096, len = 0;
    char *t = (char *)malloc(cap);
    for (size_t k; t && (k = fread(t + len, 1, cap - len - 1, f)) > 0;) {
        len += k;
        if (len + 1 == cap) { char *u = (char *)realloc(t, cap * 2); if (!u) { free(t); t = NULL; break; } t = u; cap *= 2; }
    }
    fclose(f);
    if (!t) { nxp__path[0] = 0; return; }
    t[len] = 0;
    nxp__text = t;     /* kept for the process: the entries point into it */
    nxp__parse(t);
    nxp__say("%s profile %s (%u values)%s", nxp__path, nxp__n, "");
}

static void nxp__ensure(void) {   /* (startup lookups only: a plain lock is cheap enough and portable) */
    pthread_mutex_lock(&nxp__mu);
    if (!nxp__loaded) nxp__load(), nxp__loaded = 1;
    pthread_mutex_unlock(&nxp__mu);
}

/* ---- the API (static inline: a library that uses part of it builds without warnings) */
static inline void nxglue_profile_set_tag(const char *tag) { if (tag) nxp__tag = tag; }
static inline void nxglue_profile_set_log(void (*log)(const char *line)) { nxp__log = log; }
static inline const NxglueProfileEntry *nxglue_profile_entries(unsigned *count) {
    nxp__ensure();
    if (count) *count = nxp__n;
    return nxp__e;
}
/* the embedder's profile file (one app holding many port units: the selected unit's file), given before the first
 * lookup; NXGLUE_PROFILE still wins. path = a file, "none" = no profile, NULL = the default (the executable's folder).
 * 0 = taken (or this reader already read that same file); -1 = this reader already read another file (nothing
 * changes: the entries handed out point into it; logged); -2 = the path is too long. */
static inline int nxglue_profile_use(const char *path) {
    int rc = 0;
    pthread_mutex_lock(&nxp__mu);
    if (nxp__loaded)   /* (the same choice again is fine) */
        rc = (!path ? !nxp__use_set : !strcmp(path, nxp__path) || (nxp__use_set && !strcmp(path, nxp__use))) ? 0 : -1;
    else if (!path) nxp__use_set = 0, nxp__use[0] = 0;
    else if (strlen(path) >= sizeof nxp__use) rc = -2;
    else snprintf(nxp__use, sizeof nxp__use, "%s", path), nxp__use_set = 1;
    pthread_mutex_unlock(&nxp__mu);
    if (rc == -1) nxp__say("%s %s: given after the profile was read: ignored (line %u)%s", path ? path : "(default)", 0, "");
    return rc;
}
/* the file read ("" none) */
static inline const char *nxglue_profile_path(void) { nxp__ensure(); return nxp__path; }
/* a value: section in lower case, key without case; NULL when not given */
static inline const char *nxglue_profile_get(const char *section, const char *key) {
    unsigned n;
    const NxglueProfileEntry *e = nxglue_profile_entries(&n);
    for (unsigned i = 0; i < n; i++)
        if (!strcmp(e[i].section, section) && !nxp__casecmp(e[i].key, key)) return e[i].value;
    return NULL;
}
/* a library name's profile value: name = "<LIB>_<X>" with lib_prefix "<LIB>_": the section's key X */
static inline const char *nxglue_profile_get_env(const char *section, const char *lib_prefix, const char *name) {
    size_t p = strlen(lib_prefix);
    if (strncmp(name, lib_prefix, p) != 0 || !name[p]) return NULL;
    return nxglue_profile_get(section, name + p);
}
/* the port's environment prefix ([port] prefix, without '_'), or NULL */
static inline const char *nxglue_profile_prefix(void) {
    const char *p = nxglue_profile_get("port", "prefix");
    return p && *p ? p : NULL;
}
/* tests: forget the file; the next lookup reads it again (not thread-safe; tests only) */
static inline void nxglue_profile__test_reload(void) {
    pthread_mutex_lock(&nxp__mu);
    free(nxp__text);
    nxp__text = NULL, nxp__n = 0, nxp__path[0] = 0, nxp__loaded = 0;
    pthread_mutex_unlock(&nxp__mu);
}
#endif /* NXGLUE_PROFILE_IMPL */
#endif
