// sys-host: warp points, debug unlocks and the route arrival line (include/syshost_warp.h, docs/WARP.md). Parses the
// env, reads the local warp table, keeps the request / retry / scene-changed state and writes the log lines; the port's
// backend only hooks the game. Moved here from the per-port copies (runtime/hle/warp.c, same authors, MIT), with the
// port's frame counter, log and build id passed in, a backend parse hook, table columns 7-8 and the [route] lines added.
// Version 2 (12-06): the arrival hold (syshost_warp_controllable), the port's unlocks as Cheats rows with a run queue,
// and the table's needs= prerequisites.
// SPDX-License-Identifier: MIT
#include "syshost_warp.h"
#include "settings_desc.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXT 512
static SyshostWarpPort g_port;
static char g_pre[32], g_root[512];
static const SyshostWarpBackend *g_b;
static SyshostWarpPoint g_table[MAXT], g_arm[SYSHOST_WARP_MAX_ARMED];
static int g_ntable, g_narm, g_next, g_tries;
static uint64_t g_req_frame;  // (0: the current point not requested yet)
static bool g_active, g_build_ok, g_arrived, g_route_failed;
static char g_unlock[64];
static uint64_t g_unlock_at;
static bool g_unlock_done = true;
static char g_route[64], g_route_scene[96];
// version 2
#define NEEDS_MAX 64
static char g_tneeds[MAXT][NEEDS_MAX], g_aneeds[SYSHOST_WARP_MAX_ARMED][NEEDS_MAX];  // table rows / armed points: needs=
static int g_needs_for = -1;   // the armed point whose needs were queued
static uint64_t g_needs_since;
static bool g_needs_gaveup;
static uint32_t g_hold, g_timeout;
static int g_arr_phase;        // 0 none, 1 pending (after a request), 2 arrived, 3 failed
static uint64_t g_arr_req, g_arr_since, g_arr_last;
static char g_arr_name[96];
typedef struct Row { const char *id, *label, *help, *player_help; char key[56]; } Row;
static Row g_rows[SYSHOST_WARP_MAX_UNLOCKS];
static uint32_t g_nrows;
static const SyshostWarpUnlock *g_taken;  // the declaration the rows were made from (kept while the same one comes back)
static uint32_t g_taken_n;
static SetdescItem g_items[SYSHOST_WARP_MAX_UNLOCKS];
static _Atomic uint32_t g_rows_ready;  // 1: the unlock hooks are in on the backend's build
static _Atomic uint32_t g_queued;      // a bit per row: in the queue
static atomic_flag g_qlock = ATOMIC_FLAG_INIT;
static uint8_t g_q[SYSHOST_WARP_MAX_QUEUE], g_qsrc[SYSHOST_WARP_MAX_QUEUE];  // row index, source (0 menu, 1 warp needs)
static int g_qh, g_qn;
static void qlock(void) { while (atomic_flag_test_and_set_explicit(&g_qlock, memory_order_acquire)) {} }
static void qunlock(void) { atomic_flag_clear_explicit(&g_qlock, memory_order_release); }

void syshost_warp_log(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (g_port.log) g_port.log(line);
    else { fputs(line, stderr); fflush(stderr); }
}
#define LOGW syshost_warp_log

static void cpy(char *dst, size_t n, const char *src) {  // (truncating copy)
    size_t l = strlen(src);
    if (l >= n) l = n - 1;
    memcpy(dst, src, l);
    dst[l] = 0;
}

static uint64_t syshost_warp_frame(void) { return g_port.frame ? g_port.frame() : 0; }
bool syshost_warp_active(void) { return g_active; }
bool syshost_warp_build_ok(void) { return g_build_ok; }

static const char *env(const char *suffix) {
    char k[96];
    snprintf(k, sizeof k, "%s_%s", g_pre, suffix);
    const char *v = getenv(k);
    return v && *v ? v : NULL;
}

static int row_of(const char *id, size_t n) {
    for (uint32_t i = 0; i < g_nrows; i++)
        if (strlen(g_rows[i].id) == n && !strncmp(g_rows[i].id, id, n)) return (int)i;
    return -1;
}
static bool needs_ok(const char *list, char *bad, size_t nb) {  // every comma-separated id is a declared unlock
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, ",");
        if (n && row_of(p, n) < 0) { snprintf(bad, nb, "%.*s", (int)n, p); return false; }
        p += n + (p[n] == ',');
    }
    return true;
}

static void load_table(void) {
    char path[1024];
    const char *t = env("WARP_TABLE");
    if (t) snprintf(path, sizeof path, "%s", t);
    else if (g_root[0]) snprintf(path, sizeof path, "%s/warp/warp-table.tsv", g_root);
    else { LOGW("[warp] table: none (no %s_WARP_TABLE and no data root): raw points only\n", g_pre); return; }
    FILE *f = fopen(path, "r");
    if (!f) { LOGW("[warp] table %s: not found (raw points only; run warp discovery)\n", path); return; }
    char line[1024];
    while (fgets(line, sizeof line, f) && g_ntable < MAXT) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        line[strcspn(line, "\r\n")] = 0;
        // id kind a b scene status [at] [key] (tab separated; empty fields are kept)
        char *col[9] = {0};
        int n = 0;
        for (char *p = line; p && n < 9; n++) {
            col[n] = p;
            p = strchr(p, '\t');
            if (p) *p++ = 0;
        }
        if (n < 5 || !col[0][0]) continue;
        SyshostWarpPoint *p = &g_table[g_ntable++];
        memset(p, 0, sizeof *p);
        snprintf(p->id, sizeof p->id, "%s", col[0]);
        snprintf(p->kind, sizeof p->kind, "%s", col[1]);
        p->a = (int32_t)strtol(col[2], NULL, 10), p->b = (int32_t)strtol(col[3], NULL, 10);
        snprintf(p->name, sizeof p->name, "%s", col[4]);
        if (n > 5) snprintf(p->status, sizeof p->status, "%s", col[5]);
        if (n > 6 && col[6][0]) p->at = strtoull(col[6], NULL, 10);
        if (n > 7 && strncmp(col[7], "needs=", 6)) snprintf(p->key, sizeof p->key, "%s", col[7]);
        const char *nd = n > 8 && col[8][0] ? col[8] : n > 7 && !strncmp(col[7], "needs=", 6) ? col[7] : NULL;
        if (nd && !strncmp(nd, "needs=", 6)) nd += 6;
        g_tneeds[g_ntable - 1][0] = 0;
        if (nd && *nd) {
            char bad[64] = "";
            if (!needs_ok(nd, bad, sizeof bad)) {
                LOGW("[warp] table: row %s refused: needs %s is not a declared unlock (SyshostWarpPort.unlocks)\n", p->id, bad);
                g_ntable--;
                continue;
            }
            cpy(g_tneeds[g_ntable - 1], NEEDS_MAX, nd);
        }
    }
    fclose(f);
    LOGW("[warp] table %s: %d points\n", path, g_ntable);
}

static const SyshostWarpPoint *table_find(const char *id) {
    for (int i = 0; i < g_ntable; i++)
        if (!strcmp(g_table[i].id, id)) return &g_table[i];
    return NULL;
}

static const char *g_resolved_needs;  // (resolve -> arm: the table row's needs=)
static int lv_find(const char *id);
static bool lv_point(int k, SyshostWarpPoint *out);
static const char *lv_needs(int k);
static bool raw_point(const char *spec, SyshostWarpPoint *out);
static bool resolve(const char *spec, SyshostWarpPoint *out) {
    int k = lv_find(spec);   // (the port's level table first: the shipped ids)
    if (k >= 0) { g_resolved_needs = lv_needs(k); return lv_point(k, out); }
    const SyshostWarpPoint *t = table_find(spec);
    g_resolved_needs = t ? g_tneeds[t - g_table] : "";
    if (t) { *out = *t; return true; }
    return raw_point(spec, out);
}
static bool raw_point(const char *spec, SyshostWarpPoint *out) {
    memset(out, 0, sizeof *out);
    if (g_b && g_b->parse && g_b->parse(spec, out)) {
        if (!out->id[0]) cpy(out->id, sizeof out->id, spec);
        if (!out->kind[0]) snprintf(out->kind, sizeof out->kind, "raw");
        return true;
    }
    int a, b;
    char tail;
    if (sscanf(spec, "%d:%d%c", &a, &b, &tail) == 2) {
        memset(out, 0, sizeof *out);
        cpy(out->id, sizeof out->id, spec);
        snprintf(out->kind, sizeof out->kind, "raw");
        out->a = a, out->b = b;
        return true;
    }
    return false;
}

static void hex8(const uint8_t *b, char *out) { for (int i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02x", b[i]); }

static bool check_build(const SyshostWarpBackend *b) {
    if (!b) return false;
    if (b->nbuilds == 0) return true;
    if (g_port.has_main_build)
        for (int i = 0; i < b->nbuilds; i++)
            if (!memcmp(g_port.main_build, b->builds[i], 8)) return true;
    char got[17] = "unknown", want[17];
    if (g_port.has_main_build) hex8(g_port.main_build, got);
    hex8(b->builds[0], want);
    LOGW("[warp] off: backend %s was written for main build %s%s, loaded main is %s: warps, unlocks and cheats off\n",
         b->name, want, b->nbuilds > 1 ? " (+more)" : "", got);
    return false;
}

static void route_failed(const char *reason) {
    if (!g_route[0] || g_route_failed || g_arrived) return;
    g_route_failed = true;
    LOGW("[route] failed %s: %s\n", g_route, reason);
}

static void arm(const char *specs) {
    for (const char *p = specs; p && *p && g_narm < SYSHOST_WARP_MAX_ARMED;) {
        const char *end = strchr(p, ';');
        char spec[160];
        snprintf(spec, sizeof spec, "%.*s", end ? (int)(end - p) : (int)strlen(p), p);
        p = end ? end + 1 : NULL;
        char *at = strrchr(spec, '@');
        bool has_at = at != NULL;
        uint64_t frame = has_at ? strtoull(at + 1, NULL, 10) : 0;
        if (at) *at = 0;
        if (!spec[0]) continue;
        SyshostWarpPoint pt;
        if (!resolve(spec, &pt)) {
            LOGW("[warp] failed: %s: not in the table and not a raw point\n", spec);
            route_failed("a warp point of the route is not in the table");
            continue;
        }
        if (has_at) pt.at = frame;
        cpy(g_aneeds[g_narm], NEEDS_MAX, g_resolved_needs);
        g_arm[g_narm++] = pt;
        LOGW("[warp] armed: %s (%s %d:%d \"%s\") from frame %llu%s%s\n", pt.id, pt.kind, pt.a, pt.b, pt.name,
             (unsigned long long)pt.at, g_aneeds[g_narm - 1][0] ? " needs " : "", g_aneeds[g_narm - 1]);
    }
}

#define V1_SIZE offsetof(SyshostWarpPort, unlocks)
// SyshostWarpPort.version: NXGLUE_ABI (2 since the rebuild-unused-delete step; the old SYSHOST_WARP_VERSION 2 is the same value)
#define WARP_VERSION_OK(v) NXGLUE_ABI_OK(v)

// ---- the port's unlocks: Cheats rows (version 2)
static bool label_ok(const char *s) {
    if (!s || !*s || strlen(s) > SETDESC_LABEL_MAX) return false;
    for (; *s; s++) if (*s < 0x20 || *s > 0x7e) return false;
    return true;
}
static void rows_take(const SyshostWarpUnlock *u, uint32_t n) {
    if (u == g_taken && n == g_taken_n) return;  // (the same declaration: the menu's list stays as it is)
    if (g_nrows && g_taken && u) LOGW("[unlock] the unlock declaration changed: pass the same array to syshost_warp_unlock_settings and SyshostWarpPort.unlocks\n");
    g_taken = u, g_taken_n = n, g_nrows = 0;
    if (!u || !n) return;
    if (n > SYSHOST_WARP_MAX_UNLOCKS) {
        LOGW("[unlock] %u unlocks declared, the first %d kept\n", n, SYSHOST_WARP_MAX_UNLOCKS);
        n = SYSHOST_WARP_MAX_UNLOCKS;
    }
    for (uint32_t i = 0; i < n; i++) {
        const char *why = !u[i].id || !u[i].id[0] || strlen(u[i].id) > 40 || strchr(u[i].id, ',') ? "id (1-40 bytes, no comma)"
                          : !label_ok(u[i].label) ? "label (1-26 printable ASCII)"
                          : row_of(u[i].id, strlen(u[i].id)) >= 0 ? "id (declared twice)" : NULL;
        if (why) { LOGW("[unlock] declared unlock %u refused: bad %s\n", i, why); continue; }
        Row *r = &g_rows[g_nrows];
        r->id = u[i].id, r->label = u[i].label, r->help = u[i].help ? u[i].help : "";
        r->player_help = u[i].player_help ? u[i].player_help : "Changes the playing save file; the game saves it at its next save.";
        snprintf(r->key, sizeof r->key, "unlock_%s", u[i].id);
        g_items[g_nrows] = (SetdescItem){.size = sizeof(SetdescItem), .id = g_nrows, .type = SETDESC_ACTION,
                                         .flags = SETDESC_F_NO_PERSIST, .audience = SETDESC_AUD_PLAYER, .order = 10 * (g_nrows + 1),
                                         .key = r->key, .label = r->label, .page = "cheats", .help = r->help,
                                         .player_help = r->player_help};
        g_nrows++;
    }
}
// a normal run (no warp armed): the backend's unlock hooks, so the rows have something to run on
static void rows_install(bool v2) {
    if (!g_nrows) return;
    bool (*fn)(void) = !g_b ? NULL : v2 && g_b->install_unlocks ? g_b->install_unlocks : g_b->install;
    bool ok = g_build_ok && g_b && g_b->unlock && fn && fn();
    atomic_store(&g_rows_ready, ok ? 1u : 0u);
    LOGW("[unlock] cheat rows %s (%u rows, backend %s)\n", ok ? "on" : !g_build_ok ? "off: not the build the backend was written for"
                                                         : "off: the backend's unlock hooks are not available", g_nrows,
         g_b ? g_b->name : "(none)");
}
static bool q_push(int row, int src) {  // (any thread)
    qlock();
    bool ok = g_qn < SYSHOST_WARP_MAX_QUEUE && !((atomic_load(&g_queued) >> row) & 1u);
    if (ok) {
        int i = (g_qh + g_qn++) % SYSHOST_WARP_MAX_QUEUE;
        g_q[i] = (uint8_t)row, g_qsrc[i] = (uint8_t)src;
        atomic_fetch_or(&g_queued, 1u << row);
    }
    qunlock();
    return ok;
}
static int q_head(int *src) {
    qlock();
    int r = g_qn ? g_q[g_qh] : -1;
    if (src) *src = g_qn ? g_qsrc[g_qh] : 0;
    qunlock();
    return r;
}
static void q_pop(void) {
    qlock();
    if (g_qn) atomic_fetch_and(&g_queued, ~(1u << g_q[g_qh])), g_qh = (g_qh + 1) % SYSHOST_WARP_MAX_QUEUE, g_qn--;
    qunlock();
}

static int32_t ur_get(void *ctx, uint32_t id, int32_t *v) {
    (void)ctx;
    if (id >= g_nrows || !v) return SETDESC_E_INVALID;
    *v = 0;
    return SETDESC_OK;
}
static int32_t ur_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    (void)ctx, (void)origin;
    if (id >= g_nrows || v != 1) return SETDESC_E_INVALID;
    if (!atomic_load(&g_rows_ready)) return SETDESC_E_LOCKED;
    if (!q_push((int)id, 0)) { LOGW("[unlock] queued already: %s source=menu\n", g_rows[id].id); return SETDESC_OK; }
    LOGW("[unlock] queued: %s source=menu (runs at the backend's next unlock point)\n", g_rows[id].id);
    return SETDESC_OK;
}
static int32_t ur_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    (void)ctx, (void)id;
    if (buf && n) buf[0] = 0;
    return 0;
}
static int32_t ur_set_text(void *ctx, uint32_t id, const char *t, uint32_t origin) {
    (void)ctx, (void)id, (void)t, (void)origin;
    return SETDESC_E_INVALID;
}
static int32_t ur_state(void *ctx, uint32_t id, SetdescState *out) {
    (void)ctx;
    if (id >= g_nrows || !out || out->size < 2 * sizeof(uint32_t)) return SETDESC_E_INVALID;
    SetdescState s = {.size = sizeof s, .available = atomic_load(&g_rows_ready), .pending = (atomic_load(&g_queued) >> id) & 1u};
    uint32_t n = out->size < sizeof s ? out->size : (uint32_t)sizeof s;
    s.size = n;
    memcpy(out, &s, n);
    return SETDESC_OK;
}
static int32_t ur_choices(void *ctx, uint32_t id, SetdescDynChoice *o, uint32_t cap, uint32_t *n) {
    (void)ctx, (void)id, (void)o, (void)cap;
    if (n) *n = 0;
    return SETDESC_E_INVALID;
}
static uint32_t ur_generation(void *ctx) { (void)ctx; return atomic_load(&g_rows_ready); }
static SetdescList g_list;

// ---- level select (12-15): the port's level table (SyshostWarpPort.levels, ports/<code>/runtime/warps.tsv)
typedef struct Level {
    char id[32], label[SETDESC_LABEL_MAX + 1], point[128], scene[96], needs[NEEDS_MAX], help[160], key[40];
    bool bad;                  // its needs= names an unlock the port did not declare (checked at init): never available
} Level;
static Level g_lv[SYSHOST_WARP_MAX_LEVELS];
static uint32_t g_nlv, g_nlvb;
static uint8_t g_lvb[SYSHOST_WARP_LEVEL_BUILDS][8];
static char *g_lv_src;                 // a copy of the text parsed (the same text again keeps the list)
static bool g_lv_gate;                 // the running main is one of the table's builds (init)
static SetdescItem g_lvi[SYSHOST_WARP_MAX_LEVELS];
static SetdescList g_lvl;
static _Atomic uint32_t g_lv_ready;    // 1: the gate is open and the backend's hooks are in
static _Atomic int32_t g_lv_pick = -1; // the row the menu asked for, not armed yet (-1: none)
static _Atomic int32_t g_lv_cur = -1;  // the row armed from the menu, until its scene change or failure

static int lv_find(const char *id) {
    for (uint32_t i = 0; i < g_nlv; i++) if (!strcmp(g_lv[i].id, id)) return (int)i;
    return -1;
}
static bool lv_ident(const char *s, size_t max) {
    size_t n = strlen(s);
    if (!n || n > max) return false;
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) return false;
    return true;
}
static bool lv_text(const char *s, size_t max) {   // printable ASCII, 1..max
    size_t n = strlen(s);
    if (!n || n > max) return false;
    for (; *s; s++) if (*s < 0x20 || *s > 0x7e) return false;
    return true;
}
static int lv_hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
// the table: '#build_id<TAB><16+ hex>' lines (1-8), other '#' lines and empty lines are comments; a row is 6 tab-separated
// columns: id label point scene needs help ('-' = none for scene, needs, help). false + why (line, column) on a bad table.
static bool lv_parse(const char *text, char *why, size_t nw) {
    g_nlv = g_nlvb = 0;
    size_t len = strlen(text);
    if (len > SYSHOST_WARP_LEVELS_MAX_BYTES) { snprintf(why, nw, "%zu bytes, at most %d", len, SYSHOST_WARP_LEVELS_MAX_BYTES); return false; }
    unsigned line = 0;
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, "\n");
        char buf[1024];
        line++;
        if (n >= sizeof buf) { snprintf(why, nw, "line %u: longer than %zu bytes", line, sizeof buf - 1); return false; }
        memcpy(buf, p, n), buf[n] = 0;
        p += n + (p[n] == '\n');
        if (n && buf[n - 1] == '\r') buf[--n] = 0;
        if (!strncmp(buf, "#build_id", 9) && (buf[9] == '\t' || buf[9] == ' ')) {
            const char *h = buf + 10;
            while (*h == ' ' || *h == '\t') h++;
            int k = 0;
            uint8_t id[8];
            while (lv_hex(h[0]) >= 0 && lv_hex(h[1]) >= 0) { if (k < 8) id[k] = (uint8_t)(lv_hex(h[0]) << 4 | lv_hex(h[1])); k++, h += 2; }
            if (k < 8 || (*h && *h != ' ' && *h != '\t')) { snprintf(why, nw, "line %u: a build line needs at least 16 hex digits", line); return false; }
            if (g_nlvb == SYSHOST_WARP_LEVEL_BUILDS) { snprintf(why, nw, "line %u: more than %d build lines", line, SYSHOST_WARP_LEVEL_BUILDS); return false; }
            memcpy(g_lvb[g_nlvb++], id, 8);
            continue;
        }
        if (!n || buf[0] == '#') continue;
        char *col[7] = {0};
        int nc = 0;
        for (char *q = buf; q && nc < 7; nc++) { col[nc] = q; q = strchr(q, '\t'); if (q) *q++ = 0; }
        if (nc != 6) { snprintf(why, nw, "line %u: %d columns, a row has 6 (id label point scene needs help)", line, nc); return false; }
        if (g_nlv == SYSHOST_WARP_MAX_LEVELS) { snprintf(why, nw, "line %u: more than %d rows", line, SYSHOST_WARP_MAX_LEVELS); return false; }
        Level *L = &g_lv[g_nlv];
        memset(L, 0, sizeof *L);
        if (!lv_ident(col[0], sizeof L->id - 1)) { snprintf(why, nw, "line %u column 1: id: [a-z0-9_], 1-%zu", line, sizeof L->id - 1); return false; }
        if (lv_find(col[0]) >= 0) { snprintf(why, nw, "line %u column 1: id %s used twice", line, col[0]); return false; }
        if (!lv_text(col[1], SETDESC_LABEL_MAX)) { snprintf(why, nw, "line %u column 2: label: printable ASCII, 1-%d", line, SETDESC_LABEL_MAX); return false; }
        if (!lv_text(col[2], sizeof L->point - 1) || strchr(col[2], ';') || strchr(col[2], '@') || !strcmp(col[2], "-")) {
            snprintf(why, nw, "line %u column 3: point: the backend's point spec (no ; or @), 1-%zu", line, sizeof L->point - 1);
            return false;
        }
        if (!lv_text(col[3], sizeof L->scene - 1)) { snprintf(why, nw, "line %u column 4: scene: a name or -", line); return false; }
        if (strcmp(col[4], "-") && (!lv_text(col[4], NEEDS_MAX - 1) || strchr(col[4], ' '))) { snprintf(why, nw, "line %u column 5: needs: unlock ids split by , or -", line); return false; }
        if (!lv_text(col[5], sizeof L->help - 1)) { snprintf(why, nw, "line %u column 6: help: one line of printable ASCII or -", line); return false; }
        cpy(L->id, sizeof L->id, col[0]);
        cpy(L->label, sizeof L->label, col[1]);
        cpy(L->point, sizeof L->point, col[2]);
        cpy(L->scene, sizeof L->scene, strcmp(col[3], "-") ? col[3] : "");
        cpy(L->needs, sizeof L->needs, strcmp(col[4], "-") ? col[4] : "");
        cpy(L->help, sizeof L->help, strcmp(col[5], "-") ? col[5] : L->label);
        snprintf(L->key, sizeof L->key, "warp_%s", L->id);
        g_lvi[g_nlv] = (SetdescItem){.size = sizeof(SetdescItem), .id = g_nlv, .type = SETDESC_ACTION, .flags = SETDESC_F_NO_PERSIST,
                                     .audience = SETDESC_AUD_PLAYER, .order = 10 * (g_nlv + 1), .key = L->key, .label = L->label,
                                     .page = "level_select", .help = L->help,
                                     .player_help = "A cheat: the game goes there at its next safe point. Play on a save you can spare."};
        g_nlv++;
    }
    if (!g_nlv) { snprintf(why, nw, "no rows"); return false; }
    if (!g_nlvb) { snprintf(why, nw, "no #build_id line (a level table names the builds its points were written for)"); g_nlv = 0; return false; }
    return true;
}
// parse once per text (a NULL or bad text: no rows); true = rows
static bool lv_take(const char *text) {
    if (!text || !*text) { g_nlv = 0; free(g_lv_src), g_lv_src = NULL; return false; }
    if (g_lv_src && !strcmp(g_lv_src, text)) return g_nlv > 0;
    free(g_lv_src);
    size_t tl = strlen(text) + 1;
    if ((g_lv_src = malloc(tl))) memcpy(g_lv_src, text, tl);
    char why[200] = "";
    if (!lv_parse(text, why, sizeof why)) { g_nlv = 0; LOGW("[warp] level table refused: %s: no level select\n", why); }
    return g_nlv > 0;
}
// init: the build gate and each row's needs= against the declared unlocks
static void lv_check(void) {
    g_lv_gate = false;
    for (uint32_t i = 0; i < g_nlvb && g_port.has_main_build; i++) g_lv_gate |= !memcmp(g_lvb[i], g_port.main_build, 8);
    for (uint32_t i = 0; i < g_nlv; i++) {
        char bad[64] = "";
        g_lv[i].bad = g_lv[i].needs[0] && !needs_ok(g_lv[i].needs, bad, sizeof bad);
        if (g_lv[i].bad) LOGW("[warp] level %s off: needs %s is not a declared unlock (SyshostWarpPort.unlocks)\n", g_lv[i].id, bad);
    }
    if (g_nlv && !g_lv_gate) {
        char got[17] = "unknown";
        if (g_port.has_main_build) for (int k = 0; k < 8; k++) snprintf(got + 2 * k, 3, "%02x", g_port.main_build[k]);
        LOGW("[warp] level select off: the loaded main %s is not one of the level table's %u builds\n", got, g_nlvb);
    }
}
static bool raw_point(const char *spec, SyshostWarpPoint *out);
// a level row as a point: the backend's own form of its point (or <a>:<b>), with the row's id and scene
static bool lv_point(int k, SyshostWarpPoint *out) {
    const Level *L = &g_lv[k];
    if (!raw_point(L->point, out)) return false;
    cpy(out->id, sizeof out->id, L->id);
    snprintf(out->kind, sizeof out->kind, "level");
    if (L->scene[0]) cpy(out->name, sizeof out->name, L->scene);
    return true;
}
static int32_t lv_get(void *ctx, uint32_t id, int32_t *v) {
    (void)ctx;
    if (id >= g_nlv || !v) return SETDESC_E_INVALID;
    *v = 0;
    return SETDESC_OK;
}
static int32_t lv_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    (void)ctx, (void)origin;
    if (id >= g_nlv || v != 1) return SETDESC_E_INVALID;
    if (!atomic_load(&g_lv_ready) || g_lv[id].bad) return SETDESC_E_LOCKED;
    int32_t was = atomic_exchange(&g_lv_pick, (int32_t)id);
    LOGW("[warp] level select: %s queued source=menu%s%s (armed at the backend's next safe point)\n", g_lv[id].id,
         was >= 0 && was != (int32_t)id ? ", replaces " : "", was >= 0 && was != (int32_t)id ? g_lv[was].id : "");
    return SETDESC_OK;
}
static int32_t lv_state(void *ctx, uint32_t id, SetdescState *out) {
    (void)ctx;
    if (id >= g_nlv || !out || out->size < 2 * sizeof(uint32_t)) return SETDESC_E_INVALID;
    SetdescState s = {.size = sizeof s, .available = atomic_load(&g_lv_ready) && !g_lv[id].bad,
                      .pending = atomic_load(&g_lv_pick) == (int32_t)id || atomic_load(&g_lv_cur) == (int32_t)id};
    uint32_t n = out->size < sizeof s ? out->size : (uint32_t)sizeof s;
    s.size = n;
    memcpy(out, &s, n);
    return SETDESC_OK;
}
static uint32_t lv_generation(void *ctx) { (void)ctx; return atomic_load(&g_lv_ready); }
const SetdescList *syshost_warp_level_settings(const char *levels) {
    if (!lv_take(levels)) return NULL;
    g_lvl = (SetdescList){.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "syshost", .section = "level_select",
                          .items = g_lvi, .count = g_nlv, .item_stride = sizeof(SetdescItem), .get = lv_get, .set = lv_set,
                          .get_text = ur_get_text, .set_text = ur_set_text, .state = lv_state, .choices = ur_choices,
                          .generation = lv_generation};
    return &g_lvl;
}
// a normal run of a port that ships a level table (gate open): the backend's whole install, so a menu pick has hooks
static bool lv_install(void) {
    bool ok = g_b && g_b->install && g_b->install();
    atomic_store(&g_lv_ready, ok ? 1u : 0u);
    LOGW("[warp] level select %s (%u destinations, backend %s)\n", ok ? "on" : "off: the backend's hooks are not available", g_nlv,
         g_b ? g_b->name : "(none)");
    if (g_nrows) {
        bool u = ok && g_b->unlock;
        atomic_store(&g_rows_ready, u ? 1u : 0u);
        LOGW("[unlock] cheat rows %s (%u rows, backend %s)\n", u ? "on" : "off: the backend's unlock hooks are not available", g_nrows,
             g_b ? g_b->name : "(none)");
    }
    return ok;
}
// the game thread (syshost_warp_due): a menu pick becomes the armed point once nothing is in flight
static void lv_arm_pick(void) {
    int32_t k = atomic_load(&g_lv_pick);
    if (k < 0 || g_next < g_narm) return;
    atomic_store(&g_lv_pick, -1);
    if ((uint32_t)k >= g_nlv || !atomic_load(&g_lv_ready)) return;
    g_narm = g_next = 0, g_req_frame = 0, g_tries = 0, g_needs_for = -1;
    SyshostWarpPoint pt;
    if (!lv_point(k, &pt)) { LOGW("[warp] failed: %s: the level's point %s is not one the backend reads\n", g_lv[k].id, g_lv[k].point); return; }
    pt.at = 0;
    cpy(g_aneeds[0], NEEDS_MAX, g_lv[k].needs);
    g_arm[g_narm++] = pt;
    atomic_store(&g_lv_cur, k);
    LOGW("[warp] armed: %s (level %d:%d \"%s\") source=menu%s%s\n", pt.id, pt.a, pt.b, pt.name, g_aneeds[0][0] ? " needs " : "", g_aneeds[0]);
}
static const char *lv_needs(int k) { return g_lv[k].needs; }
const SetdescList *syshost_warp_unlock_settings(const SyshostWarpUnlock *unlocks, uint32_t n) {
    rows_take(unlocks, n);
    if (!g_nrows) return NULL;
    g_list = (SetdescList){.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "syshost", .section = "cheats",
                           .items = g_items, .count = g_nrows, .item_stride = sizeof(SetdescItem), .get = ur_get, .set = ur_set,
                           .get_text = ur_get_text, .set_text = ur_set_text, .state = ur_state, .choices = ur_choices,
                           .generation = ur_generation};
    return &g_list;
}

bool syshost_warp_init(const SyshostWarpPort *port, const SyshostWarpBackend *b) {
    memset(&g_port, 0, sizeof g_port);
    g_pre[0] = g_root[0] = g_route[0] = g_route_scene[0] = g_unlock[0] = 0;
    g_b = NULL, g_ntable = g_narm = g_next = g_tries = 0, g_req_frame = 0, g_unlock_at = 0;
    g_active = g_build_ok = g_arrived = g_route_failed = false, g_unlock_done = true;
    g_needs_for = -1, g_needs_since = 0, g_arr_phase = 0, g_arr_req = g_arr_since = g_arr_last = 0, g_arr_name[0] = 0;
    g_qh = g_qn = 0, g_hold = SYSHOST_WARP_ARRIVE_HOLD, g_timeout = SYSHOST_WARP_ARRIVE_TIMEOUT;
    atomic_store(&g_rows_ready, 0u), atomic_store(&g_queued, 0u);
    atomic_store(&g_lv_ready, 0u), atomic_store(&g_lv_pick, -1), atomic_store(&g_lv_cur, -1), g_lv_gate = false;
    if (!port || port->size < V1_SIZE || !WARP_VERSION_OK(port->version) || !port->prefix ||
        strlen(port->prefix) >= sizeof g_pre || !port->frame) {
        fprintf(stderr, "[warp] init: bad SyshostWarpPort (size, version, prefix or frame): warps off\n");
        return false;
    }
    memcpy(&g_port, port, port->size < sizeof g_port ? port->size : sizeof g_port);  // (v1: the v2 fields stay 0)
    bool v2 = port->size >= offsetof(SyshostWarpPort, levels);   // (the version-2 fields go by size, S2L F2; levels: 12-15)
    if (!v2) g_port.unlocks = NULL, g_port.nunlocks = g_port.arrive_hold = g_port.arrive_timeout = 0;
    if (port->size < offsetof(SyshostWarpPort, levels) + sizeof port->levels) g_port.levels = NULL;
    if (g_port.arrive_hold) g_hold = g_port.arrive_hold;
    if (g_port.arrive_timeout) g_timeout = g_port.arrive_timeout;
    snprintf(g_pre, sizeof g_pre, "%s", port->prefix);
    if (port->data_root) snprintf(g_root, sizeof g_root, "%s", port->data_root);
    g_port.prefix = g_pre, g_port.data_root = g_root[0] ? g_root : NULL;
    g_b = b;
    g_build_ok = check_build(b);
    rows_take(g_port.unlocks, g_port.nunlocks);
    if (lv_take(g_port.levels)) lv_check();
    bool lv = g_nlv && g_lv_gate && g_build_ok;   // (the level select wants the backend's hooks in every run)
    const char *w = env("WARP"), *u = env("UNLOCK"), *r = env("ROUTE"), *rs = env("ROUTE_SCENE");
    bool list = env("WARP_LIST") != NULL, ulist = env("UNLOCK_LIST") != NULL;
    if (r) snprintf(g_route, sizeof g_route, "%s", r);
    if (rs) snprintf(g_route_scene, sizeof g_route_scene, "%s", rs);
    if (!w && !u && !r && !rs && !list && !ulist) {
        if (lv) lv_install();
        else rows_install(v2);
        return false;
    }
    load_table();
    if (list) {
        LOGW("[warp] list: %u levels (id, point, scene, label)%s\n", g_nlv, g_nlv && !g_lv_gate ? ": off on this build" : "");
        for (uint32_t i = 0; i < g_nlv; i++) LOGW("[warp]   %s\t%s\t%s\t%s\n", g_lv[i].id, g_lv[i].point, g_lv[i].scene, g_lv[i].label);
        LOGW("[warp] list: %d points (id, kind, key, scene, status)\n", g_ntable);
        for (int i = 0; i < g_ntable; i++) {
            const SyshostWarpPoint *p = &g_table[i];
            if (strcmp(p->kind, "unlock")) LOGW("[warp]   %s\t%s\t%d:%d\t%s\t%s\n", p->id, p->kind, p->a, p->b, p->name, p->status);
        }
    }
    if (ulist) {
        LOGW("[unlock] list: all%s\n", b && b->unlock ? "" : " (this backend has no unlocks)");
        for (uint32_t i = 0; i < g_nrows; i++) LOGW("[unlock]   %s\t%s (Cheats row)\n", g_rows[i].id, g_rows[i].label);
        for (int i = 0; i < g_ntable; i++)
            if (!strcmp(g_table[i].kind, "unlock")) LOGW("[unlock]   %s\t%s\n", g_table[i].id, g_table[i].name);
    }
    if (!g_build_ok) {  // (check_build logged the off line: arm nothing, so the log shows no armed lines either)
        if (w || u || r || rs) LOGW("[warp] nothing armed: %s%s%s ignored on this build\n", w ? "WARP" : "", w && u ? " + " : "", u ? "UNLOCK" : "");
        route_failed("the warp backend is off on this build");
        rows_install(v2);
        return false;
    }
    if (w) arm(w);
    else if (r && !rs) {
        if (table_find(r) || lv_find(r) >= 0) arm(r);
        else route_failed("no warp-table row with the route's name and no ROUTE_SCENE");
    }
    if (u) {
        char spec[96];
        snprintf(spec, sizeof spec, "%s", u);
        char *at = strchr(spec, '@');
        g_unlock_at = at ? strtoull(at + 1, NULL, 10) : 0;
        if (at) *at = 0;
        cpy(g_unlock, sizeof g_unlock, spec);
        g_unlock_done = false;
        LOGW("[unlock] armed: %s from frame %llu\n", g_unlock, (unsigned long long)g_unlock_at);
    }
    if (g_route[0])
        LOGW("[route] %s: %s\n", g_route, g_narm ? "by warp" : g_route_scene[0] ? "waits for its scene" : "no way in");
    g_active = g_narm || !g_unlock_done || g_route_scene[0];
    if (g_active && !(b && b->install && b->install())) {
        LOGW("[warp] failed: backend %s not available on this build: nothing armed fires\n", b ? b->name : "(none)");
        route_failed("the warp backend is not available on this build");
        g_narm = 0, g_unlock_done = true, g_active = false;
    }
    if (g_active) LOGW("[warp] dev tool on (backend %s): use a scratch save\n", b->name);
    if (g_active) {
        if (g_nrows) atomic_store(&g_rows_ready, 1u), LOGW("[unlock] cheat rows on (%u rows; backend installed by the warp)\n", g_nrows);
        if (lv) atomic_store(&g_lv_ready, 1u), LOGW("[warp] level select on (%u destinations; backend installed by the warp)\n", g_nlv);
    } else if (lv) lv_install();
    else rows_install(v2);
    return g_active;
}

// the current point's needs=: queue them once, then wait until they ran (at most SYSHOST_WARP_NEEDS_WAIT frames)
static bool needs_done(uint64_t now) {
    const char *list = g_aneeds[g_next];
    if (g_needs_for != g_next) {
        g_needs_for = g_next, g_needs_since = now, g_needs_gaveup = false;
        for (const char *p = list; *p;) {
            size_t n = strcspn(p, ",");
            int r = n ? row_of(p, n) : -1;
            if (r >= 0) {
                q_push(r, 1);
                LOGW("[unlock] queued: %s source=warp (needed by %s)\n", g_rows[r].id, g_arm[g_next].id);
            }
            p += n + (p[n] == ',');
        }
    }
    bool pending = false;
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, ",");
        int r = n ? row_of(p, n) : -1;
        if (r >= 0 && ((atomic_load(&g_queued) >> r) & 1u)) pending = true;
        p += n + (p[n] == ',');
    }
    if (!pending) return true;
    if (now - g_needs_since < SYSHOST_WARP_NEEDS_WAIT) return false;
    if (!g_needs_gaveup) {
        LOGW("[warp] needs: %s: unlocks %s not run %d frames after they were queued: requesting anyway\n", g_arm[g_next].id, list,
             SYSHOST_WARP_NEEDS_WAIT);
        g_needs_gaveup = true;
    }
    return true;
}

const SyshostWarpPoint *syshost_warp_due(void) {
    if (atomic_load_explicit(&g_lv_pick, memory_order_relaxed) >= 0) lv_arm_pick();
    while (g_next < g_narm) {
        const SyshostWarpPoint *p = &g_arm[g_next];
        uint64_t now = syshost_warp_frame();
        if (now < p->at) return NULL;
        if (g_aneeds[g_next][0] && !needs_done(now)) return NULL;  // (its unlocks run first)
        if (g_req_frame && now - g_req_frame < SYSHOST_WARP_RETRY_FRAMES) return NULL;  // (waiting for the scene)
        if (g_req_frame && ++g_tries >= SYSHOST_WARP_MAX_TRIES) {
            syshost_warp_failed(p, "no scene change after the retries");
            continue;
        }
        if (g_req_frame)
            LOGW("[warp] retry %d: %s (no scene change %d frames after the request)\n", g_tries, p->id, SYSHOST_WARP_RETRY_FRAMES);
        return p;
    }
    return NULL;
}

void syshost_warp_requested(const SyshostWarpPoint *p, const char *how) {
    uint64_t f = syshost_warp_frame();
    g_req_frame = f ? f : 1;
    LOGW("[warp] requested: %s (%d:%d) at frame %llu: %s\n", p->id, p->a, p->b, (unsigned long long)f, how ? how : "");
    g_arr_phase = 1, g_arr_req = f, g_arr_since = g_arr_last = 0;  // (the arrival hold: syshost_warp_controllable)
    cpy(g_arr_name, sizeof g_arr_name, p->name[0] ? p->name : p->id);
}

void syshost_warp_arrival_name(const char *name) {
    if (g_arr_phase == 1 && name && *name) cpy(g_arr_name, sizeof g_arr_name, name);
}
bool syshost_warp_arrival_pending(void) { return g_arr_phase == 1; }

void syshost_warp_controllable(bool ok) {
    if (g_arr_phase != 1) return;
    uint64_t f = syshost_warp_frame();
    if (!ok || (g_arr_last && f > g_arr_last + 2)) g_arr_since = 0;
    if (ok && !g_arr_since) g_arr_since = f ? f : 1;
    g_arr_last = f;
    if (ok && f >= g_arr_since + g_hold) {
        LOGW("[warp] arrived %s controllable frame=%llu (play since frame %llu)\n", g_arr_name, (unsigned long long)f,
             (unsigned long long)g_arr_since);
        g_arr_phase = 2;
    } else if (f > g_arr_req + g_timeout) {
        LOGW("[warp] failed: %s at frame %llu: not controllable %u frames after the request\n", g_arr_name, (unsigned long long)f,
             g_timeout);
        g_arr_phase = 3;
        char why[160];
        snprintf(why, sizeof why, "%s not controllable %u frames after the warp", g_arr_name, g_timeout);
        route_failed(why);
    }
}

static void arrive(const char *name, const char *scene) {
    if (g_arrived) return;
    g_arrived = true;
    LOGW("[route] arrived %s scene=%s frame=%llu\n", name, scene && scene[0] ? scene : "?", (unsigned long long)syshost_warp_frame());
}

void syshost_warp_scene_started(const char *scene) {
    uint64_t f = syshost_warp_frame();
    LOGW("[warp] scene start: %s at frame %llu\n", scene ? scene : "?", (unsigned long long)f);
    if (g_next < g_narm && g_req_frame) {
        const SyshostWarpPoint *p = &g_arm[g_next];
        if (p->name[0] && scene && strcmp(scene, p->name)) return;  // (another scene: e.g. a demo on the way)
        LOGW("[warp] scene changed: %s -> %s at frame %llu (requested at %llu): ok\n", p->id, scene ? scene : "?",
             (unsigned long long)f, (unsigned long long)g_req_frame);
        g_next++, g_req_frame = 0, g_tries = 0;
        if (atomic_load(&g_lv_cur) >= 0) { atomic_store(&g_lv_cur, -1); return; }   // (a menu pick: no [route] line)
        if (g_next == g_narm && !g_route_failed) arrive(g_route[0] ? g_route : p->id, scene ? scene : p->name);
        return;
    }
    if (g_route_scene[0] && g_next >= g_narm && !g_route_failed && scene && !strcmp(scene, g_route_scene))
        arrive(g_route[0] ? g_route : "scene", scene);
}

void syshost_warp_failed(const SyshostWarpPoint *p, const char *reason) {
    LOGW("[warp] failed: %s at frame %llu: %s\n", p->id, (unsigned long long)syshost_warp_frame(), reason ? reason : "?");
    if (g_next < g_narm && p == &g_arm[g_next]) g_next++, g_req_frame = 0, g_tries = 0;
    if (atomic_load(&g_lv_cur) >= 0) { atomic_store(&g_lv_cur, -1); return; }   // (a menu pick: not the route's)
    char why[200];
    snprintf(why, sizeof why, "warp %s failed: %s", p->id, reason ? reason : "?");
    route_failed(why);
}

const char *syshost_warp_unlock_due(void) {
    if (!g_unlock_done && syshost_warp_frame() >= g_unlock_at) return g_unlock;
    int r = atomic_load(&g_queued) ? q_head(NULL) : -1;
    return r >= 0 ? g_rows[r].id : NULL;
}

void syshost_warp_unlock_run(const char *id) {
    if (!id) return;
    bool env = !g_unlock_done && (id == g_unlock || !strcmp(id, g_unlock));
    int src = 0, r = env ? -1 : q_head(&src);
    const char *tag = "";
    if (r >= 0 && !strcmp(id, g_rows[r].id)) q_pop(), tag = src ? " source=warp" : " source=menu";
    else g_unlock_done = true;  // (the env unlock, or an id the backend passed itself)
    char why[160] = "";
    LOGW("[unlock] requested: %s at frame %llu%s\n", id, (unsigned long long)syshost_warp_frame(), tag);
    if (!g_b || !g_b->unlock) { LOGW("[unlock] failed: %s%s: backend %s has no unlocks\n", id, tag, g_b ? g_b->name : "(none)"); return; }
    if (g_b->unlock(id, why, sizeof why)) LOGW("[unlock] done: %s%s%s%s\n", id, tag, why[0] ? ": " : "", why);
    else LOGW("[unlock] failed: %s%s: %s\n", id, tag, why[0] ? why : "?");
}
