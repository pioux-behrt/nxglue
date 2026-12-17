// Built-in cheats from a per-game table (CONTRACTS 13). SPDX-License-Identifier: MIT
#include "kernel/internal.h"
#include "nxglue_cheats.h"
#include "settings_desc.h"
#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { AP_HOOK = 0, AP_CALL = 1, AP_WRITE = 2, AP_PRESET = 3 };
#define CH_MAX_PRESET 128u   // preset targets of a table (all preset rows together)
enum { WT_U8 = 1, WT_U16 = 2, WT_U32 = 4, WT_U64 = 8, WT_F32 = 0x14 };
#define CH_MAX_CHOICES 16u

typedef struct WTarget {            // one target of a write row (`;` between targets)
    const char *anchor;            // NULL = module.main, else the anchor name
    uint64_t off;
    uint32_t wtype;                // WT_*
    const char *vname;             // write value "=name" (NULL: literal)
    int64_t vint; double vf;       // the literal
    uint32_t has_off;              // an off value, written once when the row goes from on to off
    const char *offname;           // off value "=name" (NULL: literal)
    int64_t offint; double offf;
    uint32_t expect;               // `:expect`: before the row's first write the target holds the off value, else locked
} WTarget;

typedef struct Row {
    uint32_t apply, addr;          // AP_*; addr: build-ID gated (write rows, `addr` hook rows)
    WTarget t[NXRT_CHEATS_MAX_TARGETS];
    uint32_t nt;                   // write: targets
    uint32_t has_off;              // write: every target has an off value (off_due)
    uint32_t checked;              // write: the expect check passed (or the row has none)
    uint32_t first_choice;         // index into g.choices
    const char *lock_note;         // nxrt_cheat_lock: off with this note (until the table is unloaded or replaced)
    uint32_t pt_first, pt_n;       // preset: its targets in g.pt
    char *pt_spec;                 // preset: the apply text after "preset:" (resolved after the last row)
} Row;
typedef struct PTarget { int32_t choice, val; uint32_t row; } PTarget;   // preset choice -> row = val

static struct {
    char *text;                                    // the table copy; every string points into it or into names
    char *names;                                   // generated choice text forms
    char *raw;                                     // an untouched copy of the table text (a parse of the same text
    size_t len;                                    // keeps the rows: see nxrt_cheats_parse)
    NxrtCheatPort port;
    uint32_t n, nchoices, gate_ok;
    Row rows[NXRT_CHEATS_MAX_ROWS];
    SetdescItem items[NXRT_CHEATS_MAX_ROWS];
    SetdescChoice choices[NXRT_CHEATS_MAX_ROWS * CH_MAX_CHOICES];
    _Atomic int32_t val[NXRT_CHEATS_MAX_ROWS];     // the stored values
    _Atomic uint32_t writes_on;                    // write rows on, plus off values pending (tick fast path)
    _Atomic uint32_t off_due[NXRT_CHEATS_MAX_ROWS];// 1: the row went from on to off; its off value is not written yet
    _Atomic uint32_t gen;
    PTarget pt[CH_MAX_PRESET];
    uint32_t npt;
    SetdescList list;
    char note[64];
    char section[32];                              // the list's ini section (`#section`, default "cheats")
} g;

static int parse_i64(const char *s, int64_t *out) {
    if (!s || !*s) return 0;
    errno = 0; char *e; long long v = strtoll(s, &e, 0);
    if (errno || *e) return 0;
    *out = v; return 1;
}
static int printable(const char *s, size_t max, int allow_comma) {
    size_t n = strlen(s);
    if (n == 0 || n > max) return 0;
    for (; *s; s++) if (*s < 0x20 || *s > 0x7e || (!allow_comma && *s == ',')) return 0;
    return 1;
}
static int ident(const char *s, size_t max) {
    size_t n = strlen(s);
    if (n == 0 || n > max) return 0;
    for (; *s; s++) if (!(islower((unsigned char)*s) || isdigit((unsigned char)*s) || *s == '_')) return 0;
    return 1;
}
static int hexval(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static int effective_locked(uint32_t i) { return g.rows[i].lock_note || (g.rows[i].addr && !g.gate_ok); }
static void recount_writes(void) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < g.n; i++)
        if (g.rows[i].apply == AP_WRITE && !g.rows[i].lock_note && (atomic_load_explicit(&g.val[i], memory_order_relaxed) ||
                                            atomic_load_explicit(&g.off_due[i], memory_order_relaxed))) w++;
    atomic_store_explicit(&g.writes_on, g.gate_ok ? w : 0, memory_order_release);
}

// ---- the settings list
static int32_t l_get(void *ctx, uint32_t id, int32_t *v) {
    (void)ctx;
    if (id >= g.n || !v) return SETDESC_E_INVALID;
    *v = g.items[id].type == SETDESC_ACTION ? 0 : atomic_load_explicit(&g.val[id], memory_order_relaxed);
    return SETDESC_OK;
}
static int32_t l_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    (void)ctx;
    if (id >= g.n) return SETDESC_E_INVALID;
    const SetdescItem *it = &g.items[id];
    if (effective_locked(id) && (origin == SETDESC_ORIGIN_MENU || it->type == SETDESC_ACTION)) return SETDESC_E_LOCKED;
    if (it->type == SETDESC_ACTION) {
        if (v != 1) return SETDESC_E_RANGE;
        if (g.port.apply) g.port.apply(g.port.ctx, id, 1);
        return SETDESC_OK;
    }
    if (it->type == SETDESC_ENUM) {
        uint32_t k = 0;
        while (k < it->choice_count && it->choices[k].value != v) k++;
        if (k == it->choice_count) return SETDESC_E_RANGE;
    } else if (v < it->min || v > it->max) return SETDESC_E_RANGE;
    int32_t was = atomic_exchange_explicit(&g.val[id], v, memory_order_relaxed);
    if (g.rows[id].apply == AP_WRITE) {   // on -> off with an off value: written once by a later tick; on again: not
        if (g.rows[id].has_off && was && !v) atomic_store_explicit(&g.off_due[id], 1u, memory_order_relaxed);
        else if (v) atomic_store_explicit(&g.off_due[id], 0u, memory_order_relaxed);
        recount_writes();
    }
    if (g.rows[id].apply == AP_CALL && g.port.apply) g.port.apply(g.port.ctx, id, v);
    if (g.rows[id].apply == AP_PRESET && origin != SETDESC_ORIGIN_INI && origin != SETDESC_ORIGIN_DEFAULT)
        for (uint32_t k = 0; k < g.rows[id].pt_n; k++) {
            const PTarget *t = &g.pt[g.rows[id].pt_first + k];
            if (t->choice == v) (void)l_set(ctx, t->row, t->val, origin);   // (a locked target stays as it is)
        }
    return SETDESC_OK;
}
static int32_t l_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    (void)ctx;
    if (id >= g.n) return SETDESC_E_INVALID;
    const SetdescItem *it = &g.items[id];
    int32_t v = atomic_load_explicit(&g.val[id], memory_order_relaxed);
    char t[32]; const char *s = t;
    if (it->type == SETDESC_ACTION) s = "";
    else if (it->type == SETDESC_ENUM) {
        s = "";
        for (uint32_t k = 0; k < it->choice_count; k++) if (it->choices[k].value == v) s = it->choices[k].text;
    } else snprintf(t, sizeof t, "%d", (int)v);
    int32_t len = (int32_t)strlen(s);
    if (buf && n) snprintf(buf, n, "%s", s);
    return len;
}
static int32_t l_set_text(void *ctx, uint32_t id, const char *text, uint32_t origin) {
    if (id >= g.n || !text) return SETDESC_E_INVALID;
    const SetdescItem *it = &g.items[id];
    int64_t v;
    if (it->type == SETDESC_BOOL) {
        if (!strcmp(text, "on") || !strcmp(text, "true") || !strcmp(text, "yes")) v = 1;
        else if (!strcmp(text, "off") || !strcmp(text, "false") || !strcmp(text, "no")) v = 0;
        else if (!parse_i64(text, &v)) return SETDESC_E_RANGE;
    } else if (it->type == SETDESC_ENUM) {
        uint32_t k = 0;
        while (k < it->choice_count && strcmp(it->choices[k].text, text)) k++;
        if (k < it->choice_count) v = it->choices[k].value;
        else if (!parse_i64(text, &v)) return SETDESC_E_RANGE;
    } else if (it->type == SETDESC_ACTION) v = 1;
    else if (!parse_i64(text, &v)) return SETDESC_E_RANGE;
    if (v < INT32_MIN || v > INT32_MAX) return SETDESC_E_RANGE;
    return l_set(ctx, id, (int32_t)v, origin);
}
static int32_t l_state(void *ctx, uint32_t id, SetdescState *out) {
    (void)ctx;
    if (id >= g.n || !out || out->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    uint32_t sz = out->size;
    memset(out, 0, sz < sizeof *out ? sz : sizeof *out);
    out->size = sz;
    out->available = 1;
    out->locked = (uint32_t)effective_locked(id);
    return SETDESC_OK;
}
static int32_t l_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)ctx; (void)id; (void)out; (void)cap;
    if (n) *n = 0;
    return SETDESC_E_INVALID;   // no DYNENUM rows
}
static uint32_t l_generation(void *ctx) { (void)ctx; return atomic_load_explicit(&g.gen, memory_order_relaxed); }

// ---- the table
#define BAD(col, ...) do { char m_[256]; snprintf(m_, sizeof m_, __VA_ARGS__); \
    LOG("[cheats] %s:%u: column %u (%s): %s\n", name, line, (unsigned)(col), cols[(col) - 1], m_); goto fail_parse; } while (0)

static int parse_value(const char *v, uint32_t wtype, const char **name, int64_t *i, double *f) {   // <N|=NAME>
    if (*v == '=') { if (!ident(v + 1, 63)) return 0; *name = v + 1; return 1; }
    if (wtype == WT_F32) { char *e; errno = 0; *f = strtod(v, &e); return *v && !*e && !errno; }
    return parse_i64(v, i);
}
static int parse_target(char *spec, WTarget *r) {   // <base>+<off>:<type>:<value>[:<off value>[:expect]]
    char *plus = strchr(spec, '+'), *c1 = plus ? strchr(plus, ':') : NULL, *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
    if (!plus || !c1 || !c2) return 0;
    char *c3 = strchr(c2 + 1, ':');
    *plus = 0; *c1 = 0; *c2 = 0;
    if (c3) {
        *c3 = 0;
        char *c4 = strchr(c3 + 1, ':');
        if (c4) {
            *c4 = 0;
            if (strcmp(c4 + 1, "expect")) return 0;
            r->expect = 1;
        }
        if (!c3[1]) return 0;
        r->has_off = 1;
    }
    if (!strcmp(spec, "module.main")) r->anchor = NULL;
    else if (!strncmp(spec, "anchor.", 7) && ident(spec + 7, 63)) r->anchor = spec + 7;
    else return 0;
    int64_t off;
    if (!parse_i64(plus + 1, &off) || off < 0) return 0;
    r->off = (uint64_t)off;
    const char *t = c1 + 1;
    r->wtype = !strcmp(t, "u8") ? WT_U8 : !strcmp(t, "u16") ? WT_U16 : !strcmp(t, "u32") ? WT_U32 : !strcmp(t, "u64") ? WT_U64
             : !strcmp(t, "f32") ? WT_F32 : 0;
    if (!r->wtype) return 0;
    if (!parse_value(c2 + 1, r->wtype, &r->vname, &r->vint, &r->vf)) return 0;
    if (c3 && !parse_value(c3 + 1, r->wtype, &r->offname, &r->offint, &r->offf)) return 0;
    return !r->expect || !r->offname;   // (expect compares with a literal off value)
}
static int parse_write(char *spec, Row *r) {   // <target>[;<target>...] (after "write:"); every target or none has an off value
    r->nt = 0;
    for (char *s = spec; s; ) {
        char *semi = strchr(s, ';');
        if (semi) *semi = 0;
        if (r->nt == NXRT_CHEATS_MAX_TARGETS || !parse_target(s, &r->t[r->nt])) return 0;
        r->nt++;
        s = semi ? semi + 1 : NULL;
    }
    r->has_off = r->t[0].has_off;
    for (uint32_t k = 1; k < r->nt; k++) if (r->t[k].has_off != r->has_off) return 0;
    r->checked = 1;
    for (uint32_t k = 0; k < r->nt; k++) if (r->t[k].expect) r->checked = 0;
    return 1;
}

static int build_matches(const uint8_t *id, uint32_t len) {
    if (!g.port.build_id || g.port.build_id_len < 8 || len < 8) return 0;
    uint32_t n = len < g.port.build_id_len ? len : g.port.build_id_len;
    return memcmp(id, g.port.build_id, n) == 0;
}

void nxrt_cheats_unload(void) {
    free(g.text); free(g.names); free(g.raw);
    memset(&g.port, 0, sizeof g.port);
    g.text = g.names = g.raw = NULL; g.len = 0; g.n = g.nchoices = g.gate_ok = 0; g.note[0] = 0;
    for (uint32_t i = 0; i < NXRT_CHEATS_MAX_ROWS; i++) g.rows[i].lock_note = NULL, g.rows[i].checked = 0;
    for (uint32_t i = 0; i < NXRT_CHEATS_MAX_ROWS; i++) atomic_store(&g.off_due[i], 0);
    atomic_store(&g.writes_on, 0);
    atomic_fetch_add(&g.gen, 1);
}

// the build lines of the loaded table (kept for a later parse of the same text with a new port)
static uint8_t g_builds[NXRT_CHEATS_MAX_BUILDS][32];
static uint32_t g_blen[NXRT_CHEATS_MAX_BUILDS], g_nb;

// the build-ID gate over g.port and the note; a locked address row shows the note in the menu's description panel
// (player_help: the menu has no page footer)
static void gate_eval(const char *name) {
    g.gate_ok = 0; g.note[0] = 0;
    for (uint32_t b = 0; b < g_nb && !g.gate_ok; b++) g.gate_ok = (uint32_t)build_matches(g_builds[b], g_blen[b]);
    uint32_t naddr = 0;
    for (uint32_t i = 0; i < g.n; i++) naddr += g.rows[i].addr;
    if (naddr && !g.gate_ok) {
        char id[17] = "unknown";
        if (g_nb) for (uint32_t k = 0; k < 8; k++) snprintf(id + 2 * k, 3, "%02x", g_builds[0][k]);
        snprintf(g.note, sizeof g.note, "Cheats need game build %s", id);
        if (!g.port.build_id || !g.port.build_id_len)
            LOG("[cheats] %s: %u address rows off until the running build is known\n", name, naddr);
        else
            LOG("[cheats] %s: %u address rows off: the running build is not one the table was made for (%u build lines)\n", name, naddr, g_nb);
    }
    for (uint32_t i = 0; i < g.n; i++)
        g.items[i].player_help = g.rows[i].lock_note ? g.rows[i].lock_note : g.rows[i].addr && !g.gate_ok ? g.note : NULL;
    recount_writes();
    atomic_fetch_add(&g.gen, 1);
    LOG("[cheats] %s: %u rows in [%s], %u address rows %s\n", name, g.n, g.section, naddr, naddr ? (g.gate_ok ? "on (build matches)" : "locked") : "");
}

// preset:<choice>=<row>:<value>+<row>:<value>|<choice>=... : each choice sets the named rows (toggle / enum / range rows,
// not presets or actions; the value checked as a set would). A choice not listed sets nothing.
static const char *preset_resolve(uint32_t i) {
    Row *r = &g.rows[i];
    const SetdescItem *it = &g.items[i];
    r->pt_first = g.npt, r->pt_n = 0;
    for (char *c = r->pt_spec; c && *c; ) {
        char *bar = strchr(c, '|'); if (bar) *bar = 0;
        char *eq = strchr(c, '=');
        int64_t cv;
        if (!eq) return "preset:<choice>=<row>:<value>+...|<choice>=...";
        *eq = 0;
        if (!parse_i64(c, &cv)) return "preset: a choice is not a number";
        uint32_t k = 0; while (k < it->choice_count && it->choices[k].value != (int32_t)cv) k++;
        if (k == it->choice_count) return "preset: a choice that is not one of the row's choices";
        for (char *t = eq + 1; t; ) {
            char *plus = strchr(t, '+'); if (plus) *plus = 0;
            char *co = strchr(t, ':');
            int64_t tv;
            if (!co) return "preset: a target is <row>:<value>";
            *co = 0;
            if (!parse_i64(co + 1, &tv) || tv < INT32_MIN || tv > INT32_MAX) return "preset: a target value is not a number";
            uint32_t j = 0; while (j < g.n && strcmp(g.items[j].key, t)) j++;
            if (j == g.n) return "preset: a target row is not in the table";
            const SetdescItem *ti = &g.items[j];
            if (j == i || g.rows[j].apply == AP_PRESET || ti->type == SETDESC_ACTION) return "preset: a target is a toggle, enum or range row (not a preset)";
            if (ti->type == SETDESC_ENUM) {
                uint32_t q = 0; while (q < ti->choice_count && ti->choices[q].value != (int32_t)tv) q++;
                if (q == ti->choice_count) return "preset: a target value is not one of that row's choices";
            } else if (tv < ti->min || tv > ti->max) return "preset: a target value is out of that row's range";
            if (g.npt == CH_MAX_PRESET) return "preset: more than 128 targets in the table";
            g.pt[g.npt++] = (PTarget){.choice = (int32_t)cv, .val = (int32_t)tv, .row = j};
            r->pt_n++;
            t = plus ? plus + 1 : NULL;
        }
        c = bar ? bar + 1 : NULL;
    }
    return r->pt_n ? NULL : "preset: no targets";
}

int32_t nxrt_cheats_parse(const char *text, size_t len, const NxrtCheatPort *port, const char *name) {
    if (!port || port->size < offsetof(NxrtCheatPort, in_play) + sizeof port->in_play || !text) return NXRT_CHEATS_E_ARG;
    if (!name) name = "cheats.tsv";
    if (len > NXRT_CHEATS_MAX_BYTES) { LOG("[cheats] %s: %zu bytes, the limit is %u: no cheats\n", name, len, NXRT_CHEATS_MAX_BYTES); return NXRT_CHEATS_E_SIZE; }
    if (g.n && g.raw && g.len == len && !memcmp(g.raw, text, len) && (!port->anchor || g.port.anchor) &&
        (!port->value || g.port.value) && (!port->apply || g.port.apply)) {
        // the same table again (the entry: at settings init, before the main is loaded, then at kernel ready): the rows,
        // the list pointer and the stored values stay; the new port (build ID, main base, ctx, callbacks) is taken and the
        // gate is evaluated again. (A callback the first parse lacked could have refused a row: parse in full then.)
        memcpy(&g.port, port, sizeof g.port);
        gate_eval(name);
        return NXRT_CHEATS_OK;
    }
    nxrt_cheats_unload();
    memcpy(&g.port, port, sizeof g.port);
    g.text = malloc(len + 1); g.names = malloc((size_t)NXRT_CHEATS_MAX_ROWS * CH_MAX_CHOICES * (SETDESC_CHOICE_LABEL_MAX + 1));
    if (!g.text || !g.names) { nxrt_cheats_unload(); return NXRT_CHEATS_E_IO; }
    memcpy(g.text, text, len); g.text[len] = 0;
    char *np = g.names;
    uint8_t (*builds)[32] = g_builds; uint32_t *blen = g_blen, nb = 0;
    g_nb = 0;
    snprintf(g.section, sizeof g.section, "cheats");
    uint32_t nsection = 0;
    int32_t rc = NXRT_CHEATS_E_PARSE;
    unsigned line = 0;
    char *p = g.text;
    while (p && *p) {
        char *eol = strchr(p, '\n'), *next = eol ? eol + 1 : NULL;
        if (eol) *eol = 0;
        line++;
        size_t l = strlen(p);
        if (l && p[l - 1] == '\r') p[--l] = 0;
        if (!strncmp(p, "#build_id\t", 10)) {
            if (nb == NXRT_CHEATS_MAX_BUILDS) { LOG("[cheats] %s:%u: more than %u build lines\n", name, line, NXRT_CHEATS_MAX_BUILDS); rc = NXRT_CHEATS_E_FULL; goto fail; }
            const char *h = p + 10; uint32_t k = 0;
            while (hexval(h[0]) >= 0 && hexval(h[1]) >= 0 && k < 32) { builds[nb][k++] = (uint8_t)(hexval(h[0]) << 4 | hexval(h[1])); h += 2; }
            if (k < 8 || (*h && *h != '\t' && *h != ' ')) { LOG("[cheats] %s:%u: a build line needs at least 16 hex digits\n", name, line); goto fail; }
            blen[nb++] = k;
        } else if (!strncmp(p, "#section", 8) && (p[8] == ' ' || p[8] == '\t')) {   // the list's ini section
            const char *sname = p + 9;
            while (*sname == ' ' || *sname == '\t') sname++;
            if (nsection++ || g.n) { LOG("[cheats] %s:%u: one #section line, before the first row\n", name, line); goto fail; }
            if (!ident(sname, sizeof g.section - 1)) {
                LOG("[cheats] %s:%u: #section <name>: [a-z0-9_], 1-%u characters\n", name, line, (unsigned)sizeof g.section - 1);
                goto fail;
            }
            snprintf(g.section, sizeof g.section, "%s", sname);
        } else if (l && p[0] != '#') {
            char *cols[10]; unsigned nc = 0;
            for (char *f = p; nc < 10; ) { cols[nc++] = f; char *t = strchr(f, '\t'); if (!t) break; *t = 0; f = t + 1; }
            if (nc < 9 || (nc == 10 && strchr(cols[9], '\t'))) { LOG("[cheats] %s:%u: %u columns, a row has 9 or 10\n", name, line, nc); goto fail; }
            if (g.n == NXRT_CHEATS_MAX_ROWS) { LOG("[cheats] %s:%u: more than %u rows\n", name, line, NXRT_CHEATS_MAX_ROWS); rc = NXRT_CHEATS_E_FULL; goto fail; }
            uint32_t i = g.n; Row *r = &g.rows[i]; SetdescItem *it = &g.items[i];
            memset(r, 0, sizeof *r); memset(it, 0, sizeof *it);
            if (!ident(cols[0], NXRT_CHEATS_ID_MAX)) BAD(1, "id: [a-z0-9_], 1-%u characters", NXRT_CHEATS_ID_MAX);
            for (uint32_t j = 0; j < i; j++) if (!strcmp(g.items[j].key, cols[0])) BAD(1, "id used twice");
            if (!ident(cols[1], 31)) BAD(2, "page: [a-z0-9_]");
            const char *ty = cols[2];
            it->type = !strcmp(ty, "toggle") ? SETDESC_BOOL : !strcmp(ty, "enum") ? SETDESC_ENUM : !strcmp(ty, "range") ? SETDESC_INT
                     : !strcmp(ty, "action") ? SETDESC_ACTION : 0;
            if (!it->type) BAD(3, "type: toggle, enum, range or action");
            if (!printable(cols[3], SETDESC_LABEL_MAX, 1)) BAD(4, "label: printable ASCII, 1-%u characters", SETDESC_LABEL_MAX);
            // choices
            const char *ch = cols[4];
            if (it->type == SETDESC_BOOL) { it->min = 0; it->max = 1; if (strcmp(ch, "-")) BAD(5, "a toggle has no choices (-)"); }
            else if (it->type == SETDESC_ACTION) { if (strcmp(ch, "-")) BAD(5, "an action has no choices (-)"); }
            else if (it->type == SETDESC_INT) {
                const char *dd = strstr(ch, ".."); int64_t lo, hi;
                if (!dd) BAD(5, "range: min..max");
                char a[24], b[24]; size_t la = (size_t)(dd - ch);
                if (la == 0 || la >= sizeof a || strlen(dd + 2) >= sizeof b) BAD(5, "range: min..max");
                memcpy(a, ch, la); a[la] = 0; snprintf(b, sizeof b, "%s", dd + 2);
                if (!parse_i64(a, &lo) || !parse_i64(b, &hi) || lo > hi || lo < INT32_MIN || hi > INT32_MAX) BAD(5, "range: min..max, integers, min <= max");
                it->min = (int32_t)lo; it->max = (int32_t)hi; it->step = 1;
            } else {
                r->first_choice = g.nchoices;
                char *s = cols[4];
                while (s) {
                    char *comma = strchr(s, ','); if (comma) *comma = 0;
                    char *eq = strchr(s, '='); int64_t v;
                    if (!eq) BAD(5, "enum: value=Label,value=Label");
                    *eq = 0;
                    if (!parse_i64(s, &v) || v < INT32_MIN || v > INT32_MAX) BAD(5, "enum: a value is not a number");
                    if (!printable(eq + 1, SETDESC_CHOICE_LABEL_MAX, 0)) BAD(5, "enum: a label is 1-%u printable characters", SETDESC_CHOICE_LABEL_MAX);
                    if (it->choice_count == CH_MAX_CHOICES) BAD(5, "enum: more than %u choices", CH_MAX_CHOICES);
                    for (uint32_t k = 0; k < it->choice_count; k++) if (g.choices[r->first_choice + k].value == (int32_t)v) BAD(5, "enum: a value used twice");
                    SetdescChoice *c = &g.choices[g.nchoices++];
                    c->value = (int32_t)v; c->label = eq + 1;
                    // text form: the label, lower case, anything else '_' ("One-hit KO" -> "one_hit_ko")
                    c->text = np;
                    for (const char *q = eq + 1; *q; q++) *np++ = isalnum((unsigned char)*q) ? (char)tolower((unsigned char)*q) : '_';
                    *np++ = 0;
                    it->choice_count++;
                    s = comma ? comma + 1 : NULL;
                }
                it->choices = &g.choices[r->first_choice];
                if (it->choice_count < 2) BAD(5, "enum: at least two choices");
                it->min = INT32_MIN; it->max = INT32_MAX;
            }
            // default
            int64_t d = 0;
            if (it->type == SETDESC_ACTION) { if (strcmp(cols[5], "-")) BAD(6, "an action has no default (-)"); }
            else {
                if (!parse_i64(cols[5], &d) || d < it->min || d > it->max) BAD(6, "default out of range");
                if (it->type == SETDESC_ENUM) {
                    uint32_t k = 0; while (k < it->choice_count && it->choices[k].value != (int32_t)d) k++;
                    if (k == it->choice_count) BAD(6, "default is not one of the choices");
                }
            }
            it->def = (int32_t)d;
            // persist
            if (!strcmp(cols[6], "yes")) { if (it->type == SETDESC_ACTION) BAD(7, "an action does not persist (no)"); }
            else if (!strcmp(cols[6], "no")) it->flags |= SETDESC_F_NO_PERSIST;
            else BAD(7, "persist: yes or no");
            // apply
            if (!strcmp(cols[7], "hook")) { r->apply = AP_HOOK; if (it->type == SETDESC_ACTION) BAD(8, "an action needs call"); }
            else if (!strcmp(cols[7], "call")) r->apply = AP_CALL;
            else if (!strncmp(cols[7], "preset:", 7)) {   // resolved after the last row (targets may come later)
                if (it->type != SETDESC_ENUM) BAD(8, "preset rows are enums");
                r->apply = AP_PRESET; r->pt_spec = cols[7] + 7;
            }
            else if (!strncmp(cols[7], "write:", 6)) {
                if (it->type != SETDESC_BOOL) BAD(8, "write rows are toggles");
                char spec[256]; snprintf(spec, sizeof spec, "%s", cols[7] + 6);
                // parse in place in the table copy (names point into it)
                if (!parse_write(cols[7] + 6, r)) BAD(8, "write:<module.main|anchor.NAME>+OFF:<u8|u16|u32|u64|f32>:<N|=NAME>[:<N|=NAME>[:expect]], up to %u targets split by ; (%.100s)", NXRT_CHEATS_MAX_TARGETS, spec);
                for (uint32_t k = 0; k < r->nt; k++) {
                    const WTarget *t = &r->t[k];
                    if (t->vname && !g.port.value) BAD(8, "=%s needs the port's value callback", t->vname);
                    if (t->offname && !g.port.value) BAD(8, "=%s needs the port's value callback", t->offname);
                    if (t->anchor && !g.port.anchor) BAD(8, "anchor.%s needs the port's anchor callback", t->anchor);
                }
                r->apply = AP_WRITE; r->addr = 1;
            } else BAD(8, "apply: hook, call, write:... or preset:...");
            if (r->apply == AP_CALL && !g.port.apply) BAD(8, "call needs the port's apply callback");
            it->help = strcmp(cols[8], "-") ? cols[8] : "";
            if (nc == 10) {
                if (!strcmp(cols[9], "addr")) { if (r->apply == AP_CALL) BAD(10, "addr is for hook rows"); r->addr = 1; }
                else if (strcmp(cols[9], "-") && cols[9][0]) BAD(10, "addr or -");
            }
            it->size = sizeof *it; it->id = i; it->audience = SETDESC_AUD_PLAYER; it->order = i;
            it->key = cols[0]; it->env = NULL; it->label = cols[3]; it->page = cols[1];
            atomic_store_explicit(&g.val[i], it->def, memory_order_relaxed);
            g.n++;
        }
        p = next;
    }
    if (g.n == 0) { LOG("[cheats] %s: no rows: no cheats\n", name); nxrt_cheats_unload(); return NXRT_CHEATS_NONE; }
    g.npt = 0;
    for (uint32_t i = 0; i < g.n; i++) {
        if (g.rows[i].apply != AP_PRESET) continue;
        const char *why = preset_resolve(i);
        if (why) { LOG("[cheats] %s: row %s column 8: %s\n", name, g.items[i].key, why); rc = NXRT_CHEATS_E_PARSE; goto fail; }
    }
    g_nb = nb;
    g.raw = malloc(len + 1);
    if (!g.raw) { nxrt_cheats_unload(); return NXRT_CHEATS_E_IO; }
    memcpy(g.raw, text, len); g.len = len;
    g.list = (SetdescList){ .size = sizeof g.list, .version = NXGLUE_ABI, .owner = "port", .section = g.section,
                            .items = g.items, .count = g.n, .item_stride = sizeof(SetdescItem), .ctx = &g,
                            .get = l_get, .set = l_set, .get_text = l_get_text, .set_text = l_set_text, .state = l_state,
                            .choices = l_choices, .generation = l_generation };
    gate_eval(name);
    return NXRT_CHEATS_OK;
fail_parse:
fail:
    nxrt_cheats_unload();
    return rc;
}

int32_t nxrt_cheats_load(const char *path, const NxrtCheatPort *port) {
    if (!port || port->size < offsetof(NxrtCheatPort, in_play) + sizeof port->in_play) return NXRT_CHEATS_E_ARG;
    if (!path || !*path || !strcmp(path, "none")) return NXRT_CHEATS_NONE;
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (errno == ENOENT) return NXRT_CHEATS_NONE;
        LOG("[cheats] %s: %s: no cheats\n", path, strerror(errno));
        return NXRT_CHEATS_E_IO;
    }
    char *buf = malloc(NXRT_CHEATS_MAX_BYTES + 1);
    size_t n = buf ? fread(buf, 1, NXRT_CHEATS_MAX_BYTES + 1, f) : 0;
    int err = !buf || ferror(f);
    fclose(f);
    int32_t rc = err ? NXRT_CHEATS_E_IO : nxrt_cheats_parse(buf, n, port, path);
    if (err) LOG("[cheats] %s: read error: no cheats\n", path);
    free(buf);
    return rc;
}

const struct SetdescList *nxrt_cheats_list(void) { return g.n ? &g.list : NULL; }
uint32_t nxrt_cheats_count(void) { return g.n; }
const char *nxrt_cheats_note(void) { return g.note; }
int32_t nxrt_cheat_handle(const char *id) {
    if (!id) return -1;
    for (uint32_t i = 0; i < g.n; i++) if (!strcmp(g.items[i].key, id)) return (int32_t)i;
    return -1;
}
void nxrt_cheat_lock(int32_t h, const char *note) {
    if (h < 0 || (uint32_t)h >= g.n) return;
    g.rows[h].lock_note = note && *note ? note : "Not available in this game build";
    g.items[h].player_help = g.rows[h].lock_note;
    recount_writes();
    atomic_fetch_add(&g.gen, 1);
    LOG("[cheats] row %s locked: %s\n", g.items[h].key, g.rows[h].lock_note);
}
int32_t nxrt_cheat_get(int32_t h) {
    if (h < 0 || (uint32_t)h >= g.n || effective_locked((uint32_t)h)) return 0;
    return atomic_load_explicit(&g.val[h], memory_order_relaxed);
}

// the target reads as its literal off value (f32: within 1e-5 relative: the table's decimal form of the game's float)
static int target_holds_off(const WTarget *t, const void *src) {
    switch (t->wtype) {
    case WT_U8:  { uint8_t x; memcpy(&x, src, 1); return x == (uint8_t)t->offint; }
    case WT_U16: { uint16_t x; memcpy(&x, src, 2); return x == (uint16_t)t->offint; }
    case WT_U32: { uint32_t x; memcpy(&x, src, 4); return x == (uint32_t)t->offint; }
    case WT_U64: { uint64_t x; memcpy(&x, src, 8); return x == (uint64_t)t->offint; }
    case WT_F32: { float x; memcpy(&x, src, 4); double d = (double)x - t->offf, m = t->offf < 0 ? -t->offf : t->offf;
                   return (d < 0 ? -d : d) <= 1e-5 * (m > 1 ? m : 1); }
    }
    return 0;
}

void nxrt_cheats_tick(void) {
    if (!atomic_load_explicit(&g.writes_on, memory_order_acquire)) return;
    if (g.port.in_play && g.port.in_play(g.port.ctx) != 1) return;
    uint32_t offs = 0;
    for (uint32_t i = 0; i < g.n; i++) {
        const Row *r = &g.rows[i];
        if (r->apply != AP_WRITE || r->lock_note) continue;
        int on = atomic_load_explicit(&g.val[i], memory_order_relaxed) != 0;
        if (!on && !atomic_load_explicit(&g.off_due[i], memory_order_relaxed)) continue;
        uint64_t base[NXRT_CHEATS_MAX_TARGETS];
        uint32_t k = 0;
        for (; k < r->nt; k++) {
            const WTarget *t = &r->t[k];
            base[k] = t->anchor ? g.port.anchor(g.port.ctx, t->anchor) : g.port.main_base;
            if (!base[k] || base[k] + t->off < base[k]) break;   // (an off value stays due until its anchor is there)
        }
        if (k < r->nt) continue;
        if (!r->checked) {   // `expect`: the targets must still hold the game's (off) value before the first write
            for (k = 0; k < r->nt && (!r->t[k].expect || target_holds_off(&r->t[k], nxrt_g2h(base[k] + r->t[k].off))); k++) {}
            if (k < r->nt) {
                LOG("[cheats] row %s: target %u does not hold its expected value (another game build?)\n", g.items[i].key, k);
                nxrt_cheat_lock((int32_t)i, "Not available: this game build's data differs");
                continue;
            }
            g.rows[i].checked = 1;
        }
        for (k = 0; k < r->nt; k++) {
            const WTarget *t = &r->t[k];
            void *dst = nxrt_g2h(base[k] + t->off);
            const char *vn = on ? t->vname : t->offname;
            int64_t v = vn ? g.port.value(g.port.ctx, vn) : on ? t->vint : t->offint;
            switch (t->wtype) {
            case WT_U8:  { uint8_t x = (uint8_t)v; memcpy(dst, &x, 1); break; }
            case WT_U16: { uint16_t x = (uint16_t)v; memcpy(dst, &x, 2); break; }
            case WT_U32: { uint32_t x = (uint32_t)v; memcpy(dst, &x, 4); break; }
            case WT_U64: { uint64_t x = (uint64_t)v; memcpy(dst, &x, 8); break; }
            case WT_F32: { float x = vn ? (float)v : (float)(on ? t->vf : t->offf); memcpy(dst, &x, 4); break; }
            }
        }
        if (!on) {   // written once (unless the row went on again meanwhile: then the on value wins next tick)
            uint32_t one = 1;
            if (atomic_compare_exchange_strong_explicit(&g.off_due[i], &one, 0u, memory_order_relaxed, memory_order_relaxed)) offs++;
        }
    }
    if (offs) recount_writes();
}
