// nxmod: the mod runtime (bridge/nxmod.h, NXMOD_API 1; core/rt CONTRACTS 12). Modding API M2b, 2026-12-01.
// The mod list is sys-host's scan (syshost_mods.h); this file binds it to the runtime: built-in mods, log, options,
// toasts and HUD lines through the port binder's NxmodHost, address expressions, guest memory read / write through
// the region list (never faults) and polled watches. Hooks are M4 (NXMOD_E_UNSUPPORTED here).
// No heap: every table is static and bounded by the header's limits. Watches cost nothing unless the profile value
// [hos] mod_mem_watch is on AND a watch or HUD line exists (nxmod_frame returns at its first test otherwise).
// Threads: init, frame, (un)registration on the port's main thread; memory, option, toast, HUD calls from any thread.
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nxmod.h"
#include "syshost_mods.h"
#include "nxglue_rt.h"
#include "bridge_internal.h"

#define MAX_BUILTIN 32u
#define MAX_MODS (SYSHOST_MODS_MAX + MAX_BUILTIN)
#define TEXT_MAX 160u

struct NxmodMod {
    int32_t idx;                      // index in the sys-host scan; -1: built in
    uint32_t status, perms_wanted, perms_granted, enabled, builtin;
    char id[64];
    const char *name, *version, *authors, *description, *build;
    char why[128];
    uint32_t files, replaced, added, shadowed, aliases;
    uint32_t watches, huds, toasts_failed;
};

enum { W_FN = 0, W_TOAST, W_LOG, W_COUNT };
typedef struct {
    NxmodMod *m;
    uint64_t addr;                    // C watches: fixed; data watches: resolved from expr each poll
    const char *expr, *text;          // data watches (sys-host's strings, valid until syshost_mods_free)
    uint32_t id, n, off, kind, live, primed, count;
    NxmodWatchFn fn;
    void *ctx;
} Watch;

typedef struct { NxmodMod *m; const char *text; uint32_t anchor; char last[TEXT_MAX]; } Hud;

static struct {
    int on;
    NxmodHost host;
    SyshostMods *mods;
    uint32_t tier, features, nmods, nbuiltin, nwatch, wbytes, nhud, in_frame, dirty, next_id;
    NxmodMod mod[MAX_MODS];
    Watch w[NXMOD_WATCHES];
    Hud hud[NXMOD_HUD_LINES];
} S;
static uint8_t w_old[NXMOD_WATCH_BYTES], w_now[NXMOD_WATCH_BYTES];

// ---------------------------------------------------------------- small helpers
static void out_line(const char *line) {
    if (S.host.log) S.host.log(S.host.ctx, line);
    else fprintf(stderr, "%s\n", line);
}
void nxmod_logv(NxmodMod *m, const char *fmt, va_list ap) {
    char line[384];
    int k = snprintf(line, sizeof line, "[mod %s] ", m ? m->id : "-");
    if (k < 0) return;
    vsnprintf(line + k, sizeof line - (size_t)k, fmt ? fmt : "", ap);
    out_line(line);
}
void nxmod_log(NxmodMod *m, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    nxmod_logv(m, fmt, ap);
    va_end(ap);
}
static int usable(const NxmodMod *m) { return S.on && m && m->enabled; }
static void drop_watches(NxmodMod *m);
// A mod failing at run time: off for the session, one log line, one toast (CONTRACTS 12: never aborts the game)
static void mod_fail(NxmodMod *m, const char *why) {
    if (!m->enabled) return;
    m->enabled = 0;
    m->status = NXMOD_ST_FAILED;
    snprintf(m->why, sizeof m->why, "%s", why);
    nxmod_log(m, "switched off for this session: %s", why);
    char t[96];
    snprintf(t, sizeof t, "Mod %s stopped: %s", m->name && *m->name ? m->name : m->id, why);
    nxmod_toast(m, t, 0);
    drop_watches(m);
    for (uint32_t i = 0; i < S.nhud; i++)
        if (S.hud[i].m == m && S.host.hud_text) S.host.hud_text(S.host.ctx, i, NULL, 0);
}

// ---------------------------------------------------------------- life cycle and the list
static void bind_data_parts(NxmodMod *m);
int nxmod_init(const NxmodConfig *cfg) {
    if (!cfg || cfg->size < offsetof(NxmodConfig, hook_manifest_hash) + sizeof cfg->hook_manifest_hash ||
        cfg->abi < NXMOD_API_OLDEST || cfg->abi > NXMOD_API) return NXMOD_E_ARG;
    if (S.on) return NXMOD_E_STATE;
    memset(&S, 0, sizeof S);
    if (cfg->host) memcpy(&S.host, cfg->host, cfg->host->size < sizeof S.host ? cfg->host->size : sizeof S.host);
    S.host.size = sizeof S.host;
    S.mods = cfg->mods;
    S.tier = S.mods ? syshost_mods_tier(S.mods) : NXMOD_TIER_DATA;
    if (cfg->size >= offsetof(NxmodConfig, features) + sizeof cfg->features) S.features = cfg->features;
    if (S.mods) S.features |= syshost_mods_features(S.mods);
    S.on = 1;
    uint32_t n = S.mods ? syshost_mods_count(S.mods) : 0;
    for (uint32_t i = 0; i < n && S.nmods < SYSHOST_MODS_MAX; i++) {
        SyshostMod d = {.size = sizeof d};
        if (syshost_mods_get(S.mods, i, &d)) continue;
        NxmodMod *m = &S.mod[S.nmods++];
        m->idx = (int32_t)i;
        m->status = d.status;
        snprintf(m->id, sizeof m->id, "%s", d.id ? d.id : "?");
        m->name = d.name; m->version = d.version; m->authors = d.authors; m->description = d.description;
        snprintf(m->why, sizeof m->why, "%s", d.why ? d.why : "");
        m->perms_wanted = d.perms_wanted;
        m->perms_granted = S.tier == NXMOD_TIER_FULL ? d.perms_granted : 0;
        m->aliases = d.n_aliases;
        m->files = d.files;
        m->enabled = d.on && (d.status == NXMOD_ST_OK || d.status == NXMOD_ST_NEEDS_GRANT);
        if (m->enabled) bind_data_parts(m);
    }
    return NXMOD_OK;
}
void nxmod_shutdown(void) {
    if (S.on && S.host.hud_text)
        for (uint32_t i = 0; i < S.nhud; i++) if (S.hud[i].last[0]) S.host.hud_text(S.host.ctx, i, NULL, 0);
    memset(&S, 0, sizeof S);
}
uint32_t nxmod_api(void) { return NXMOD_API; }
uint32_t nxmod_tier(void) { return S.on ? S.tier : NXMOD_TIER_OFF; }
uint32_t nxmod_count(void) { return S.on ? S.nmods : 0; }
NxmodMod *nxmod_at(uint32_t i) { return S.on && i < S.nmods ? &S.mod[i] : NULL; }
NxmodMod *nxmod_find(const char *id) {
    if (!S.on || !id) return NULL;
    for (uint32_t i = 0; i < S.nmods; i++) if (!strcmp(S.mod[i].id, id)) return &S.mod[i];
    return NULL;
}
int nxmod_info(const NxmodMod *m, NxmodInfo *out) {
    if (!S.on || !m || !out || out->size < offsetof(NxmodInfo, reserved)) return NXMOD_E_ARG;
    uint32_t size = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    NxmodInfo i;
    memset(&i, 0, sizeof i);
    i.size = size;
    i.status = m->status;
    i.id = m->id; i.name = m->name ? m->name : m->id; i.version = m->version ? m->version : "";
    i.authors = m->authors ? m->authors : ""; i.description = m->description ? m->description : "";
    i.why = m->why;
    i.perms_wanted = m->perms_wanted; i.perms_granted = m->perms_granted;
    i.builtin = m->builtin;
    i.files = m->files; i.replaced = m->replaced; i.added = m->added; i.shadowed = m->shadowed; i.aliases = m->aliases;
    i.watches = m->watches; i.hud_lines = m->huds; i.hooks = 0;
    memcpy(out, &i, size);
    return NXMOD_OK;
}
static int id_ok(const char *id) {
    size_t n = id ? strlen(id) : 0;
    if (!n || n > 63) return 0;
    for (size_t k = 0; k < n; k++)
        if (!(islower((unsigned char)id[k]) || isdigit((unsigned char)id[k]) || id[k] == '-' || id[k] == '_' || id[k] == '.')) return 0;
    return 1;
}
NxmodMod *nxmod_register_builtin(const NxmodBuiltin *b) {
    if (!S.on || !b || b->size < sizeof *b || !id_ok(b->id) || nxmod_find(b->id) || S.nbuiltin == MAX_BUILTIN ||
        S.nmods == MAX_MODS) return NULL;
    NxmodMod *m = &S.mod[S.nmods++];
    S.nbuiltin++;
    memset(m, 0, sizeof *m);
    m->idx = -1;
    m->builtin = 1;
    m->enabled = 1;
    snprintf(m->id, sizeof m->id, "%s", b->id);
    m->name = b->name; m->version = b->version; m->description = b->description; m->build = b->build;
    m->perms_wanted = m->perms_granted = b->perms & (NXMOD_PERM_MEM_WRITE | NXMOD_PERM_HOOKS | NXMOD_PERM_HOOK_OVERRIDE);
    return m;
}
int nxmod_enabled(const NxmodMod *m) { return usable(m) ? 1 : 0; }

// ---------------------------------------------------------------- options, toasts, HUD
int nxmod_option_get(NxmodMod *m, const char *key, char *buf, size_t n) {
    if (!S.on || !m || !key || !buf || !n || m->idx < 0) return NXMOD_E_ARG;
    return syshost_mods_option_get(S.mods, (uint32_t)m->idx, key, buf, n) ? NXMOD_E_ARG : NXMOD_OK;
}
int nxmod_option_set(NxmodMod *m, const char *key, const char *value) {
    if (!S.on || !m || !key || !value || m->idx < 0) return NXMOD_E_ARG;
    return syshost_mods_option_set(S.mods, (uint32_t)m->idx, key, value) ? NXMOD_E_ARG : NXMOD_OK;
}
int nxmod_toast(NxmodMod *m, const char *text, uint32_t ms) {
    if (!S.on || !m || !text) return NXMOD_E_ARG;
    if (!S.host.toast) { nxmod_log(m, "toast: %s", text); return NXMOD_OK; }
    char key[48];
    snprintf(key, sizeof key, "mod.%s", m->id);
    S.host.toast(S.host.ctx, key, text, ms);
    return NXMOD_OK;
}
int nxmod_hud_text(NxmodMod *m, uint32_t line, const char *text, uint32_t anchor) {
    if (!usable(m) || line >= NXMOD_HUD_LINES) return NXMOD_E_ARG;
    if (!S.host.hud_text) { nxmod_log(m, "HUD %u: %s", line, text ? text : "(clear)"); return NXMOD_OK; }
    return S.host.hud_text(S.host.ctx, line, text, anchor) ? NXMOD_E_ARG : NXMOD_OK;
}

// ---------------------------------------------------------------- guest memory
int nxmod_mem_read(NxmodMod *m, uint64_t addr, void *dst, size_t n) {
    if (!S.on) return NXMOD_E_STATE;
    if (!m || !dst || !n) return NXMOD_E_ARG;
    if (!m->enabled) return NXMOD_E_STATE;
    return nxrt__mem_copy(addr, dst, n, 0) ? NXMOD_E_RANGE : NXMOD_OK;
}
int nxmod_mem_write(NxmodMod *m, uint64_t addr, const void *src, size_t n) {
    if (!S.on) return NXMOD_E_STATE;
    if (!m || !src || !n) return NXMOD_E_ARG;
    if (!m->enabled) return NXMOD_E_STATE;
    // a data mod needs tier full and the player's grant; a built-in mod is trusted with what it declared
    if (!(m->perms_granted & NXMOD_PERM_MEM_WRITE) || (!m->builtin && S.tier != NXMOD_TIER_FULL)) return NXMOD_E_PERM;
    return nxrt__mem_copy(addr, (void *)(uintptr_t)src, n, 1) ? NXMOD_E_RANGE : NXMOD_OK;
}

// "<module>+0x<hex>" then at most NXMOD_EXPR_STEPS "->+0x<hex>" (a guest pointer, then add). Absolute numbers refused.
static int hex_at(const char **p, uint64_t *v) {
    const char *s = *p;
    if (s[0] != '0' || (s[1] != 'x' && s[1] != 'X') || !isxdigit((unsigned char)s[2])) return 0;
    char *e;
    unsigned long long x = strtoull(s + 2, &e, 16);
    if (e - (s + 2) > 16) return 0;
    *v = (uint64_t)x;
    *p = e;
    return 1;
}
static int module_ok(const char *name, size_t n) {
    if ((n == 4 && !memcmp(name, "main", 4)) || (n == 4 && !memcmp(name, "rtld", 4)) || (n == 3 && !memcmp(name, "sdk", 3))) return 1;
    return n == 7 && !memcmp(name, "subsdk", 6) && name[6] >= '0' && name[6] <= '9';
}
static int build_matches(const NxmodMod *m) {
    if (!m->builtin) return 1;        // a data mod with addresses was checked at the scan (`build`, WRONG_BUILD)
    const NxrtBuildId *b = nxrt_build();
    if (!m->build || !*m->build || !b) return 0;
    char hex[17];
    for (int k = 0; k < 8; k++) snprintf(hex + 2 * k, 3, "%02x", b->id[k]);
    size_t n = strlen(m->build);
    if (n > 16) n = 16;               // the runtime knows main's first 8 bytes
    for (size_t k = 0; k < n; k++) if (tolower((unsigned char)m->build[k]) != hex[k]) return 0;
    return 1;
}
static int addr_eval(NxmodMod *m, const char *expr, uint64_t *out, int *steps_failed) {
    if (steps_failed) *steps_failed = 0;
    if (!expr) return NXMOD_E_ARG;
    const char *p = expr, *plus = strchr(expr, '+');
    while (*p == ' ') p++;
    if (!plus || !module_ok(p, (size_t)(plus - p))) return NXMOD_E_ARG;
    if (!build_matches(m)) return NXMOD_E_BUILD;
    char name[8];
    snprintf(name, sizeof name, "%.*s", (int)(plus - p), p);
    const NxrtModule *mod = nxrt_module(name);
    if (!mod) return NXMOD_E_RANGE;
    p = plus + 1;
    uint64_t off, a;
    if (!hex_at(&p, &off) || off >= mod->bytes) return NXMOD_E_ARG;
    a = mod->base + off;
    const NxrtGame *pr = nxrt_game();
    uint32_t psz = pr && pr->guest_bits == 32 ? 4u : 8u;
    uint64_t step[NXMOD_EXPR_STEPS];   // (the whole expression is checked before any pointer is read: a bad one is E_ARG, never E_RANGE)
    uint32_t n = 0;
    for (;;) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (n == NXMOD_EXPR_STEPS || strncmp(p, "->+", 3)) return NXMOD_E_ARG;
        p += 3;
        if (!hex_at(&p, &step[n])) return NXMOD_E_ARG;
        n++;
    }
    for (uint32_t k = 0; k < n; k++) {
        uint64_t ptr = 0;
        if (nxrt__mem_copy(a, &ptr, psz, 0)) { if (steps_failed) *steps_failed = 1; return NXMOD_E_RANGE; }
        if (!ptr) { if (steps_failed) *steps_failed = 1; return NXMOD_E_RANGE; }   // not set up yet (early in a boot)
        a = ptr + step[k];
    }
    *out = a;
    return NXMOD_OK;
}
int nxmod_addr(NxmodMod *m, const char *expr, uint64_t *addr) {
    if (!S.on) return NXMOD_E_STATE;
    if (!m || !expr || !addr) return NXMOD_E_ARG;
    return addr_eval(m, expr, addr, NULL);
}

// ---------------------------------------------------------------- text with values: {u8|u16|u32|u64|s32|f32 <expr>}
static void fmt_text(NxmodMod *m, const char *t, char *out, size_t n) {
    size_t k = 0;
    out[0] = 0;
    while (t && *t && k + 1 < n) {
        const char *close = *t == '{' ? strchr(t, '}') : NULL;
        if (!close) { out[k++] = *t++; continue; }
        char tok[128];
        size_t tl = (size_t)(close - t - 1);
        if (tl >= sizeof tok) tl = sizeof tok - 1;
        memcpy(tok, t + 1, tl);
        tok[tl] = 0;
        char *sp = strchr(tok, ' ');
        uint32_t w = 0;
        if (sp) {
            *sp = 0;
            w = !strcmp(tok, "u8") ? 1 : !strcmp(tok, "u16") ? 2 : !strcmp(tok, "u32") || !strcmp(tok, "s32") || !strcmp(tok, "f32") ? 4 : !strcmp(tok, "u64") ? 8 : 0;
        }
        uint64_t a, v = 0;
        if (!w) {                     // not a value: copied as written
            size_t c = (size_t)(close - t + 1);
            if (c > n - 1 - k) c = n - 1 - k;
            memcpy(out + k, t, c);
            k += c;
        } else if (addr_eval(m, sp + 1, &a, NULL) || nxrt__mem_copy(a, &v, w, 0)) {
            k += (size_t)snprintf(out + k, n - k, "?");
        } else {
            char num[32];
            if (!strcmp(tok, "s32")) { int32_t s; memcpy(&s, &v, 4); snprintf(num, sizeof num, "%" PRId32, s); }
            else if (!strcmp(tok, "f32")) { float f; memcpy(&f, &v, 4); snprintf(num, sizeof num, "%g", (double)f); }
            else snprintf(num, sizeof num, "%" PRIu64, v);
            k += (size_t)snprintf(out + k, n - k, "%s", num);
        }
        if (k >= n) k = n - 1;
        t = close + 1;
    }
    out[k < n ? k : n - 1] = 0;
}

// ---------------------------------------------------------------- watches (polled in nxmod_frame)
static int watch_add(NxmodMod *m, uint64_t addr, const char *expr, uint32_t n, uint32_t kind, const char *text,
                     NxmodWatchFn fn, void *ctx, uint32_t *id) {
    if (!(S.features & NXMOD_F_MEM_WATCH)) return NXMOD_E_UNSUPPORTED;
    if (!n || n > NXMOD_WATCH_BYTES) return NXMOD_E_ARG;
    if (S.nwatch == NXMOD_WATCHES || S.wbytes + n > NXMOD_WATCH_BYTES) return NXMOD_E_FULL;
    uint32_t i = S.nwatch++;
    uint32_t wid = ++S.next_id ? S.next_id : ++S.next_id;   // never 0
    S.w[i] = (Watch){.m = m, .addr = addr, .expr = expr, .text = text, .id = wid, .n = n, .off = S.wbytes, .kind = kind, .live = 1, .fn = fn, .ctx = ctx};
    S.wbytes += n;
    m->watches++;
    if (id) *id = wid;
    return NXMOD_OK;
}
static void compact(void) {   // drop dead watches, close the byte gaps (main thread, outside a poll)
    uint32_t j = 0, bytes = 0;
    for (uint32_t i = 0; i < S.nwatch; i++) {
        if (!S.w[i].live) continue;
        Watch w = S.w[i];
        if (w.off != bytes) memmove(w_old + bytes, w_old + w.off, w.n);
        w.off = bytes;
        bytes += w.n;
        S.w[j++] = w;
    }
    S.nwatch = j;
    S.wbytes = bytes;
    S.dirty = 0;
}
static void drop_watches(NxmodMod *m) {
    for (uint32_t i = 0; i < S.nwatch; i++) if (S.w[i].m == m && S.w[i].live) { S.w[i].live = 0; m->watches--; S.dirty = 1; }
    if (!S.in_frame && S.dirty) compact();
}
int nxmod_mem_watch(NxmodMod *m, uint64_t addr, uint32_t n, NxmodWatchFn fn, void *ctx, uint32_t *id) {
    if (!S.on) return NXMOD_E_STATE;
    if (!m || !fn) return NXMOD_E_ARG;
    if (!m->enabled) return NXMOD_E_STATE;
    if (S.dirty && !S.in_frame) compact();
    if (!(S.features & NXMOD_F_MEM_WATCH)) return NXMOD_E_UNSUPPORTED;
    uint8_t probe;
    if (nxrt__mem_copy(addr, &probe, 1, 0) || (n > 1 && nxrt__mem_copy(addr + n - 1, &probe, 1, 0))) return NXMOD_E_RANGE;
    return watch_add(m, addr, NULL, n, W_FN, NULL, fn, ctx, id);
}
int nxmod_mem_unwatch(NxmodMod *m, uint32_t id) {
    if (!S.on) return NXMOD_E_STATE;
    if (!m || !id) return NXMOD_E_ARG;
    for (uint32_t i = 0; i < S.nwatch; i++)
        if (S.w[i].id == id && S.w[i].m == m && S.w[i].live) {
            S.w[i].live = 0;
            m->watches--;
            S.dirty = 1;   // the slot is reclaimed at the next registration or the end of the next frame
            if (!S.in_frame) compact();
            return NXMOD_OK;
        }
    return NXMOD_E_ARG;
}

// A mod's [[watch]] and [[hud]] tables (sys-host's raw key/value text): bound at init when mod_mem_watch is on
static uint32_t u32_of(const char *s, uint32_t dflt) {
    if (!s || !*s) return dflt;
    char *e;
    unsigned long v = strtoul(s, &e, 0);
    return *e ? dflt : (uint32_t)v;
}
static void bind_data_parts(NxmodMod *m) {
    uint32_t i = (uint32_t)m->idx;
    uint32_t nw = syshost_mods_table_count(S.mods, i, "watch"), nh = syshost_mods_table_count(S.mods, i, "hud");
    if (!nw && !nh) return;
    if (!(S.features & NXMOD_F_MEM_WATCH)) {
        nxmod_log(m, "%u watch(es) and %u HUD line(s) skipped: profile [hos] mod_mem_watch is off", nw, nh);
        return;
    }
    for (uint32_t j = 0; j < nw; j++) {
        const char *at = syshost_mods_table_value(S.mods, i, "watch", j, "at");
        const char *oc = syshost_mods_table_value(S.mods, i, "watch", j, "on_change");
        uint32_t size = u32_of(syshost_mods_table_value(S.mods, i, "watch", j, "size"), 4);
        uint32_t kind = !oc || !strcmp(oc, "toast") ? W_TOAST : !strcmp(oc, "log") ? W_LOG : !strcmp(oc, "count") ? W_COUNT : 99;
        uint64_t probe;
        int r = kind == 99 || !size ? NXMOD_E_ARG : addr_eval(m, at, &probe, NULL);
        if (r == NXMOD_E_RANGE) r = NXMOD_OK;   // a pointer chain may not be set up before the game runs
        if (r == NXMOD_OK) r = watch_add(m, 0, at, size, kind, syshost_mods_table_value(S.mods, i, "watch", j, "text"), NULL, NULL, NULL);
        if (r != NXMOD_OK) { nxmod_log(m, "[[watch]] %u (at = %s) refused (%d)", j + 1, at ? at : "?", r); continue; }
    }
    for (uint32_t j = 0; j < nh; j++) {
        if (S.nhud == NXMOD_HUD_LINES) { nxmod_log(m, "[[hud]] %u refused: all %u mod HUD lines taken", j + 1, NXMOD_HUD_LINES); break; }
        Hud *h = &S.hud[S.nhud++];
        h->m = m;
        h->text = syshost_mods_table_value(S.mods, i, "hud", j, "text");
        h->anchor = u32_of(syshost_mods_table_value(S.mods, i, "hud", j, "anchor"), 0);
        h->last[0] = 0;
        m->huds++;
    }
}

static void fire(Watch *w, const uint8_t *old, const uint8_t *now) {
    NxmodMod *m = w->m;
    w->count++;
    if (w->kind == W_FN) { w->fn(m, w->addr, old, now, w->n, w->ctx); return; }
    if (w->kind == W_COUNT) return;
    char t[TEXT_MAX];
    if (w->text && *w->text) fmt_text(m, w->text, t, sizeof t);
    else snprintf(t, sizeof t, "%s: %s changed", m->name && *m->name ? m->name : m->id, w->expr ? w->expr : "memory");
    if (w->kind == W_TOAST) nxmod_toast(m, t, 0);
    else nxmod_log(m, "%s", t);
}

void nxmod_frame(void) {
    if (!S.on || !(S.features & NXMOD_F_MEM_WATCH) || (!S.nwatch && !S.nhud)) return;
    S.in_frame = 1;
    uint32_t n = S.nwatch;
    for (uint32_t i = 0; i < n; i++) {
        Watch *w = &S.w[i];
        if (!w->live || !w->m->enabled) continue;
        uint8_t *old = w_old + w->off, *now = w_now + w->off;
        if (w->expr) {
            uint64_t a;
            int sf;
            int r = addr_eval(w->m, w->expr, &a, &sf);
            if (r) {
                if (!sf) mod_fail(w->m, "a watch address is not valid");
                else w->primed = 0;   // the pointer chain is not set up (yet): look again next frame
                continue;
            }
            if (a != w->addr) { w->addr = a; w->primed = 0; }
        }
        if (nxrt__mem_copy(w->addr, now, w->n, 0)) {
            if (w->expr) { w->primed = 0; continue; }   // data watches re-resolve; a fixed range that unmapped is dropped
            nxmod_log(w->m, "watch %u at 0x%" PRIx64 " dropped: the range is no longer mapped", w->id, w->addr);
            w->live = 0;
            w->m->watches--;
            S.dirty = 1;
            continue;
        }
        if (!w->primed) { memcpy(old, now, w->n); w->primed = 1; continue; }   // the first look sets the baseline
        if (memcmp(old, now, w->n)) {
            fire(w, old, now);
            memcpy(old, now, w->n);
        }
    }
    for (uint32_t i = 0; i < S.nhud; i++) {
        Hud *h = &S.hud[i];
        if (!h->m->enabled || !h->text) continue;
        char t[TEXT_MAX];
        fmt_text(h->m, h->text, t, sizeof t);
        if (strcmp(t, h->last)) {
            memcpy(h->last, t, sizeof t);
            if (S.host.hud_text) S.host.hud_text(S.host.ctx, i, t, h->anchor);
        }
    }
    S.in_frame = 0;
    if (S.dirty) compact();
}

// ---------------------------------------------------------------- hooks (M4) and reserved slots
int nxmod_hook(NxmodMod *m, const NxmodHookSpec *s, uint32_t *id) { (void)m; (void)s; (void)id; return S.on ? NXMOD_E_UNSUPPORTED : NXMOD_E_STATE; }
int nxmod_unhook(NxmodMod *m, uint32_t id) { (void)m; (void)id; return S.on ? NXMOD_E_UNSUPPORTED : NXMOD_E_STATE; }
uint64_t nxmod_call_arg(const NxmodCall *c, uint32_t i) { (void)c; (void)i; return 0; }
void nxmod_call_set_arg(NxmodCall *c, uint32_t i, uint64_t v) { (void)c; (void)i; (void)v; }
uint64_t nxmod_call_ret(const NxmodCall *c) { (void)c; return 0; }
void nxmod_call_set_ret(NxmodCall *c, uint64_t v) { (void)c; (void)v; }
uint64_t nxmod_call_return_address(const NxmodCall *c) { (void)c; return 0; }
uint32_t nxmod_call_thread(const NxmodCall *c) { (void)c; return 0; }
int nxmod_texture_reserved(NxmodMod *m, const void *spec) { (void)m; (void)spec; return NXMOD_E_UNSUPPORTED; }
int nxmod_shader_reserved(NxmodMod *m, const void *spec) { (void)m; (void)spec; return NXMOD_E_UNSUPPORTED; }
