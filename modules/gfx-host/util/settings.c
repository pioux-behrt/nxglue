// gfx-host util: the settings snapshot from the environment, and a port's defaults layered under it with their origin
// (gfxhost_util.h). Port side: this is
// where a port's environment knobs, under their new GFXHOST_* names or old names through aliases, become
// GfxhostConfig.settings.
// SPDX-License-Identifier: MIT
#include "../src/nvn/nxglue_debug.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"
#define NXGLUE_PROFILE_IMPL
#include "nxglue_profile.h"   // the port profile, nxglue.profile section [nvn] (framework CONTRACTS 3.1)

extern char **environ;
extern const GfxhostSettingInfo gfxhost__setting_info[];   // (generated: tools/gen_settings.sh c)
extern const uint32_t gfxhost__setting_info_count;

// environ, as the walk below: one source for both passes, and the same answer getenv gives. This is the port side
// (libgfxhost_util.a): reading the environment is its job. The core never does (tests/b2/check_sources.sh, F5.4).
static const char *env_value(const char *name) {
    size_t l = strlen(name);
    for (char **e = environ; e && *e; e++)
        if (strncmp(*e, name, l) == 0 && (*e)[l] == '=') return *e + l + 1;
    return NULL;
}

static int has_key(const GfxhostSetting *s, uint32_t n, const char *key, size_t key_len) {
    for (uint32_t i = 0; i < n; i++)
        if (strlen(s[i].key) == key_len && memcmp(s[i].key, key, key_len) == 0) return 1;
    return 0;
}

// a port value only (GFXHOST_SETTING_INFO_PORT_ONLY): the port profile or the port's compiled defaults, never the
// environment
static int port_only(const GfxhostSettingInfo *e) { return e && (e->flags & GFXHOST_SETTING_INFO_PORT_ONLY); }
static int port_only_name(const char *name, size_t len) {
    char nm[96];
    if (len >= sizeof nm) return 0;
    memcpy(nm, name, len), nm[len] = 0;
    return port_only(gfxhost_util_setting_find(nm));
}

static int push(GfxhostSetting **a, uint32_t *n, uint32_t *cap, const char *key, size_t key_len, const char *value) {
    if (*n == *cap) {
        uint32_t c = *cap ? *cap * 2 : 32;
        GfxhostSetting *g = realloc(*a, c * sizeof *g);
        if (!g) return 0;
        *a = g, *cap = c;
    }
    char *k = malloc(key_len + 1), *v = strdup(value);
    if (!k || !v) return free(k), free(v), 0;
    memcpy(k, key, key_len);
    k[key_len] = 0;
    GfxhostSetting *s = &(*a)[(*n)++];
    memset(s, 0, sizeof *s);
    s->size = (uint32_t)sizeof *s;
    s->key = k;
    s->value = v;
    return 1;
}

// NXGLUE_DEBUG_FACT=os_locale (UI i18n M1 step 7): the OS locale for the menu's Auto language, the first non-empty of LC_ALL,
// LC_MESSAGES and LANG (the order setlocale gives LC_MESSAGES), unless the name itself is set. The core reads no
// environment (F5.4): this is how the locale reaches it.
static int push_os_locale(GfxhostSetting **a, uint32_t *n, uint32_t *cap) {
    static const char k[] = "NXGLUE_DEBUG_FACT:os_locale";
    if (has_key(*a, *n, k, sizeof k - 1)) return 1;
    static const char *const names[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char *v = env_value(names[i]);
        if (v && *v) return push(a, n, cap, k, sizeof k - 1, v);
    }
    return 1;
}

GfxhostResult gfxhost_util_settings_from_env(
const GfxhostUtilAlias *aliases, uint32_t alias_count, GfxhostSetting **out,
                                         uint32_t *count_out) {
    static const char *call = "gfxhost_util_settings_from_env";
    if (!out || !count_out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", out ? "count_out" : "out");
    if (alias_count && !aliases) return gfxhost__fail(GFXHOST_E_INVALID, call, "aliases is NULL with alias_count %u", alias_count);
    for (uint32_t i = 0; i < alias_count; i++) {
        if (aliases[i].size < sizeof aliases[i])
            return gfxhost__fail(GFXHOST_E_INVALID, call, "aliases[%u].size %u too small", i, aliases[i].size);
        if (!aliases[i].old_name || !aliases[i].new_name)
            return gfxhost__fail(GFXHOST_E_INVALID, call, "aliases[%u] has a NULL name", i);
        if (strncmp(aliases[i].new_name, "GFXHOST_", 8) != 0)
            return gfxhost__fail(GFXHOST_E_INVALID, call, "aliases[%u].new_name \"%s\" is not GFXHOST_*", i, aliases[i].new_name);
    }
    GfxhostSetting *a = NULL;
    uint32_t n = 0, cap = 0;
    // the GFXHOST_* names first: a new name that is set wins over every alias of it
    for (uint32_t i = 0; i < gfxhost__setting_info_count; i++) {   // the developer lists NXGLUE_DEBUG_<FAMILY> (S2L F1b)
        const char *nm = gfxhost__setting_info[i].name, *dv;
        if (!nxglue_debug_is_key(nm) || !(dv = nxglue_debug_key(nm))) continue;
        if (!push(&a, &n, &cap, nm, strlen(nm), dv)) goto oom;
    }
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq || strncmp(*e, "GFXHOST_", 8) != 0 || has_key(a, n, *e, (size_t)(eq - *e))) continue;
        if (port_only_name(*e, (size_t)(eq - *e))) {   // (a port value: its profile, never the environment)
            fprintf(stderr, "gfx-host: %.*s is a port value (nxglue.profile [nvn] %.*s): the environment is not read\n",
                    (int)(eq - *e), *e, (int)(eq - *e - 8), *e + 8);
            continue;
        }
        if (!push(&a, &n, &cap, *e, (size_t)(eq - *e), eq + 1)) goto oom;
    }
    // then the aliases, in array order: the first one set wins for its new name
    for (uint32_t i = 0; i < alias_count; i++) {
        const char *v = env_value(aliases[i].old_name);
        size_t kl = strlen(aliases[i].new_name);
        if (!v || has_key(a, n, aliases[i].new_name, kl) || port_only_name(aliases[i].new_name, kl)) continue;
        if (!push(&a, &n, &cap, aliases[i].new_name, kl, v)) goto oom;
    }
    if (!push_os_locale(&a, &n, &cap)) goto oom;
    *out = a;
    *count_out = n;
    return gfxhost__ok(GFXHOST_OK);
oom:
    gfxhost_util_settings_free(a, n);
    return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "copying the environment");
}

static GfxhostResult check_list(const char *call, const char *what, const GfxhostSetting *s, uint32_t n) {
    if (n && !s) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL with a count of %u", what, n);
    for (uint32_t i = 0; i < n; i++) {
        if (s[i].size != sizeof s[i]) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s[%u].size %u, want %zu", what, i, s[i].size, sizeof s[i]);
        if (!s[i].key || !s[i].value) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s[%u] has a NULL key or value", what, i);
        for (uint32_t j = 0; j < i; j++)
            if (strcmp(s[j].key, s[i].key) == 0) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s: %s is given twice", what, s[i].key);
    }
    return GFXHOST_OK;
}

GfxhostResult gfxhost_util_settings_merge(const GfxhostSetting *user, uint32_t user_count, const GfxhostSetting *port_defaults,
                                      uint32_t port_count, GfxhostSetting **out, uint32_t *count_out) {
    static const char *call = "gfxhost_util_settings_merge";
    if (!out || !count_out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", out ? "count_out" : "out");
    GfxhostResult r;
    if ((r = check_list(call, "user", user, user_count)) || (r = check_list(call, "port_defaults", port_defaults, port_count)))
        return r;
    GfxhostSetting *a = NULL;
    uint32_t n = 0, cap = 0;
    for (uint32_t i = 0; i < user_count; i++) {
        if (!push(&a, &n, &cap, user[i].key, strlen(user[i].key), user[i].value)) goto oom;
        a[n - 1].origin = GFXHOST_SETTING_ORIGIN_USER;
    }
    for (uint32_t i = 0; i < port_count; i++) {
        const char *key = port_defaults[i].key;
        size_t kl = strlen(key);
        if (has_key(a, n, key, kl)) continue;   // the user's value wins
        if (!push(&a, &n, &cap, key, kl, port_defaults[i].value)) goto oom;
        a[n - 1].origin = GFXHOST_SETTING_ORIGIN_PORT;
    }
    *out = a;
    *count_out = n;
    return gfxhost__ok(GFXHOST_OK);
oom:
    gfxhost_util_settings_free(a, n);
    return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "copying the settings");
}

void gfxhost_util_settings_free(GfxhostSetting *s, uint32_t count) {
    if (!s) return;
    for (uint32_t i = 0; i < count; i++) free((char *)s[i].key), free((char *)s[i].value);
    free(s);
}

// ---- the core settings table and port prefixes (CONTRACTS §1.14 r15)
extern const GfxhostSettingInfo gfxhost__setting_info[];   // (generated: tools/gen_settings.sh c)
extern const uint32_t gfxhost__setting_info_count;

const GfxhostSettingInfo *gfxhost_util_setting_info(uint32_t *count_out) {
    if (count_out) *count_out = gfxhost__setting_info_count;
    return gfxhost__setting_info;
}

const GfxhostSettingInfo *gfxhost_util_setting_find(const char *name) {
    if (!name) return NULL;
    uint32_t a = 0, b = gfxhost__setting_info_count;   // (the table is in name order: strcmp, C locale)
    while (a < b) {
        uint32_t m = (a + b) / 2;
        int c = strcmp(gfxhost__setting_info[m].name, name);
        if (!c) return &gfxhost__setting_info[m];
        if (c < 0) a = m + 1; else b = m;
    }
    return NULL;
}

// an NXGLUE_<X> entry (player settings, one env prefix: S2L F1) has no other spelling: no port prefix rule
static int nxglue_name(const char *name) { return !strncmp(name, "NXGLUE_", 7); }
// the environment name the prefix rule gives a GFXHOST_<X> entry: P_VK_<X> or P_<X>; "" for an NXGLUE_<X> entry
static void prefixed(char *buf, size_t n, const char *prefix, const GfxhostSettingInfo *e) {
    if (nxglue_name(e->name)) { buf[0] = 0; return; }
    snprintf(buf, n, "%s_%s%s", prefix, (e->flags & GFXHOST_SETTING_INFO_VK) ? "VK_" : "", e->name + 8);
}

static void env_warn(const GfxhostUtilEnvSpec *s, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (s->warn) s->warn(s->warn_ctx, msg);
    else fprintf(stderr, "gfx-host: %s\n", msg);
}

// tests: forget the port profile; the next call reads NXGLUE_PROFILE again (not thread-safe)
void gfxhost__util_profile_test_reload(void);
void gfxhost__util_profile_test_reload(void) { nxglue_profile__test_reload(); }

// the port profile file this reader uses ("" none): its folder holds the port unit's other shipped files (the core's
// shader_prep.c finds shader_variants.txt there; weak there, as the core links without this archive)
const char *gfxhost__util_profile_file(void);
const char *gfxhost__util_profile_file(void) { return nxglue_profile_path(); }

GfxhostResult gfxhost_util_profile_use(const char *path) {
    nxglue_profile_set_tag("[gfxhost]");
    int rc = nxglue_profile_use(path);
    if (rc == -1) return gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_util_profile_use", "the profile was already read");
    if (rc) return gfxhost__fail(GFXHOST_E_INVALID, "gfxhost_util_profile_use", "path too long");
    return GFXHOST_OK;
}

GfxhostResult gfxhost_util_settings_from_env_spec(const GfxhostUtilEnvSpec *s, GfxhostSetting **out, uint32_t *count_out) {
    static const char *call = "gfxhost_util_settings_from_env_spec";
    if (!s || !out || !count_out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", !s ? "spec" : !out ? "out" : "count_out");
    if (s->size < sizeof *s) return gfxhost__fail(GFXHOST_E_INVALID, call, "spec->size %u too small", s->size);
    const char *p = s->prefix;
    // the port prefix overlay: the profile's [port] prefix when the port gave none in code; a code
    // value wins (a different profile value is warned about)
    nxglue_profile_set_tag("[gfxhost]");
    const char *pp = nxglue_profile_prefix();
    if (!p && pp) p = pp;
    else if (p && pp && strcmp(p, pp) != 0) env_warn(s, "profile prefix %s ignored: the port gave %s", pp, p);
    size_t pl = p ? strlen(p) : 0;
    if (p) {
        if (!pl || pl > 32 || !strcmp(p, "GFXHOST")) return gfxhost__fail(GFXHOST_E_INVALID, call, "prefix \"%s\": empty, too long or GFXHOST", p);
        for (size_t i = 0; i < pl; i++)
            if (!((p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9') || p[i] == '_'))
                return gfxhost__fail(GFXHOST_E_INVALID, call, "prefix \"%s\": only A-Z, 0-9 and _", p);
    }
    if ((s->rename_count && !s->renames) || (s->port_name_count && !s->port_names) || (s->port_default_count && !s->port_defaults))
        return gfxhost__fail(GFXHOST_E_INVALID, call, "a count with a NULL array");
    char buf[160];
    for (uint32_t i = 0; i < s->rename_count; i++) {
        const GfxhostUtilAlias *r = &s->renames[i];
        if (r->size < sizeof *r || !r->old_name || !r->new_name)
            return gfxhost__fail(GFXHOST_E_INVALID, call, "renames[%u]: size too small or a NULL name", i);
        const GfxhostSettingInfo *e = gfxhost_util_setting_find(r->new_name);
        if (!e) return gfxhost__fail(GFXHOST_E_INVALID, call, "renames[%u]: %s is not a core setting", i, r->new_name);
        if (port_only(e)) return gfxhost__fail(GFXHOST_E_INVALID, call, "renames[%u]: %s is a port value (its profile, no environment name)", i, r->new_name);
        if (p && !nxglue_name(e->name)) {
            prefixed(buf, sizeof buf, p, e);
            if (strcmp(buf, r->old_name) != 0)
                return gfxhost__fail(GFXHOST_E_INVALID, call, "renames[%u]: %s and %s would both be %s (two names for one knob)",
                                     i, r->old_name, buf, r->new_name);
        }
    }
    GfxhostResult rc;
    if ((rc = check_list(call, "port_defaults", s->port_defaults, s->port_default_count))) return rc;
    for (uint32_t i = 0; i < s->port_default_count; i++) {
        const GfxhostSettingInfo *e = gfxhost_util_setting_find(s->port_defaults[i].key);
        if (!e) return gfxhost__fail(GFXHOST_E_INVALID, call, "port default %s: not a core setting", s->port_defaults[i].key);
        if (!(e->flags & GFXHOST_SETTING_INFO_PORT))
            return gfxhost__fail(GFXHOST_E_INVALID, call, "port default %s: the setting is user only (CONTRACTS §1.14)", e->name);
    }
    GfxhostSetting *a = NULL;
    uint32_t n = 0, cap = 0;
    for (uint32_t i = 0; i < s->rename_count; i++) {   // 2. explicit renames, in order
        const char *v = env_value(s->renames[i].old_name);
        size_t kl = strlen(s->renames[i].new_name);
        if (v && !has_key(a, n, s->renames[i].new_name, kl) && !push(&a, &n, &cap, s->renames[i].new_name, kl, v)) goto oom;
    }
    if (p) {
        for (uint32_t i = 0; i < gfxhost__setting_info_count; i++) {   // 3. the prefix rule, per table entry
            const GfxhostSettingInfo *e = &gfxhost__setting_info[i];
            if (nxglue_name(e->name) || port_only(e)) continue;
            prefixed(buf, sizeof buf, p, e);
            const char *v = env_value(buf);
            size_t kl = strlen(e->name);
            if (v && !has_key(a, n, e->name, kl) && !push(&a, &n, &cap, e->name, kl, v)) goto oom;
        }
        if (!(s->flags & GFXHOST_UTIL_ENV_NO_WARN))
            for (char **v = environ; v && *v; v++) {   // 4. set P_* names nobody reads
                const char *eq = strchr(*v, '=');
                if (!eq || strncmp(*v, p, pl) != 0 || (*v)[pl] != '_') continue;
                size_t nl = (size_t)(eq - *v);
                int known = 0;
                for (uint32_t i = 0; i < s->port_name_count && !known; i++)
                    known = s->port_names[i] && strlen(s->port_names[i]) == nl && !memcmp(s->port_names[i], *v, nl);
                for (uint32_t i = 0; i < s->rename_count && !known; i++)
                    known = strlen(s->renames[i].old_name) == nl && !memcmp(s->renames[i].old_name, *v, nl);
                const char *rest = *v + pl + 1;
                size_t rl = nl - pl - 1;
                const GfxhostSettingInfo *hit = NULL;   // the entry this name is a form of, either form
                for (uint32_t i = 0; i < gfxhost__setting_info_count && !known && !hit; i++) {
                    const GfxhostSettingInfo *e = &gfxhost__setting_info[i];
                    if (nxglue_name(e->name)) continue;
                    prefixed(buf, sizeof buf, p, e);
                    if (port_only(e)) {   // (no environment name: the port's own P_<X> knob, or a hit below)
                        if (strlen(buf) == nl && !memcmp(buf, *v, nl)) hit = e;
                        continue;
                    }
                    if (strlen(buf) == nl && !memcmp(buf, *v, nl)) known = 1;
                    else {
                        const char *x = e->name + 8, *r = rest;
                        size_t q = rl;
                        if (q > 3 && !memcmp(r, "VK_", 3)) r += 3, q -= 3;
                        if (strlen(x) == q && !memcmp(x, r, q)) hit = e;
                    }
                }
                if (known) continue;
                if (hit && port_only(hit)) {
                    env_warn(s, "%.*s is not read: %s is a port value (nxglue.profile [nvn] %s), never the environment", (int)nl, *v,
                             hit->name, hit->name + 8);
                } else if (hit) {
                    prefixed(buf, sizeof buf, p, hit);
                    env_warn(s, "%.*s is not read: the name for %s is %s", (int)nl, *v, hit->name, buf);
                } else {
                    env_warn(s, "%.*s is not a setting of this port or of gfx-host (a typo?)", (int)nl, *v);
                }
            }
    }
    for (char **v = environ; v && *v; v++) {   // 3b. GFXHOST_<X> and the table's NXGLUE_<X> as set (a port's own name wins
        const char *eq = strchr(*v, '=');             // over GFXHOST_<X> when both are set)
        if (!eq || has_key(a, n, *v, (size_t)(eq - *v))) continue;
        if (port_only_name(*v, (size_t)(eq - *v))) {   // (a port value: its profile, never the environment)
            if (!(s->flags & GFXHOST_UTIL_ENV_NO_WARN))
                env_warn(s, "%.*s is not read: a port value (nxglue.profile [nvn] %.*s), never the environment", (int)(eq - *v), *v,
                         (int)(eq - *v - 8), *v + 8);
            continue;
        }
        if (strncmp(*v, "GFXHOST_", 8) != 0) {
            char nm[96];
            size_t nl = (size_t)(eq - *v);
            if (!nxglue_name(*v) || nl >= sizeof nm) continue;
            memcpy(nm, *v, nl), nm[nl] = 0;
            if (!gfxhost_util_setting_find(nm)) continue;   // (other NXGLUE_ names belong to other parts)
        }
        if (!push(&a, &n, &cap, *v, (size_t)(eq - *v), eq + 1)) goto oom;
    }
    for (uint32_t i = 0; i < gfxhost__setting_info_count; i++) {   // 3e. the developer lists NXGLUE_DEBUG_<FAMILY> (S2L F1b)
        const char *nm = gfxhost__setting_info[i].name, *dv;
        if (!nxglue_debug_is_key(nm) || !(dv = nxglue_debug_key(nm))) continue;
        if (!has_key(a, n, nm, strlen(nm)) && !push(&a, &n, &cap, nm, strlen(nm), dv)) goto oom;
    }
    if (!push_os_locale(&a, &n, &cap)) goto oom;   // 3c. the OS locale (user origin)
    {   // 5a. the port profile's [nvn] values where nothing is set (port defaults: they win over the compiled ones)
        unsigned pn;
        const NxglueProfileEntry *pe = nxglue_profile_entries(&pn);
        for (unsigned i = 0; i < pn; i++) {
            if (strcmp(pe[i].section, "nvn") != 0) continue;
            int w = snprintf(buf, sizeof buf, "GFXHOST_%s", pe[i].key);   // the row is GFXHOST_<X> or NXGLUE_<X>
            for (char *c = buf + 8; *c; c++) *c = (char)(*c >= 'a' && *c <= 'z' ? *c - 32 : *c);
            const GfxhostSettingInfo *e = w > 0 && (size_t)w < sizeof buf ? gfxhost_util_setting_find(buf) : NULL;
            if (!e && w > 0 && (size_t)w < sizeof buf) {
                memcpy(buf, "NXGLUE_", 7), memmove(buf + 7, buf + 8, (size_t)w - 7);
                e = gfxhost_util_setting_find(buf);
            }
            if (!e) { env_warn(s, "profile %s:%u: [nvn] %s is not an gfx-host setting: skipped", nxglue_profile_path(), pe[i].line, pe[i].key); continue; }
            if (!(e->flags & GFXHOST_SETTING_INFO_PORT)) {
                env_warn(s, "profile %s:%u: %s is user only (CONTRACTS §1.14): skipped", nxglue_profile_path(), pe[i].line, e->name);
                continue;
            }
            size_t kl = strlen(e->name);
            if (has_key(a, n, e->name, kl)) continue;
            if (!push(&a, &n, &cap, e->name, kl, pe[i].value)) goto oom;
            a[n - 1].origin = GFXHOST_SETTING_ORIGIN_PORT;
        }
    }
    for (uint32_t i = 0; i < s->port_default_count; i++) {   // 5. the port's defaults where nothing is set
        const char *key = s->port_defaults[i].key;
        size_t kl = strlen(key);
        if (has_key(a, n, key, kl)) continue;
        if (!push(&a, &n, &cap, key, kl, s->port_defaults[i].value)) goto oom;
        a[n - 1].origin = GFXHOST_SETTING_ORIGIN_PORT;
    }
    *out = a;
    *count_out = n;
    return gfxhost__ok(GFXHOST_OK);
oom:
    gfxhost_util_settings_free(a, n);
    return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "copying the environment");
}
