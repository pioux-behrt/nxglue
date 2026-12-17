/* config.c: the port-side settings aggregator (config.h). Vendored, hash-checked pair: canonical copy gfx-host
 * port/config/, the same bytes in every port. Plain C11 + pthreads; no library is included but settings_desc.h.
 * SPDX-License-Identifier: MIT */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "nxplat_time.h"   // (shared/plat)
#include "config.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

typedef struct CfgL CfgL;
typedef struct Rec {
    CfgL *l;
    const SetdescItem *it;
    char full[96];                   /* section.key */
    char envlib[80], envport[80];    /* GFXHOST_X, MYGAME_X / MYGAME_VK_X ("" none) */
    int32_t val, start;              /* port lists: the stored value; start = the value in effect (restart items) */
    char text[CFG_TEXT_SIZE];        /* the stored value's text form (all types) */
    char *raw_env;                   /* SETDESC_F_RAW_ENV item: the whole environment value (cfg_env), NULL: none */
    char start_text[CFG_TEXT_SIZE];
    char *ini_text;                  /* the ini's own value as read (after alias maps), NULL: none */
    uint32_t origin;
    int locked;                      /* env / command line */
    char locked_by[64];
    int raw;                         /* library item: text kept unparsed until the library sees it (aliases) */
    int menu_hidden;
    int ini_own;                     /* the ini had this item's own key (a migration row never overrides it) */
} Rec;

struct CfgL {
    const SetdescList *st;           /* as given (static list or a port list) */
    const SetdescList *inst;         /* the library's instance list (cfg_bind_library), NULL: none yet */
    SetdescList wrap;
    char section[64];                /* "video" or "input.pad.serial:ABCD" */
    int port, wrapped_ok;
    uint32_t first, n;
};

typedef struct Unk { char section[64]; char *line; } Unk;   /* a line no item and no hook took: kept verbatim */

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static CfgL lists[CFG_MAX_LISTS];
static uint32_t nlists;
static Rec recs[CFG_MAX_ITEMS];
static uint32_t nrecs;
static CfgPort port;
static int have_port, resolved, dirty, ui_open, save_failed;
static uint32_t gen = 1;
static uint64_t last_write, have_written;
static Unk *unk;
static uint32_t nunk;
static char ini_path[1024], ini_read[1024];
static uint64_t (*clock_fn)(void);
static const char *env_pool[CFG_MAX_ITEMS * 2];
static uint32_t nenv_pool;
static char g_prefix[32];   /* the port's env prefix, known from cfg_resolve */
/* the port's env name of an item: P_[VK_]<X>; none for an NXGLUE_<X> item (one env prefix, S2L F1) */
static void env_port_name(char *out, size_t n, const char *prefix, const SetdescItem *it) {
    out[0] = 0;
    if (!prefix || !prefix[0] || !it->env || !*it->env || (it->flags & SETDESC_F_ENV_NXGLUE)) return;
    snprintf(out, n, "%s_%s%s", prefix, (it->flags & SETDESC_F_VK_ALIAS) ? "VK_" : "", it->env);
}

#define LOGF(...) fprintf(stderr, __VA_ARGS__)

/* ---------------------------------------------------------------- small helpers */
static int ieq(const char *a, const char *b) {
    if (!a || !b) return 0;
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return *a == *b;
}
static void cpy(char *d, size_t n, const char *s) { if (n) { snprintf(d, n, "%s", s ? s : ""); } }
static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    return s;
}
static uint64_t now_ms(void) {
    if (clock_fn) return clock_fn();
    return nxplat_now_ns() / 1000000u;
}
static const char *origin_name(uint32_t o) {
    static const char *const n[] = {"default", "port", "ini", "menu", "env", "cli"};
    return o < 6 ? n[o] : "?";
}
static int decimals(int32_t scale) {
    int d = 0;
    while (scale > 1 && scale % 10 == 0) d++, scale /= 10;
    return d;
}
static void int_text(int32_t v, int32_t scale, char *buf, size_t n) {
    if (scale <= 1) { snprintf(buf, n, "%d", (int)v); return; }
    int d = decimals(scale);
    long long a = v < 0 ? -(long long)v : v;
    if (d == 0) { snprintf(buf, n, "%s%lld", v < 0 ? "-" : "", a / scale); return; }  /* (scale not 10^d: whole units) */
    snprintf(buf, n, "%s%lld.%0*lld", v < 0 ? "-" : "", a / scale, d, a % scale);
}
/* "1.25" with scale 100 -> 125; integers; returns 0 on success */
static int int_parse(const char *s, int32_t scale, int32_t *out) {
    if (scale < 1) scale = 1;
    while (*s == ' ') s++;
    int neg = 0;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    if (!(*s >= '0' && *s <= '9') && *s != '.') return -1;
    long long whole = 0, frac = 0, div = 1;
    int digits = 0;
    for (; *s >= '0' && *s <= '9'; s++, digits++) { whole = whole * 10 + (*s - '0'); if (whole > 1000000000LL) return -1; }
    if (*s == '.') {
        for (s++; *s >= '0' && *s <= '9'; s++, digits++) if (div < 1000000000LL) frac = frac * 10 + (*s - '0'), div *= 10;
    }
    while (*s == ' ' || *s == '%') s++;   /* ("75 %": a unit typed by hand) */
    if (*s || !digits) return -1;
    long long v = whole * scale + (frac * scale * 2 + div) / (2 * div);
    if (neg) v = -v;
    if (v < INT32_MIN || v > INT32_MAX) return -1;
    *out = (int32_t)v;
    return 0;
}
static const SetdescChoice *choice_by_value(const SetdescItem *it, int32_t v) {
    for (uint32_t i = 0; i < it->choice_count; i++) if (it->choices[i].value == v) return &it->choices[i];
    return NULL;
}
static int is_text_type(const SetdescItem *it) { return it->type == SETDESC_STRING || it->type == SETDESC_DYNENUM; }

/* text -> value for BOOL / INT / ENUM (generic, from the table). 0 ok; -1 not a form of this item */
static int parse_value(const SetdescItem *it, const char *s, int32_t *v) {
    switch (it->type) {
    case SETDESC_BOOL:
        if (ieq(s, "1") || ieq(s, "true") || ieq(s, "on") || ieq(s, "yes")) { *v = 1; return 0; }
        if (ieq(s, "0") || ieq(s, "false") || ieq(s, "off") || ieq(s, "no")) { *v = 0; return 0; }
        return -1;
    case SETDESC_INT: return int_parse(s, it->scale, v);
    case SETDESC_ENUM:
        for (uint32_t i = 0; i < it->choice_count; i++) if (ieq(s, it->choices[i].text)) { *v = it->choices[i].value; return 0; }
        for (uint32_t i = 0; i < it->choice_count; i++) if (ieq(s, it->choices[i].label)) { *v = it->choices[i].value; return 0; }
        return -1;
    }
    return -1;
}
static void value_text(const SetdescItem *it, int32_t v, char *buf, size_t n) {
    if (it->type == SETDESC_BOOL) snprintf(buf, n, "%d", v ? 1 : 0);
    else if (it->type == SETDESC_INT) int_text(v, it->scale, buf, n);
    else if (it->type == SETDESC_ENUM) { const SetdescChoice *c = choice_by_value(it, v); cpy(buf, n, c ? c->text : ""); }
}

static Rec *rec_by_key(const char *full) {
    for (uint32_t i = 0; i < nrecs; i++) if (!strcmp(recs[i].full, full)) return &recs[i];
    return NULL;
}
static Rec *rec_by_id(CfgL *l, uint32_t id) {
    for (uint32_t i = 0; i < l->n; i++) if (recs[l->first + i].it->id == id) return &recs[l->first + i];
    return NULL;
}
static Rec *rec_in_section(const char *section, const char *key) {
    for (uint32_t i = 0; i < nrecs; i++)
        if (!strcmp(recs[i].l->section, section) && !strcmp(recs[i].it->key, key)) return &recs[i];
    return NULL;
}
static Rec *rec_flat(const char *key) {   /* a key before any section header: items flagged LEGACY_FLAT */
    for (uint32_t i = 0; i < nrecs; i++)
        if ((recs[i].it->flags & SETDESC_F_LEGACY_FLAT) && !strcmp(recs[i].it->key, key)) return &recs[i];
    return NULL;
}

/* store a text into a record of a port list or an unbound library list (no lock taken: callers hold it or run
 * single-threaded at resolve). clamp: ini values are clamped to the range (as v0.2.1 did), menu values refused. */
static int32_t store_text(Rec *r, const char *s, uint32_t origin, int clamp) {
    const SetdescItem *it = r->it;
    if (is_text_type(it)) {
        if (strlen(s) >= CFG_TEXT_SIZE) return SETDESC_E_RANGE;
        cpy(r->text, sizeof r->text, s);
        r->origin = origin, r->raw = 0;
        return SETDESC_OK;
    }
    if (it->type == SETDESC_ACTION) return SETDESC_E_INVALID;
    int32_t v;
    if (parse_value(it, s, &v) != 0) {
        if (!r->l->port) {   /* a library list before its instance: the library parses its own aliases later */
            cpy(r->text, sizeof r->text, s);
            r->origin = origin, r->raw = 1;
            return SETDESC_PENDING;
        }
        return SETDESC_E_RANGE;
    }
    if (it->type == SETDESC_INT && (v < it->min || v > it->max || (it->step > 1 && (v - it->min) % it->step))) {
        if (!clamp) return SETDESC_E_RANGE;   /* (the ini: clamped, and off-step values kept, as v0.2.1 read them) */
        if (v < it->min || v > it->max) v = v < it->min ? it->min : it->max;
    }
    r->val = v, r->raw = 0, r->origin = origin;
    value_text(it, v, r->text, sizeof r->text);
    return SETDESC_OK;
}

/* ---------------------------------------------------------------- lists */
int cfg_add_list(const SetdescList *l, int port_owned) {
    if (!l || l->size < SETDESC_LIST_V1_SIZE || (l->count && l->item_stride < SETDESC_ITEM_V1_SIZE)) {
        LOGF("[config] a settings list was skipped: bad size\n");
        return -1;
    }
    if (l->version != NXGLUE_ABI) {
        LOGF("[config] settings list %s/%s skipped: version %u, this port reads %u (the library runs on its defaults)\n",
             l->owner ? l->owner : "?", l->section ? l->section : "?", (unsigned)l->version, (unsigned)NXGLUE_ABI);
        return -1;
    }
    pthread_mutex_lock(&mu);
    if (nlists >= CFG_MAX_LISTS || nrecs + l->count > CFG_MAX_ITEMS) { pthread_mutex_unlock(&mu); LOGF("[config] too many lists\n"); return -1; }
    CfgL *L = &lists[nlists++];
    memset(L, 0, sizeof *L);
    L->st = l, L->port = port_owned, L->first = nrecs;
    if (l->variant && *l->variant) snprintf(L->section, sizeof L->section, "%s.%s", l->section, l->variant);
    else cpy(L->section, sizeof L->section, l->section);
    for (uint32_t i = 0; i < l->count; i++) {
        const SetdescItem *it = SETDESC_ITEM_AT(l, i);
        if (it->size < SETDESC_ITEM_V1_SIZE || !it->key) continue;
        Rec *r = &recs[nrecs++];
        memset(r, 0, sizeof *r);
        r->l = L, r->it = it;
        snprintf(r->full, sizeof r->full, "%s.%s", L->section, it->key);
        r->val = it->def;
        if (is_text_type(it)) cpy(r->text, sizeof r->text, it->def_text);
        else value_text(it, it->def, r->text, sizeof r->text);
        if (it->env && *it->env) {
            env_port_name(r->envport, sizeof r->envport, g_prefix, it);
            if (!port_owned && (it->flags & SETDESC_F_ENV_NXGLUE)) {
                snprintf(r->envlib, sizeof r->envlib, "NXGLUE_%s", it->env);
            } else if (!port_owned && l->owner) {
                char up[32];
                size_t k = 0;
                for (const char *p = l->owner; *p && k < sizeof up - 1; p++) up[k++] = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p;
                up[k] = 0;
                snprintf(r->envlib, sizeof r->envlib, "%s_%s", up, it->env);
            }
        }
    }
    L->n = nrecs - L->first;
    gen++;
    pthread_mutex_unlock(&mu);
    return 0;
}

int cfg_check(FILE *f) {
    if (!f) f = stderr;
    int bad = 0;
    for (uint32_t i = 0; i < nrecs; i++) {
        const Rec *a = &recs[i];
        if (!a->it->page && a->it->type != SETDESC_ACTION) { fprintf(f, "config-check: %s has no page\n", a->full); bad++; }
        for (uint32_t j = i + 1; j < nrecs; j++) {
            const Rec *b = &recs[j];
            if (!strcmp(a->full, b->full)) { fprintf(f, "config-check: key %s twice (%s, %s)\n", a->full,
                                                     a->l->st->owner, b->l->st->owner); bad++; }
            if (a->it->env && b->it->env && *a->it->env && !strcmp(a->it->env, b->it->env) && a->l != b->l) {
                fprintf(f, "config-check: env suffix %s twice (%s, %s)\n", a->it->env, a->full, b->full);
                bad++;
            }
        }
    }
    return bad;
}

/* ---------------------------------------------------------------- the ini */
static void unk_add(const char *section, const char *line) {
    unk = realloc(unk, sizeof *unk * (nunk + 1));
    cpy(unk[nunk].section, sizeof unk[nunk].section, section);
    unk[nunk].line = line ? strdup(line) : NULL;   /* (NULL: the section header of an unknown section) */
    nunk++;
}
static const char *alias_map(const char *map, const char *val, char *buf, size_t n) {
    if (!map || !*map) return val;
    const char *p = map;
    while (*p) {
        const char *eq = strchr(p, '='), *end = strchr(p, ',');
        if (!end) end = p + strlen(p);
        if (eq && eq < end && (size_t)(eq - p) == strlen(val) && !strncmp(p, val, (size_t)(eq - p))) {
            size_t l = (size_t)(end - eq - 1);
            if (l >= n) l = n - 1;
            memcpy(buf, eq + 1, l), buf[l] = 0;
            return buf;
        }
        p = *end ? end + 1 : end;
    }
    return val;
}
/* The library's ini migration rows (S2L F1c, owner settings-audit-player-merges 12-06): the saved key of a merged or
 * renamed library setting is read as its new key; the new key's own line wins wherever it stands in the file, the old
 * line is dropped and the next save writes the new key only. A map value "" (fps_cap off) stores nothing: the new row
 * keeps its value. Ini only: no environment name and no API key is an alias. */
static const CfgAlias k_migrate[] = {
    {"video.fps_cap", "video.fps_target", 0, "off=,0="},   /* Frame rate cap merged into Frame rate: N -> N */
    {"video.hud_scale", "video.hud_size", 0, "auto=small,0=small,1=small,1.5=medium,2=large"},   /* HUD scale into HUD size */
    {"video.language", "video.menu_language", 0, NULL},     /* the two languages: one name each */
    {"system.language", "system.game_language", 0, NULL},
    {"language", "system.game_language", 0, NULL},          /* (the v0.2.1 flat key) */
};
static int owned_section(const char *s) {
    for (uint32_t i = 0; i < nlists; i++) if (!strcmp(lists[i].section, s)) return 1;
    for (uint32_t i = 0; i < port.extra_section_count; i++) if (!strcmp(port.extra_sections[i], s)) return 1;
    return 0;
}
static void ini_line(const char *section, char *raw) {
    char keep[1024];
    cpy(keep, sizeof keep, raw);
    char *s = trim(raw);
    if (!*s || *s == '#' || *s == ';') { if (*section && !owned_section(section)) unk_add(section, trim(keep)); return; }
    char *eq = strchr(s, '=');
    if (!eq) { unk_add(section, trim(keep)); return; }
    *eq = 0;
    char *key = trim(s), *val = trim(eq + 1);
    char full[160], mapped[CFG_TEXT_SIZE];
    snprintf(full, sizeof full, "%s.%s", section, key);
    Rec *r = *section ? rec_in_section(section, key) : rec_flat(key);
    for (uint32_t a = 0; !r && a < port.ini_alias_count; a++) {
        const CfgAlias *al = &port.ini_aliases[a];
        if (!strcmp(al->old_name, *section ? full : key) || (!*section && !strcmp(al->old_name, key))) {
            r = rec_by_key(al->new_name);
            if (r) val = (char *)alias_map(al->map, val, mapped, sizeof mapped);
        }
    }
    int migrated = 0;
    for (size_t a = 0; !r && a < sizeof k_migrate / sizeof *k_migrate; a++) {
        if (strcmp(k_migrate[a].old_name, *section ? full : key)) continue;
        Rec *m = rec_by_key(k_migrate[a].new_name);
        if (!m) break;                       /* (the list is not in this port: the line stays as it was) */
        dirty = 1;                           /* (the next save writes the new key and drops the old one) */
        if (m->ini_own) return;              /* the new key's own line came first */
        val = (char *)alias_map(k_migrate[a].map, val, mapped, sizeof mapped);
        if (!*val) return;                   /* (no form in the new row: it keeps its value) */
        LOGF("[config] %s = %s: read as %s (a merged or renamed key)\n", k_migrate[a].old_name, val, m->full);
        r = m, migrated = 1;
    }
    if (r) {
        if (!migrated) r->ini_own = 1;
        free(r->ini_text);
        r->ini_text = strdup(val);
        int32_t rc = store_text(r, val, SETDESC_ORIGIN_INI, 1);
        if (rc < 0) LOGF("[config] %s: ini value '%s' is not one of its forms: %s kept\n", r->full, val, r->text);
        return;
    }
    if (port.extra_load && port.extra_load(port.user, section, key, val)) return;
    unk_add(section, trim(keep));   /* (a newer library's key, another tool's note: written back as it was) */
}
static int read_ini(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[1024], section[64] = "";
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) { *e = 0; cpy(section, sizeof section, trim(s + 1)); if (!owned_section(section)) unk_add(section, NULL); continue; }
        }
        ini_line(section, line);
    }
    fclose(f);
    cpy(ini_read, sizeof ini_read, path);
    return 1;
}

int cfg_resolve(const CfgPort *p, const CfgPortDefault *defs, uint32_t ndefs, int argc, char **argv) {
    pthread_mutex_lock(&mu);
    if (resolved) { pthread_mutex_unlock(&mu); return 0; }
    memset(&port, 0, sizeof port);
    if (p) memcpy(&port, p, p->size < sizeof port ? p->size : sizeof port);
    have_port = 1;
    if (port.prefix) cpy(g_prefix, sizeof g_prefix, port.prefix);
    for (uint32_t i = 0; i < nrecs; i++) {   /* the port's env names, now that the prefix is known */
        Rec *r = &recs[i];
        env_port_name(r->envport, sizeof r->envport, port.prefix, r->it);
        for (uint32_t k = 0; k < port.menu_hidden_count; k++) if (!strcmp(port.menu_hidden[k], r->full)) r->menu_hidden = 1;
    }
    pthread_mutex_unlock(&mu);
    int bad = cfg_check(NULL);
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < ndefs; i++) {
        Rec *r = rec_by_key(defs[i].key);
        if (!r) { LOGF("[config] port default for unknown %s\n", defs[i].key); continue; }
        if (store_text(r, defs[i].text, SETDESC_ORIGIN_PORT, 0) < 0) LOGF("[config] port default %s = %s refused\n", r->full, defs[i].text);
    }
    const char *alt = port.ini_env ? getenv(port.ini_env) : NULL;
    cpy(ini_path, sizeof ini_path, alt && *alt ? alt : port.ini_name ? port.ini_name : "settings.ini");
    if (!read_ini(ini_path) && !(alt && *alt))
        for (uint32_t i = 0; i < port.old_ini_count; i++)
            if (read_ini(port.old_ini_names[i])) { LOGF("[config] read the old settings file %s (saved as %s)\n", port.old_ini_names[i], ini_path); break; }
    for (uint32_t i = 0; i < nrecs; i++) {
        Rec *r = &recs[i];
        const char *names[2] = {r->envport, r->envlib};   /* the port's own name wins when both are set (owner 11-20) */
        for (int k = 0; k < 2; k++) {
            if (!names[k][0]) continue;
            const char *v = getenv(names[k]);
            if (!v) continue;
            if ((r->it->flags & SETDESC_F_RAW_ENV) && is_text_type(r->it) && strlen(v) >= CFG_TEXT_SIZE) {   /* long text: keep it whole for cfg_env, the store holds the cut text */
                char *dup = strdup(v);
                if (dup) {
                    free(r->raw_env), r->raw_env = dup;
                    cpy(r->text, sizeof r->text, v);
                    r->origin = SETDESC_ORIGIN_ENV, r->raw = 0;
                    r->locked = 1;
                    cpy(r->locked_by, sizeof r->locked_by, names[k]);
                    break;
                }
            }
            if (store_text(r, v, SETDESC_ORIGIN_ENV, 0) < 0) { LOGF("[config] %s=%s is not a value of %s: ignored\n", names[k], v, r->full); continue; }
            r->locked = 1;
            cpy(r->locked_by, sizeof r->locked_by, names[k]);
            break;
        }
    }
    for (int a = 1; argv && a + 1 < argc; a++) {
        if (strcmp(argv[a], "--set")) continue;
        char kv[512];
        cpy(kv, sizeof kv, argv[++a]);
        char *eq = strchr(kv, '=');
        if (!eq) continue;
        *eq = 0;
        Rec *r = rec_by_key(trim(kv));
        if (!r) { LOGF("[config] --set %s: no such setting\n", kv); continue; }
        if (store_text(r, trim(eq + 1), SETDESC_ORIGIN_CLI, 0) < 0) { LOGF("[config] --set %s: bad value\n", kv); continue; }
        r->locked = 1;
        cpy(r->locked_by, sizeof r->locked_by, "--set");
    }
    for (uint32_t i = 0; i < nrecs; i++) recs[i].start = recs[i].val, cpy(recs[i].start_text, CFG_TEXT_SIZE, recs[i].text);
    nenv_pool = 0;
    for (uint32_t i = 0; i < nrecs && nenv_pool < sizeof env_pool / sizeof *env_pool; i++)
        if (recs[i].envport[0]) env_pool[nenv_pool++] = recs[i].envport;
    for (uint32_t i = 0; i < nlists; i++) if (lists[i].port) lists[i].wrapped_ok = 1;
    resolved = 1;
    gen++;
    pthread_mutex_unlock(&mu);
    return bad ? -1 : 0;
}

/* ---------------------------------------------------------------- the wrapped callbacks */
static const SetdescList *src(CfgL *l) { return l->inst ? l->inst : l->st; }
static int has_cb(CfgL *l) { return l->inst != NULL; }

static int32_t dyn_list(CfgL *l, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    const SetdescList *s = src(l);
    if (!s->choices) { *n = 0; return SETDESC_OK; }
    return s->choices(s->ctx, id, out, cap, n);
}
/* DYNENUM: the index of the stored text among the choices now, -1 when it is not listed */
static int32_t dyn_index(CfgL *l, Rec *r) {
    SetdescDynChoice c[32];
    uint32_t n = 0;
    if (dyn_list(l, r->it->id, c, 32, &n) != SETDESC_OK) return -1;
    for (uint32_t i = 0; i < n && i < 32; i++) if (!strcmp(c[i].text, r->text)) return c[i].value;
    return r->text[0] ? -1 : 0;
}

static int32_t w_get_locked(CfgL *l, uint32_t id, int32_t *v) {
    Rec *r = rec_by_id(l, id);
    if (!r || !v) return SETDESC_E_INVALID;
    if (has_cb(l)) return l->inst->get(l->inst->ctx, id, v);
    if (r->it->type == SETDESC_DYNENUM) { *v = dyn_index(l, r); return SETDESC_OK; }
    if (is_text_type(r->it) || r->it->type == SETDESC_ACTION) { *v = 0; return r->it->type == SETDESC_ACTION ? SETDESC_OK : SETDESC_E_INVALID; }
    *v = r->val;
    return SETDESC_OK;
}
static int32_t w_get(void *ctx, uint32_t id, int32_t *v) {
    pthread_mutex_lock(&mu);
    int32_t r = w_get_locked((CfgL *)ctx, id, v);
    pthread_mutex_unlock(&mu);
    return r;
}
static int32_t w_get_text_locked(CfgL *l, uint32_t id, char *buf, uint32_t n) {
    Rec *r = rec_by_id(l, id);
    if (!r) return SETDESC_E_INVALID;
    if (has_cb(l)) return l->inst->get_text(l->inst->ctx, id, buf, n);
    size_t len = strlen(r->text);
    if (buf && n) { size_t c = len < n - 1 ? len : n - 1; memcpy(buf, r->text, c); buf[c] = 0; }
    return (int32_t)len;
}
static int32_t w_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    pthread_mutex_lock(&mu);
    int32_t r = w_get_text_locked((CfgL *)ctx, id, buf, n);
    pthread_mutex_unlock(&mu);
    return r;
}
static void changed(CfgL *l, Rec *r) {
    if (!(r->it->flags & SETDESC_F_NO_PERSIST)) dirty = 1;
    gen++;
    (void)l;
}
static void notify(CfgL *l, uint32_t id) {
    if (port.changed) port.changed(port.user, l->st, id);
}
/* a library list: refresh our copy of its text (for cfg_text / cfg_env / saving) */
static void pull(CfgL *l, Rec *r) {
    if (!has_cb(l)) return;
    char b[CFG_TEXT_SIZE];
    if (l->inst->get_text(l->inst->ctx, r->it->id, b, sizeof b) >= 0) cpy(r->text, sizeof r->text, b), r->raw = 0;
    int32_t v;
    if (!is_text_type(r->it) && l->inst->get(l->inst->ctx, r->it->id, &v) == SETDESC_OK) r->val = v;
}
static int32_t w_set_core(CfgL *l, uint32_t id, int32_t v, const char *text, uint32_t origin) {
    Rec *r = rec_by_id(l, id);
    if (!r) return SETDESC_E_INVALID;
    if (r->locked && origin < SETDESC_ORIGIN_ENV) return SETDESC_E_LOCKED;
    int32_t rc;
    if (has_cb(l)) {
        rc = text ? l->inst->set_text(l->inst->ctx, id, text, origin) : l->inst->set(l->inst->ctx, id, v, origin);
        if (rc >= 0) { r->origin = origin; pull(l, r); }
        return rc;
    }
    const SetdescItem *it = r->it;
    if (text) {
        if (it->type == SETDESC_ACTION) return SETDESC_E_INVALID;
        rc = store_text(r, text, origin, 0);
        return rc < 0 ? rc : (it->flags & SETDESC_F_RESTART) && strcmp(r->text, r->start_text) ? SETDESC_PENDING : SETDESC_OK;
    }
    switch (it->type) {
    case SETDESC_BOOL: if (v != 0 && v != 1) return SETDESC_E_RANGE; break;
    case SETDESC_INT: if (v < it->min || v > it->max || (it->step > 1 && (v - it->min) % it->step)) return SETDESC_E_RANGE; break;
    case SETDESC_ENUM: if (!choice_by_value(it, v)) return SETDESC_E_RANGE; break;
    case SETDESC_DYNENUM: {
        SetdescDynChoice c[32];
        uint32_t n = 0;
        dyn_list(l, id, c, 32, &n);
        for (uint32_t i = 0; i < n && i < 32; i++)
            if (c[i].value == v) { cpy(r->text, sizeof r->text, c[i].text); r->origin = origin; return SETDESC_OK; }
        return SETDESC_E_RANGE;
    }
    case SETDESC_ACTION: r->origin = origin; return SETDESC_OK;   /* (the changed hook runs it) */
    default: return SETDESC_E_INVALID;
    }
    r->val = v, r->origin = origin;
    value_text(it, v, r->text, sizeof r->text);
    return (it->flags & SETDESC_F_RESTART) && v != r->start ? SETDESC_PENDING : SETDESC_OK;
}
static int32_t w_set_any(CfgL *l, uint32_t id, int32_t v, const char *text, uint32_t origin) {
    pthread_mutex_lock(&mu);
    Rec *r = rec_by_id(l, id);
    char before[CFG_TEXT_SIZE] = "";
    if (r) cpy(before, sizeof before, r->text);
    int32_t rc = w_set_core(l, id, v, text, origin);
    int ch = rc >= 0 && r && (strcmp(before, r->text) || r->it->type == SETDESC_ACTION);
    if (ch) changed(l, r);
    pthread_mutex_unlock(&mu);
    if (ch) notify(l, id);
    return rc;
}
static int32_t w_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) { return w_set_any((CfgL *)ctx, id, v, NULL, origin); }
static int32_t w_set_text(void *ctx, uint32_t id, const char *t, uint32_t origin) {
    if (!t) return SETDESC_E_INVALID;
    return w_set_any((CfgL *)ctx, id, 0, t, origin);
}
static int32_t state_locked(CfgL *l, uint32_t id, SetdescState *out, int for_menu) {
    Rec *r = rec_by_id(l, id);
    if (!r || !out || out->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    SetdescState s = {.size = sizeof s, .available = 1};
    const SetdescList *sl = src(l);
    if (sl->state) { SetdescState t = {.size = sizeof t, .available = 1}; if (sl->state(sl->ctx, id, &t) == SETDESC_OK) s = t; }
    s.size = sizeof s;
    s.origin = r->origin;
    if (r->locked) s.locked = 1;
    if (!has_cb(l) && (r->it->flags & SETDESC_F_RESTART)) s.pending = strcmp(r->text, r->start_text) != 0;
    if (for_menu && r->menu_hidden) s.available = 0;
    uint32_t n = out->size < sizeof s ? out->size : (uint32_t)sizeof s;
    uint32_t keep = out->size;
    memcpy(out, &s, n);
    out->size = keep;
    return SETDESC_OK;
}
static int32_t w_state(void *ctx, uint32_t id, SetdescState *out) {
    pthread_mutex_lock(&mu);
    int32_t r = state_locked((CfgL *)ctx, id, out, 1);
    pthread_mutex_unlock(&mu);
    return r;
}
static int32_t w_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    CfgL *l = (CfgL *)ctx;
    Rec *r = rec_by_id(l, id);
    if (!n || !r || r->it->type != SETDESC_DYNENUM) return SETDESC_E_INVALID;
    return dyn_list(l, id, out, cap, n);   /* (no lock: the producer's choices are thread-safe by contract) */
}
static uint32_t w_generation(void *ctx) {
    CfgL *l = (CfgL *)ctx;
    const SetdescList *s = src(l);
    return gen + (s->generation ? s->generation(s->ctx) : 0u);
}
static void make_wrap(CfgL *l) {
    const SetdescList *s = src(l);
    l->wrap = *s;
    l->wrap.size = (uint32_t)sizeof(SetdescList);
    l->wrap.ctx = l;
    l->wrap.get = w_get, l->wrap.set = w_set, l->wrap.get_text = w_get_text, l->wrap.set_text = w_set_text;
    l->wrap.state = w_state, l->wrap.choices = w_choices, l->wrap.generation = w_generation;
    if (l->port && g_prefix[0]) {   /* a port list's owner, as a menu shows it ("set by MYGAME_VOLUME", not <PORT>_) */
        static char owner[sizeof g_prefix];
        for (size_t k = 0; k < sizeof owner - 1 && g_prefix[k]; k++)
            owner[k] = (char)(g_prefix[k] >= 'A' && g_prefix[k] <= 'Z' ? g_prefix[k] + 32 : g_prefix[k]);
        l->wrap.owner = owner;
    }
}

const SetdescList *cfg_bind_library(const SetdescList *in) {
    if (!in || in->size < SETDESC_LIST_V1_SIZE || in->version != NXGLUE_ABI || !in->get || !in->set || !in->get_text ||
        !in->set_text || !in->state) return NULL;
    pthread_mutex_lock(&mu);
    CfgL *l = NULL;
    for (uint32_t i = 0; i < nlists; i++)
        if (!lists[i].port && lists[i].st->owner && in->owner && !strcmp(lists[i].st->owner, in->owner) &&
            lists[i].st->section && in->section && !strcmp(lists[i].st->section, in->section)) l = &lists[i];
    if (!l) { pthread_mutex_unlock(&mu); return NULL; }
    l->inst = in;
    /* the resolved values go in with their origins; the library's own env lock wins over the ini (same name) */
    for (uint32_t i = 0; i < l->n; i++) {
        Rec *r = &recs[l->first + i];
        if (r->origin == SETDESC_ORIGIN_DEFAULT) { pull(l, r); continue; }
        int32_t rc = in->set_text(in->ctx, r->it->id, r->text, r->origin);
        if (rc == SETDESC_E_LOCKED) {
            SetdescState s = {.size = sizeof s};
            in->state(in->ctx, r->it->id, &s);
            r->origin = s.origin ? s.origin : SETDESC_ORIGIN_ENV, r->locked = 1;
            if (!r->locked_by[0]) cpy(r->locked_by, sizeof r->locked_by, r->envlib);
        } else if (rc < 0)
            LOGF("[config] %s = %s (%s): refused by %s (%d), its default stays\n", r->full, r->text, origin_name(r->origin), in->owner, (int)rc);
        pull(l, r);
        r->start = r->val, cpy(r->start_text, CFG_TEXT_SIZE, r->text);
    }
    make_wrap(l);
    l->wrapped_ok = 1;
    gen++;
    pthread_mutex_unlock(&mu);
    return &l->wrap;
}
const SetdescList *cfg_wrapped(uint32_t i) {
    pthread_mutex_lock(&mu);
    const SetdescList *r = NULL;
    if (i < nlists && lists[i].wrapped_ok) {
        if (lists[i].wrap.ctx != &lists[i]) make_wrap(&lists[i]);
        r = &lists[i].wrap;
    }
    pthread_mutex_unlock(&mu);
    return r;
}
uint32_t cfg_list_count(void) { return nlists; }

/* ---------------------------------------------------------------- the port's reads */
int32_t cfg_int(const char *key, int32_t def) {
    pthread_mutex_lock(&mu);
    Rec *r = rec_by_key(key);
    int32_t v = def;
    if (r) { if (has_cb(r->l)) pull(r->l, r); if (!is_text_type(r->it) && !r->raw) v = r->val; }
    pthread_mutex_unlock(&mu);
    return v;
}
const char *cfg_text(const char *key, char *buf, uint32_t n) {
    pthread_mutex_lock(&mu);
    Rec *r = rec_by_key(key);
    if (r) { if (has_cb(r->l)) pull(r->l, r); cpy(buf, n, r->text); }
    pthread_mutex_unlock(&mu);
    return r ? buf : NULL;
}
const char *cfg_env(const char *suffix) {
    if (!resolved || !suffix) return NULL;
    pthread_mutex_lock(&mu);
    const char *res = NULL;
    for (uint32_t i = 0; i < nrecs; i++) {
        Rec *r = &recs[i];
        if (!r->it->env || strcmp(r->it->env, suffix)) continue;
        if (r->origin > SETDESC_ORIGIN_PORT) res = r->raw_env && r->origin == SETDESC_ORIGIN_ENV ? r->raw_env : r->text;
        break;
    }
    pthread_mutex_unlock(&mu);
    return res;
}
int cfg_env_known(const char *suffix) {
    int k = 0;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < nrecs && !k; i++) k = recs[i].it->env && suffix && !strcmp(recs[i].it->env, suffix);
    pthread_mutex_unlock(&mu);
    return k;
}
uint32_t cfg_origin(const char *key) {
    pthread_mutex_lock(&mu);
    Rec *r = rec_by_key(key);
    uint32_t o = r ? r->origin : 0;
    pthread_mutex_unlock(&mu);
    return o;
}
const char *cfg_locked_by(const char *key) {
    Rec *r = rec_by_key(key);
    return r ? r->locked_by : "";
}
uint32_t cfg_env_names(const char **out, uint32_t cap, int port_lists_only) {
    uint32_t n = 0;
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < nrecs; i++) {
        if (!recs[i].envport[0]) env_port_name(recs[i].envport, sizeof recs[i].envport, g_prefix, recs[i].it);
        if (!recs[i].envport[0] || (port_lists_only && !recs[i].l->port)) continue;
        if (n < cap && out) out[n] = recs[i].envport;
        n++;
    }
    pthread_mutex_unlock(&mu);
    return n;
}

/* ---------------------------------------------------------------- saving */
void cfg_mark_dirty(void) { pthread_mutex_lock(&mu); dirty = 1; gen++; pthread_mutex_unlock(&mu); }
const char *cfg_ini_path(void) { return ini_path; }
void cfg_set_clock(uint64_t (*f)(void)) { clock_fn = f; }

/* what the ini holds for r: its value, or for env / command-line locked and never-persisted items the ini's own
 * text (NULL: write nothing) */
static const char *save_text(Rec *r) {
    if (r->it->type == SETDESC_ACTION) return NULL;
    if (r->locked || (r->it->flags & SETDESC_F_NO_PERSIST)) return r->ini_text;
    if (has_cb(r->l)) pull(r->l, r);
    return r->text;
}
static const char *write_form(const Rec *r, const char *t, char *buf, size_t n) {   /* port.ini_write_maps */
    for (uint32_t a = 0; a < port.ini_write_map_count; a++)
        if (port.ini_write_maps[a].old_name && !strcmp(port.ini_write_maps[a].old_name, r->full))
            return alias_map(port.ini_write_maps[a].map, t, buf, n);
    return t;
}
static void write_section(FILE *f, const char *sec) {
    char form[CFG_TEXT_SIZE];
    for (uint32_t i = 0; i < nrecs; i++) {
        Rec *r = &recs[i];
        if (strcmp(r->l->section, sec)) continue;
        const char *t = save_text(r);
        if (t) fprintf(f, "%s = %s\n", r->it->key, write_form(r, t, form, sizeof form));
    }
    for (uint32_t i = 0; i < nunk; i++) if (unk[i].line && !strcmp(unk[i].section, sec)) fprintf(f, "%s\n", unk[i].line);
    if (port.extra_save) port.extra_save(port.user, sec, f);
}
static int save_locked(const char *why) {   /* why: for the log line (the debounce is visible in a run's log) */
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", ini_path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        if (!save_failed) LOGF("[config] cannot write %s (%s): settings are not saved, the game goes on\n", tmp, strerror(errno));
        save_failed = 1;
        return -1;
    }
    fprintf(f, "# %s\n", port.header ? port.header : "settings");
    for (uint32_t i = 0; i < nunk; i++) if (unk[i].line && !unk[i].section[0]) fprintf(f, "%s\n", unk[i].line);
    if (port.extra_save) port.extra_save(port.user, "", f);
    const char *done[CFG_MAX_LISTS + 32];
    uint32_t nd = 0;
    for (uint32_t i = 0; i < nlists; i++) {
        int seen = 0;
        for (uint32_t k = 0; k < nd; k++) if (!strcmp(done[k], lists[i].section)) seen = 1;
        if (seen) continue;
        done[nd++] = lists[i].section;
        fprintf(f, "\n[%s]\n", lists[i].section);
        write_section(f, lists[i].section);
    }
    for (uint32_t i = 0; i < port.extra_section_count && nd < sizeof done / sizeof *done; i++) {
        int seen = 0;
        for (uint32_t k = 0; k < nd; k++) if (!strcmp(done[k], port.extra_sections[i])) seen = 1;
        if (seen) continue;
        done[nd++] = port.extra_sections[i];
        fprintf(f, "\n[%s]\n", port.extra_sections[i]);
        if (port.extra_save) port.extra_save(port.user, port.extra_sections[i], f);
    }
    for (uint32_t i = 0; i < nunk; i++) {   /* unknown sections, verbatim, in their order */
        if (unk[i].line || !unk[i].section[0]) continue;
        fprintf(f, "\n[%s]\n", unk[i].section);
        for (uint32_t j = i + 1; j < nunk; j++) if (unk[j].line && !strcmp(unk[j].section, unk[i].section)) fprintf(f, "%s\n", unk[j].line);
    }
    int bad = ferror(f) != 0;
    bad |= fclose(f) != 0;
#ifdef _WIN32
    if (!bad && !MoveFileExA(tmp, ini_path, MOVEFILE_REPLACE_EXISTING)) bad = 1;
#else
    if (!bad && rename(tmp, ini_path) != 0) bad = 1;
#endif
    if (bad) {
        if (!save_failed) LOGF("[config] cannot write %s: settings are not saved, the game goes on\n", ini_path);
        save_failed = 1;
        remove(tmp);
        return -1;
    }
    dirty = 0;
    last_write = now_ms(), have_written = 1;
    LOGF("[config] saved %s (%s)\n", ini_path, why);
    return 0;
}
static int save_now(const char *why) {
    pthread_mutex_lock(&mu);
    int r = dirty && resolved ? save_locked(why) : 0;
    pthread_mutex_unlock(&mu);
    return r;
}
int cfg_save_now(void) { return save_now("now"); }
void cfg_tick(uint64_t t) {
    pthread_mutex_lock(&mu);
    if (dirty && resolved && (!have_written || t - last_write >= 2000u)) save_locked(have_written ? "2 s debounce" : "first change");
    pthread_mutex_unlock(&mu);
}
void cfg_ui_event(uint32_t ev) {
    pthread_mutex_lock(&mu);
    if (ev == CFG_UI_OPENED) ui_open = 1;
    if (ev == CFG_UI_CLOSED) ui_open = 0;
    gen++;
    pthread_mutex_unlock(&mu);
    if (port.ui) port.ui(port.user, ev);
    if (ev == CFG_UI_CLOSED) save_now("menu closed");
}
void cfg_shutdown(void) { save_now("quit"); }

/* ---------------------------------------------------------------- --list-settings */
static void flags_text(const SetdescItem *it, char *b, size_t n) {
    b[0] = 0;
    static const struct { uint32_t f; const char *s; } fl[] = {{SETDESC_F_RESTART, "restart"}, {SETDESC_F_NO_PERSIST, "no-persist"},
        {SETDESC_F_LEGACY_FLAT, "legacy"}, {SETDESC_F_BENCH_FIXED, "bench-fixed"}, {SETDESC_F_REBUILD, "rebuild"}};
    for (size_t i = 0; i < sizeof fl / sizeof *fl; i++)
        if (it->flags & fl[i].f) { size_t l = strlen(b); snprintf(b + l, n - l, "%s%s", l ? "," : "", fl[i].s); }
}
int cfg_list_settings(FILE *f) {
    pthread_mutex_lock(&mu);
    fprintf(f, "# settings: %s; %u lists, %u items; precedence default < port < ini < env < --set\n", ini_path,
            (unsigned)nlists, (unsigned)nrecs);
    if (ini_read[0] && strcmp(ini_read, ini_path)) fprintf(f, "#   (read from %s)\n", ini_read);
    static const char *const aud[] = {"?", "player", "advanced", "debug"};
    for (uint32_t i = 0; i < nlists; i++) {
        CfgL *l = &lists[i];
        fprintf(f, "[%s]  # %s\n", l->section, l->st->owner ? l->st->owner : "?");
        for (uint32_t k = 0; k < l->n; k++) {
            Rec *r = &recs[l->first + k];
            if (has_cb(l)) pull(l, r);
            char fb[64];
            flags_text(r->it, fb, sizeof fb);
            fprintf(f, "%-28s = %-14s # %s%s%s; %s, %s", r->it->key, r->text, origin_name(r->origin),
                    r->locked ? " locked by " : "", r->locked ? r->locked_by : "",
                    r->it->audience <= 3 ? aud[r->it->audience] : "?", r->it->page ? r->it->page : "-");
            if (r->envlib[0] || r->envport[0])
                fprintf(f, "; env %s%s%s", r->envlib, r->envlib[0] && r->envport[0] ? " | " : "", r->envport);
            if (fb[0]) fprintf(f, "; %s", fb);
            if (r->raw) fprintf(f, "; (the library parses it)");
            fprintf(f, "\n");
        }
    }
    pthread_mutex_unlock(&mu);
    return 0;
}
void cfg_log_effective(FILE *f, int all) {
    pthread_mutex_lock(&mu);
    uint32_t n = 0;
    for (uint32_t i = 0; i < nrecs; i++) {
        Rec *r = &recs[i];
        if (has_cb(r->l)) pull(r->l, r);
        if (!all && r->origin == SETDESC_ORIGIN_DEFAULT) continue;
        fprintf(f, "[config] %s = %s (%s%s%s)\n", r->full, r->text, origin_name(r->origin), r->locked ? ", set by " : "",
                r->locked ? r->locked_by : "");
        n++;
    }
    fprintf(f, "[config] %u of %u settings not at their default; file %s\n", (unsigned)n, (unsigned)nrecs, ini_path);
    pthread_mutex_unlock(&mu);
}

/* ---------------------------------------------------------------- the flat API */
static uint32_t page_ids(const char **out, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < port.page_count && n < cap; i++) out[n++] = port.pages[i].id;
    for (uint32_t i = 0; i < nrecs && n < cap; i++) {
        const char *p = recs[i].it->page;
        if (!p) continue;
        int seen = 0;
        for (uint32_t k = 0; k < n; k++) if (!strcmp(out[k], p)) seen = 1;
        if (!seen) out[n++] = p;
    }
    return n;
}
uint32_t cfg_page_count(void) {
    const char *ids[64];
    pthread_mutex_lock(&mu);
    uint32_t n = page_ids(ids, 64);
    pthread_mutex_unlock(&mu);
    return n;
}
int32_t cfg_page_at(uint32_t i, char *id, uint32_t idn, char *title, uint32_t tn, uint32_t *max_aud) {
    const char *ids[64];
    pthread_mutex_lock(&mu);
    uint32_t n = page_ids(ids, 64);
    int32_t rc = SETDESC_E_INVALID;
    if (i < n) {
        rc = SETDESC_OK;
        if (id) cpy(id, idn, ids[i]);
        const char *t = NULL;
        uint32_t ma = SETDESC_AUD_PLAYER;
        for (uint32_t k = 0; k < port.page_count; k++) if (!strcmp(port.pages[k].id, ids[i])) t = port.pages[k].title, ma = port.pages[k].max_audience;
        if (title) {
            if (t) cpy(title, tn, t);
            else {   /* "hud_extra" -> "Hud extra", as the menu does */
                cpy(title, tn, ids[i]);
                for (char *p = title; *p; p++) if (*p == '_') *p = ' ';
                if (title[0] >= 'a' && title[0] <= 'z') title[0] = (char)(title[0] - 32);
            }
        }
        if (max_aud) *max_aud = ma;
    }
    pthread_mutex_unlock(&mu);
    return rc;
}
static uint32_t page_items(const char *page, Rec **out, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < nrecs; i++)
        if (recs[i].it->page && !strcmp(recs[i].it->page, page) && n < cap) out[n++] = &recs[i];
    for (uint32_t i = 1; i < n; i++)   /* by order; list order breaks ties (insertion sort: stable) */
        for (uint32_t k = i; k > 0 && out[k - 1]->it->order > out[k]->it->order; k--) { Rec *t = out[k]; out[k] = out[k - 1]; out[k - 1] = t; }
    return n;
}
uint32_t cfg_page_item_count(const char *page) {
    static Rec *tmp[CFG_MAX_ITEMS];
    if (!page) return 0;
    pthread_mutex_lock(&mu);
    uint32_t n = page_items(page, tmp, CFG_MAX_ITEMS);
    pthread_mutex_unlock(&mu);
    return n;
}
int32_t cfg_page_item_key(const char *page, uint32_t i, char *key, uint32_t kn) {
    static Rec *tmp[CFG_MAX_ITEMS];
    if (!page || !key) return SETDESC_E_INVALID;
    pthread_mutex_lock(&mu);
    uint32_t n = page_items(page, tmp, CFG_MAX_ITEMS);
    int32_t rc = i < n ? (cpy(key, kn, tmp[i]->full), SETDESC_OK) : SETDESC_E_INVALID;
    pthread_mutex_unlock(&mu);
    return rc;
}
int32_t cfg_item_info(const char *key, CfgItemInfo *out) {
    if (!key || !out || out->size < sizeof *out) return SETDESC_E_INVALID;
    pthread_mutex_lock(&mu);
    Rec *r = rec_by_key(key);
    if (!r) { pthread_mutex_unlock(&mu); return SETDESC_E_INVALID; }
    const SetdescItem *it = r->it;
    CfgItemInfo o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    o.type = it->type, o.flags = it->flags, o.audience = it->audience, o.order = it->order;
    o.min = it->min, o.max = it->max, o.step = it->step, o.def = it->def, o.scale = it->scale;
    o.choice_count = it->choice_count;
    if (it->type == SETDESC_DYNENUM) { uint32_t n = 0; dyn_list(r->l, it->id, NULL, 0, &n); o.choice_count = n; }
    cpy(o.key, sizeof o.key, r->full), cpy(o.label, sizeof o.label, it->label), cpy(o.page, sizeof o.page, it->page);
    cpy(o.unit, sizeof o.unit, it->unit), cpy(o.help, sizeof o.help, it->help);
    pthread_mutex_unlock(&mu);
    *out = o;
    return SETDESC_OK;
}
int32_t cfg_item_state(const char *key, CfgItemState *out) {
    if (!key || !out || out->size < sizeof *out) return SETDESC_E_INVALID;
    pthread_mutex_lock(&mu);
    Rec *r = rec_by_key(key);
    if (!r) { pthread_mutex_unlock(&mu); return SETDESC_E_INVALID; }
    SetdescState s = {.size = sizeof s};
    state_locked(r->l, r->it->id, &s, 0);
    CfgItemState o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    o.origin = s.origin, o.locked = s.locked, o.pending = s.pending, o.hidden = !s.available;
    o.restart = (r->it->flags & SETDESC_F_RESTART) != 0;
    cpy(o.locked_by, sizeof o.locked_by, r->locked ? r->locked_by : "");
    pthread_mutex_unlock(&mu);
    *out = o;
    return SETDESC_OK;
}
int32_t cfg_choice(const char *key, uint32_t i, int32_t *value, char *label, uint32_t ln, char *text, uint32_t tn) {
    pthread_mutex_lock(&mu);
    Rec *r = key ? rec_by_key(key) : NULL;
    int32_t rc = SETDESC_E_INVALID;
    if (r && r->it->type == SETDESC_ENUM && i < r->it->choice_count) {
        const SetdescChoice *c = &r->it->choices[i];
        if (value) *value = c->value;
        if (label) cpy(label, ln, c->label);
        if (text) cpy(text, tn, c->text);
        rc = SETDESC_OK;
    } else if (r && r->it->type == SETDESC_DYNENUM) {
        CfgL *l = r->l;
        pthread_mutex_unlock(&mu);
        SetdescDynChoice c[64];
        uint32_t n = 0;
        if (dyn_list(l, r->it->id, c, 64, &n) == SETDESC_OK && i < n && i < 64) {
            if (value) *value = c[i].value;
            if (label) cpy(label, ln, c[i].label);
            if (text) cpy(text, tn, c[i].text);
            return SETDESC_OK;
        }
        return SETDESC_E_INVALID;
    }
    pthread_mutex_unlock(&mu);
    return rc;
}
static CfgL *list_of(const char *key, uint32_t *id) {
    pthread_mutex_lock(&mu);
    Rec *r = key ? rec_by_key(key) : NULL;
    CfgL *l = r ? r->l : NULL;
    if (r) *id = r->it->id;
    pthread_mutex_unlock(&mu);
    return l;
}
int32_t cfg_get(const char *key, int32_t *v) { uint32_t id; CfgL *l = list_of(key, &id); return l ? w_get(l, id, v) : SETDESC_E_INVALID; }
int32_t cfg_set(const char *key, int32_t v) { uint32_t id; CfgL *l = list_of(key, &id); return l ? w_set(l, id, v, SETDESC_ORIGIN_MENU) : SETDESC_E_INVALID; }
int32_t cfg_get_text(const char *key, char *b, uint32_t n) { uint32_t id; CfgL *l = list_of(key, &id); return l ? w_get_text(l, id, b, n) : SETDESC_E_INVALID; }
int32_t cfg_set_text(const char *key, const char *t) { uint32_t id; CfgL *l = list_of(key, &id); return l ? w_set_text(l, id, t, SETDESC_ORIGIN_MENU) : SETDESC_E_INVALID; }
uint32_t cfg_generation(void) {
    pthread_mutex_lock(&mu);
    uint32_t g = gen;
    for (uint32_t i = 0; i < nlists; i++) { const SetdescList *s = src(&lists[i]); if (lists[i].inst && s->generation) g += s->generation(s->ctx); }
    pthread_mutex_unlock(&mu);
    return g;
}

void cfg_reset_for_tests(void) {
    pthread_mutex_lock(&mu);
    for (uint32_t i = 0; i < nrecs; i++) free(recs[i].ini_text);
    for (uint32_t i = 0; i < nunk; i++) free(unk[i].line);
    free(unk);
    unk = NULL, nunk = 0, g_prefix[0] = 0, nrecs = 0, nlists = 0, resolved = 0, dirty = 0, ui_open = 0, save_failed = 0, have_port = 0;
    have_written = 0, last_write = 0, ini_read[0] = 0, ini_path[0] = 0;
    memset(&port, 0, sizeof port);
    gen++;
    pthread_mutex_unlock(&mu);
}
