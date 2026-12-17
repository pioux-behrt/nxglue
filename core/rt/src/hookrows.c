// Hook rows as data (nxglue_hookrows.h, CONTRACTS 16). SPDX-License-Identifier: MIT
#include "kernel/internal.h"
#include "nxglue_hookrows.h"
#include "nxglue_cheats.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    char *text;
    uint32_t n;
    NxrtHookRow rows[NXRT_HOOKROWS_MAX_ROWS];
    _Atomic int32_t handle[NXRT_HOOKROWS_MAX_ROWS];   // -2: not looked up yet
} g;

void nxrt_hookrows_unload(void) { free(g.text); memset(&g, 0, sizeof g); }
const NxrtHookRow *nxrt_hookrows(uint32_t *count) { if (count) *count = g.n; return g.n ? g.rows : NULL; }

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int u64of(const char *s, uint64_t *out) {
    if (!s || !*s || *s == '-') return 0;
    errno = 0; char *e; unsigned long long v = strtoull(s, &e, 0);
    if (errno || *e) return 0;
    *out = v; return 1;
}
static int ident(const char *s) {
    size_t n = strlen(s);
    if (!n || n > NXRT_CHEATS_ID_MAX) return 0;
    for (; *s; s++) if (!(islower((unsigned char)*s) || isdigit((unsigned char)*s) || *s == '_')) return 0;
    return 1;
}
static uint32_t typeof_(const char *t, size_t n) {
    return n == 2 && !strncmp(t, "u8", 2) ? NXRT_HOOKROW_T_U8 : n == 3 && !strncmp(t, "u16", 3) ? NXRT_HOOKROW_T_U16
         : n == 3 && !strncmp(t, "u32", 3) ? NXRT_HOOKROW_T_U32 : n == 3 && !strncmp(t, "u64", 3) ? NXRT_HOOKROW_T_U64
         : n == 3 && !strncmp(t, "f32", 3) ? NXRT_HOOKROW_T_F32 : 0;
}
static int typed_at(const char *s, uint32_t *type, uint64_t *off, const char **rest) {   // <type>@<off>[...]
    const char *at = strchr(s, '@');
    if (!at || !(*type = typeof_(s, (size_t)(at - s)))) return 0;
    char buf[32]; size_t k = 0;
    for (at++; *at && *at != '&' && k < sizeof buf - 1; ) buf[k++] = *at++;
    buf[k] = 0;
    if (rest) *rest = at;
    return u64of(buf, off);
}

// write_while keys (space-separated, parsed in place)
static const char *parse_ww(char *arg, NxrtHookRow *r) {
    int have_when = 0, have_field = 0, have_set = 0, have_array = 0, have_stride = 0;
    char *set_text = NULL;
    for (char *sp = NULL, *k = strtok_r(arg, " ", &sp); k; k = strtok_r(NULL, " ", &sp)) {
        char *eq = strchr(k, '=');
        if (!eq) return "a key=value pair";
        *eq = 0; char *v = eq + 1;
        if (!strcmp(k, "when")) {
            have_when = 1;
            if (!strcmp(v, "drs_off")) r->when = NXRT_HOOKROW_WHEN_DRS_OFF;
            else if (ident(v)) r->when = NXRT_HOOKROW_WHEN_VALUE, r->value_id = v;
            else return "when=drs_off or a values row id";
        } else if (!strcmp(k, "from")) {
            if (v[0] != 'x' || v[1] < '0' || v[1] > '7' || v[2]) return "from=x0..x7";
            r->from = (uint32_t)(v[1] - '0');
        } else if (!strcmp(k, "chain")) {
            for (char *s = v; s; ) {
                char *c = strchr(s, ','); if (c) *c = 0;
                if (r->nchain == 4 || !u64of(s, &r->chain[r->nchain])) return "chain=<off>[,<off>..], at most 4";
                r->nchain++;
                s = c ? c + 1 : NULL;
            }
        } else if (!strcmp(k, "test")) {
            const char *rest;
            if (!typed_at(v, &r->test_type, &r->test_off, &rest) || *rest != '&' || !u64of(rest + 1, &r->test_mask) || !r->test_mask)
                return "test=<type>@<off>&<mask>";
            if (r->test_type == NXRT_HOOKROW_T_F32) return "test: an integer type";
        } else if (!strcmp(k, "count")) {
            if (!typed_at(v, &r->count_type, &r->count_off, NULL) || r->count_type == NXRT_HOOKROW_T_F32) return "count=<int type>@<off>";
        } else if (!strcmp(k, "array")) {
            if (v[0] != '@' || !u64of(v + 1, &r->array_off)) return "array=@<off>";
            have_array = 1;
        } else if (!strcmp(k, "stride")) {
            if (!u64of(v, &r->stride) || !r->stride) return "stride=<bytes>";
            have_stride = 1;
        } else if (!strcmp(k, "max")) {
            uint64_t m;
            if (!u64of(v, &m) || !m || m > 256) return "max=1..256";
            r->max = (uint32_t)m;
        } else if (!strcmp(k, "field")) {
            if (!typed_at(v, &r->field_type, &r->field_off, NULL)) return "field=<type>@<off>";
            have_field = 1;
        } else if (!strcmp(k, "set")) set_text = v, have_set = 1;
        else if (!strcmp(k, "range")) {
            char *dd = strstr(v, "..");
            if (!dd) return "range=<lo>..<hi>";
            *dd = 0; char *e1, *e2;
            r->lo = strtod(v, &e1); r->hi = strtod(dd + 2, &e2);
            if (!*v || *e1 || !dd[2] || *e2 || !(r->lo < r->hi)) return "range=<lo>..<hi>, lo < hi";
            r->has_range = 1;
        } else return "an unknown key (when from chain test count array stride max field set range)";
    }
    if (!have_when || !have_field || !have_set) return "when=, field= and set= are needed";
    if (r->count_type && (!have_array || !have_stride || !r->max)) return "count= needs array=, stride= and max=";
    if (!r->count_type && (have_array || have_stride || r->max)) return "array= / stride= / max= need count=";
    char *e;
    if (r->field_type == NXRT_HOOKROW_T_F32) { errno = 0; r->set_f = strtod(set_text, &e); if (!*set_text || *e || errno) return "set=<number>"; }
    else { uint64_t u; if (!u64of(set_text, &u)) return "set=<integer>"; r->set_i = (int64_t)u; }
    return NULL;
}

// scale_arg: "<values row id> arg=<x0..x7|w0..w7> [min=<int>] [max=<int>]" (parsed in place)
static const char *parse_sa(char *arg, NxrtHookRow *r) {
    char *sp = NULL, *id = strtok_r(arg, " ", &sp);
    if (!id || !ident(id)) return "<values row id> arg=<x0..x7|w0..w7> [min=<n>] [max=<n>]";
    r->value_id = id;
    int have_arg = 0;
    for (char *k = strtok_r(NULL, " ", &sp); k; k = strtok_r(NULL, " ", &sp)) {
        char *eq = strchr(k, '=');
        if (!eq) return "a key=value pair";
        *eq = 0; char *v = eq + 1;
        if (!strcmp(k, "arg")) {
            if ((v[0] != 'x' && v[0] != 'w') || v[1] < '0' || v[1] > '7' || v[2]) return "arg=x0..x7 or w0..w7";
            r->arg_w = v[0] == 'w', r->arg_reg = (uint32_t)(v[1] - '0'), have_arg = 1;
        } else if (!strcmp(k, "min") || !strcmp(k, "max")) {
            errno = 0; char *e; long long n = strtoll(v, &e, 0);
            if (!*v || *e || errno) return "min= / max= <integer>";
            if (k[1] == 'i') r->arg_min = n, r->has_min = 1; else r->arg_max = n, r->has_max = 1;
        } else return "an unknown key (arg min max)";
    }
    if (!have_arg) return "arg= is needed";
    if (r->has_min && r->has_max && r->arg_min > r->arg_max) return "min > max";
    return NULL;
}

// ortho_widen keys (space-separated, parsed in place)
static const char *parse_ow(char *arg, NxrtHookRow *r) {
    int have_tb = 0, have_lr = 0;
    for (char *sp = NULL, *k = strtok_r(arg, " ", &sp); k; k = strtok_r(NULL, " ", &sp)) {
        char *eq = strchr(k, '=');
        if (!eq) return "a key=value pair";
        *eq = 0; char *v = eq + 1;
        if (!strcmp(k, "from")) {
            if (v[0] != 'x' || v[1] < '0' || v[1] > '7' || v[2]) return "from=x0..x7";
            r->from = (uint32_t)(v[1] - '0');
        } else if (!strcmp(k, "chain")) {
            for (char *s = v; s; ) {
                char *c = strchr(s, ','); if (c) *c = 0;
                if (r->nchain == 4 || !u64of(s, &r->chain[r->nchain])) return "chain=<off>[,<off>..], at most 4";
                r->nchain++;
                s = c ? c + 1 : NULL;
            }
        } else if (!strcmp(k, "tb")) {
            if (v[0] != '@' || !u64of(v + 1, &r->tb_off)) return "tb=@<off>";
            have_tb = 1;
        } else if (!strcmp(k, "lr")) {
            if (v[0] != '@' || !u64of(v + 1, &r->lr_off)) return "lr=@<off>";
            have_lr = 1;
        } else if (!strcmp(k, "caller")) {
            if (!u64of(v, &r->caller)) return "caller=0x<main offset>";
            r->has_caller = 1;
        } else return "an unknown key (from chain tb lr caller)";
    }
    if (!have_tb || !have_lr) return "tb= and lr= are needed";
    return NULL;
}
// S2 game size keys (space-separated, parsed in place)
static int wxh(const char *v, uint32_t *w, uint32_t *h) {
    char *x; unsigned long a = strtoul(v, &x, 10), b;
    if (x == v || *x != 'x') return 0;
    char *e; b = strtoul(x + 1, &e, 10);
    if (e == x + 1 || *e || !a || !b || a > 16384 || b > 16384) return 0;
    *w = (uint32_t)a, *h = (uint32_t)b; return 1;
}
static int frac01(const char *v, double *out) {
    char *e; errno = 0; double f = strtod(v, &e);
    if (!*v || *e || errno || !(f > 0.0 && f <= 1.0)) return 0;
    *out = f; return 1;
}
static int i32of(const char *s, int32_t *out) {
    char *e; errno = 0; long v = strtol(s, &e, 0);
    if (!*s || *e || errno || v < -0x7fffffffL || v > 0x7fffffffL) return 0;
    *out = (int32_t)v; return 1;
}
static const char *parse_fw(char *arg, NxrtHookRow *r) {
    int have_w = 0, have_h = 0, have_from = 0;
    r->unit = 1;
    for (char *sp = NULL, *k = strtok_r(arg, " ", &sp); k; k = strtok_r(NULL, " ", &sp)) {
        if (!strcmp(k, "live")) { r->live = 1; continue; }
        char *eq = strchr(k, '=');
        if (!eq) return "a key=value pair (or live)";
        *eq = 0; char *v = eq + 1;
        if (!strcmp(k, "w") || !strcmp(k, "h")) {
            uint32_t *t = k[0] == 'w' ? &r->w_type : &r->h_type; uint64_t *o = k[0] == 'w' ? &r->w_off : &r->h_off;
            if (!typed_at(v, t, o, NULL) || *t == NXRT_HOOKROW_T_F32) return "w= / h=<int type>@<off>";
            if (k[0] == 'w') have_w = 1; else have_h = 1;
        } else if (!strcmp(k, "unit")) {
            uint64_t u;
            if (!u64of(v, &u) || !u || u > 64) return "unit=1..64";
            r->unit = (uint32_t)u;
        } else if (!strcmp(k, "from")) {
            if (v[0] != 'x' || v[1] < '0' || v[1] > '7' || v[2]) return "from=x0..x7";
            r->from = (uint32_t)(v[1] - '0'), have_from = 1;
        } else if (!strcmp(k, "chain")) {
            for (char *s = v; s; ) {
                char *c = strchr(s, ','); if (c) *c = 0;
                if (r->nchain == 4 || !u64of(s, &r->chain[r->nchain])) return "chain=<off>[,<off>..], at most 4";
                r->nchain++;
                s = c ? c + 1 : NULL;
            }
        } else return "an unknown key (w h unit from chain live)";
    }
    if (!have_w || !have_h) return "w= and h= are needed";
    if (r->patch && (have_from || r->nchain)) return "from= / chain= are for the hook form (the patch passes the object)";
    if (!r->patch && r->live) return "live is for the patch form (site -): the hook form picks at every call";
    return NULL;
}
static const char *parse_sp(char *arg, NxrtHookRow *r) {
    r->min_frac = 0.25;
    for (char *sp = NULL, *k = strtok_r(arg, " ", &sp); k; k = strtok_r(NULL, " ", &sp)) {
        char *eq = strchr(k, '=');
        if (!eq) return "a key=value pair";
        *eq = 0; char *v = eq + 1;
        if (!strcmp(k, "base")) { if (!wxh(v, &r->base_w, &r->base_h)) return "base=<W>x<H>"; }
        else if (!strcmp(k, "min")) { if (!frac01(v, &r->min_frac)) return "min=<fraction in (0, 1]>"; }
        else if (!strcmp(k, "floor")) { if (!frac01(v, &r->floor_frac)) return "floor=<fraction in (0, 1]>"; r->has_floor = 1; }
        else return "an unknown key (base min floor)";
    }
    if (!r->base_w) return "base= is needed";
    return NULL;
}
static const char *parse_lt(char *arg, NxrtHookRow *r) {
    int have_axis = 0, have_size = 0, have_holds = 0, have_write = 0, have_max = 0;
    uint32_t nwas = 0;
    for (char *sp = NULL, *k = strtok_r(arg, " ", &sp); k; k = strtok_r(NULL, " ", &sp)) {
        char *eq = strchr(k, '=');
        if (!eq) return "a key=value pair";
        *eq = 0; char *v = eq + 1;
        if (!strcmp(k, "base")) { if (!wxh(v, &r->base_w, &r->base_h)) return "base=<W>x<H>"; }
        else if (!strcmp(k, "axis")) {
            if (strcmp(v, "w") && strcmp(v, "h")) return "axis=w or axis=h";
            r->axis_h = v[0] == 'h', have_axis = 1;
        } else if (!strcmp(k, "size")) {
            char *m = strchr(v, '-');
            if (!m || m == v) return "size=<a>-<b>";
            *m = 0;
            if (!i32of(v, &r->size_a) || !i32of(m + 1, &r->size_b) || r->size_a <= 0 || r->size_b <= 0) return "size=<a>-<b>, both > 0";
            have_size = 1;
        } else if (!strcmp(k, "entries")) {
            uint64_t n;
            if (!u64of(v, &n) || !n || n > NXRT_HOOKROW_LEVELS_MAX) return "entries=1..32";
            r->entries = (uint32_t)n;
        } else if (!strcmp(k, "holds")) {
            if (strcmp(v, "size") && strcmp(v, "level")) return "holds=size or holds=level";
            r->holds_level = v[0] == 'l', have_holds = 1;
        } else if (!strcmp(k, "write")) {
            char *dd = strstr(v, "..");
            uint64_t a, b;
            if (!dd) return "write=<i>..<j>";
            *dd = 0;
            if (!u64of(v, &a) || !u64of(dd + 2, &b) || a > b || b >= NXRT_HOOKROW_LEVELS_MAX) return "write=<i>..<j>, i <= j < 32";
            r->write_lo = (uint32_t)a, r->write_hi = (uint32_t)b, have_write = 1;
        } else if (!strcmp(k, "was")) {
            for (char *s = v; s; ) {
                char *c = strchr(s, ','); if (c) *c = 0;
                if (nwas == NXRT_HOOKROW_LEVELS_MAX || !i32of(s, &r->was[nwas])) return "was=<v>,.. (at most 32)";
                nwas++;
                s = c ? c + 1 : NULL;
            }
        } else if (!strcmp(k, "max")) {
            uint64_t m;
            if (!u64of(v, &m) || m > 1024) return "max=<level> (at most 1024)";
            r->top_max = (uint32_t)m, have_max = 1;
        } else return "an unknown key (base axis size entries holds write was max)";
    }
    if (!r->base_w || !have_axis || !have_size || !r->entries || !have_holds) return "base=, axis=, size=, entries= and holds= are needed";
    if (r->holds_level) {
        if (nwas != r->entries) return "holds=level needs was= with entries= values";
        if (have_write) return "write= is for holds=size";
        if (!have_max) return "holds=level needs max=";
    } else {
        if (nwas) return "was= is for holds=level";
        if (!have_write) r->write_lo = 0, r->write_hi = r->entries - 1;
        if (r->write_hi >= r->entries) return "write=: past entries=";
        if (!have_max) r->top_max = r->entries - 1;
    }
    return NULL;
}

#define BAD(col, ...) do { char m_[200]; snprintf(m_, sizeof m_, __VA_ARGS__); \
    LOG("[hooks] %s:%u: column %u: %s\n", name, line, (unsigned)(col), m_); goto fail; } while (0)

int32_t nxrt_hookrows_parse(const char *text, size_t len, const char *name) {
    nxrt_hookrows_unload();
    if (!name) name = "hooks.tsv";
    if (!text || !len) return NXRT_HOOKROWS_NONE;
    if (len > NXRT_HOOKROWS_MAX_BYTES) { LOG("[hooks] %s: %zu bytes, the limit is %u: no hook rows\n", name, len, NXRT_HOOKROWS_MAX_BYTES); return NXRT_HOOKROWS_E_SIZE; }
    g.text = malloc(len + 1);
    if (!g.text) return NXRT_HOOKROWS_E_PARSE;
    memcpy(g.text, text, len); g.text[len] = 0;
    int32_t rc = NXRT_HOOKROWS_E_PARSE;
    unsigned line = 0;
    for (char *p = g.text; p && *p; ) {
        char *eol = strchr(p, '\n'), *next = eol ? eol + 1 : NULL;
        if (eol) *eol = 0;
        line++;
        size_t l = strlen(p);
        if (l && p[l - 1] == '\r') p[--l] = 0;
        if (l && p[0] != '#') {
            char *cols[6]; unsigned nc = 0;
            for (char *f = p; nc < 6; ) { cols[nc++] = f; char *t = strchr(f, '\t'); if (!t) break; *t = 0; f = t + 1; }
            if (nc != 6 || strchr(cols[5], '\t')) BAD(nc, "%u columns, a row has 6 (build site expect kind arg name)", nc);
            if (g.n == NXRT_HOOKROWS_MAX_ROWS) { LOG("[hooks] %s:%u: more than %u rows\n", name, line, NXRT_HOOKROWS_MAX_ROWS); rc = NXRT_HOOKROWS_E_FULL; goto fail; }
            NxrtHookRow *r = &g.rows[g.n];
            memset(r, 0, sizeof *r);
            // build
            if (!strcmp(cols[0], "*")) r->any_build = 1;
            else {
                const char *h = cols[0]; uint32_t k = 0;
                while (hexv(h[0]) >= 0 && hexv(h[1]) >= 0) { if (k < 8) r->build[k] = (uint8_t)(hexv(h[0]) << 4 | hexv(h[1])); k++; h += 2; }
                if (k < 8 || *h) BAD(1, "build: the main's build id (16 or more hex digits) or *");
            }
            // site (`-`: the patch form of the S2 kinds, no hook site)
            char *plus = strstr(cols[1], "+0x");
            if (!strcmp(cols[1], "-")) r->patch = 1;
            else if (!strncmp(cols[1], "0x", 2) || plus) {
                if (plus) { *plus = 0; r->module = cols[1]; if (!*r->module) BAD(2, "site: <module>+0x<off>"); }
                if (!u64of(plus ? plus + 1 : cols[1], &r->offset)) BAD(2, "site: an offset 0x<hex>");
            } else if (cols[1][0]) r->symbol = cols[1];
            else BAD(2, "site: a symbol or [module+]0x<off>");
            // expect
            if (strcmp(cols[2], "-")) {
                for (char *s = cols[2]; s; ) {
                    char *c = strchr(s, ','); if (c) *c = 0;
                    char *e = s; errno = 0;
                    unsigned long long w = *s && *s != '-' && *s != '+' ? strtoull(s, &e, 16) : 0;
                    if (r->nexpect == 4 || !*s || *s == '-' || *s == '+' || errno || *e || w > 0xffffffffu)
                        BAD(3, "expect: up to 4 hex words, comma-separated, or -");
                    r->expect[r->nexpect++] = (uint32_t)w;
                    s = c ? c + 1 : NULL;
                }
            }
            // kind + arg
            if (!strcmp(cols[3], "catchup_tick")) {
                r->kind = NXRT_HOOKROW_CATCHUP_TICK;
                if (strcmp(cols[4], "-")) BAD(5, "catchup_tick takes no arg (-)");
            } else if (!strcmp(cols[3], "skip_if")) {
                r->kind = NXRT_HOOKROW_SKIP_IF, r->when = NXRT_HOOKROW_WHEN_VALUE, r->value_id = cols[4];
                if (!ident(cols[4])) BAD(5, "skip_if <values row id>");
            } else if (!strcmp(cols[3], "write_while")) {
                r->kind = NXRT_HOOKROW_WRITE_WHILE;
                const char *why = parse_ww(cols[4], r);
                if (why) BAD(5, "write_while: %s", why);
            } else if (!strcmp(cols[3], "ortho_widen")) {
                r->kind = NXRT_HOOKROW_ORTHO_WIDEN;
                const char *why = parse_ow(cols[4], r);
                if (why) BAD(5, "ortho_widen: %s", why);
            } else if (!strcmp(cols[3], "field_writer")) {
                r->kind = NXRT_HOOKROW_FIELD_WRITER;
                const char *why = parse_fw(cols[4], r);
                if (why) BAD(5, "field_writer: %s", why);
            } else if (!strcmp(cols[3], "scale_at_patch")) {
                r->kind = NXRT_HOOKROW_SCALE_AT_PATCH;
                const char *why = parse_sp(cols[4], r);
                if (why) BAD(5, "scale_at_patch: %s", why);
            } else if (!strcmp(cols[3], "level_table")) {
                r->kind = NXRT_HOOKROW_LEVEL_TABLE;
                const char *why = parse_lt(cols[4], r);
                if (why) BAD(5, "level_table: %s", why);
            } else if (!strcmp(cols[3], "scale_arg")) {
                r->kind = NXRT_HOOKROW_SCALE_ARG, r->when = NXRT_HOOKROW_WHEN_VALUE;
                const char *why = parse_sa(cols[4], r);
                if (why) BAD(5, "scale_arg: %s", why);
            } else BAD(4, "kind: catchup_tick, skip_if, write_while, ortho_widen, field_writer, scale_at_patch, level_table or scale_arg");
            if (r->patch && r->kind != NXRT_HOOKROW_FIELD_WRITER && r->kind != NXRT_HOOKROW_SCALE_AT_PATCH)
                BAD(2, "site -: only field_writer and scale_at_patch rows (patch rows call the library)");
            if (r->patch && r->nexpect) BAD(3, "expect: - for a site -");
            if (r->kind == NXRT_HOOKROW_SCALE_AT_PATCH && !r->patch) BAD(2, "scale_at_patch: site - (its patch rows call nxrt_game_size_scale / _cap_f32 / _floor_f32)");
            if (!cols[5][0]) BAD(6, "name: a log name");
            r->name = cols[5];
            atomic_store(&g.handle[g.n], -2);
            g.n++;
        }
        p = next;
    }
    if (!g.n) { nxrt_hookrows_unload(); return NXRT_HOOKROWS_NONE; }
    LOG("[hooks] %s: %u rows\n", name, g.n);
    return NXRT_HOOKROWS_OK;
fail:
    nxrt_hookrows_unload();
    return rc;
}

bool nxrt_hookrow_applies(const NxrtHookRow *r, const uint8_t *build_id) {
    return r && (r->any_build || (build_id && !memcmp(r->build, build_id, 8)));
}
bool nxrt_hookrows_drs_lever(void) {
    for (uint32_t i = 0; i < g.n; i++) if (g.rows[i].kind == NXRT_HOOKROW_WRITE_WHILE && g.rows[i].when == NXRT_HOOKROW_WHEN_DRS_OFF) return true;
    return false;
}
int32_t nxrt_hookrow_value(const NxrtHookRow *r) {
    if (!r || r < g.rows || r >= g.rows + g.n || !r->value_id) return 0;
    uint32_t i = (uint32_t)(r - g.rows);
    int32_t h = atomic_load_explicit(&g.handle[i], memory_order_relaxed);
    if (h == -2) atomic_store_explicit(&g.handle[i], h = nxrt_cheat_handle(r->value_id), memory_order_relaxed);
    return h < 0 ? 0 : nxrt_cheat_get(h);
}

uint64_t nxrt_hookrow_scale(const NxrtHookRow *r, uint64_t reg, int32_t pct) {
    if (!r || pct <= 0 || pct == 100) return reg;
    int64_t v = r->arg_w ? (int64_t)(int32_t)(uint32_t)reg : (int64_t)reg;
    __int128 m = (__int128)v * pct;
    int64_t s = (int64_t)((m + (m < 0 ? -50 : 50)) / 100);
    if (r->has_min && s < r->arg_min && s < v) s = r->arg_min < v ? r->arg_min : v;   // (never past the game's own value)
    if (r->has_max && s > r->arg_max && s > v) s = r->arg_max > v ? r->arg_max : v;
    if (r->arg_w) {
        if (s > INT32_MAX) s = INT32_MAX;
        if (s < INT32_MIN) s = INT32_MIN;
        return (uint64_t)(uint32_t)(int32_t)s;
    }
    return (uint64_t)s;
}

static uint64_t rd(uint64_t a, uint32_t t) {
    const void *s = nxrt_g2h(a);
    switch (t) {
    case NXRT_HOOKROW_T_U8:  { uint8_t x; memcpy(&x, s, 1); return x; }
    case NXRT_HOOKROW_T_U16: { uint16_t x; memcpy(&x, s, 2); return x; }
    case NXRT_HOOKROW_T_U32: case NXRT_HOOKROW_T_F32: { uint32_t x; memcpy(&x, s, 4); return x; }
    default: { uint64_t x; memcpy(&x, s, 8); return x; }
    }
}
static uint32_t write_field(const NxrtHookRow *r, uint64_t a) {
    void *d = nxrt_g2h(a);
    if (r->field_type == NXRT_HOOKROW_T_F32) {
        float cur, v = (float)r->set_f;
        memcpy(&cur, d, 4);
        if (r->has_range && !(cur > r->lo && cur < r->hi)) return 0;
        if (cur == v) return 0;
        memcpy(d, &v, 4);
        return 1;
    }
    uint64_t cur = rd(a, r->field_type), v = (uint64_t)r->set_i;
    if (r->has_range && !((double)cur > r->lo && (double)cur < r->hi)) return 0;
    if (cur == v) return 0;
    switch (r->field_type) {
    case NXRT_HOOKROW_T_U8:  { uint8_t x = (uint8_t)v; memcpy(d, &x, 1); break; }
    case NXRT_HOOKROW_T_U16: { uint16_t x = (uint16_t)v; memcpy(d, &x, 2); break; }
    case NXRT_HOOKROW_T_U32: { uint32_t x = (uint32_t)v; memcpy(d, &x, 4); break; }
    default: memcpy(d, &v, 8); break;
    }
    return 1;
}
uint32_t nxrt_hookrow_write(const NxrtHookRow *r, const uint64_t *regs, uint32_t nregs) {
    if (!r || r->kind != NXRT_HOOKROW_WRITE_WHILE || !regs || r->from >= nregs) return 0;
    uint64_t p = regs[r->from];
    for (uint32_t k = 0; p && k < r->nchain; k++) p = rd(p + r->chain[k], NXRT_HOOKROW_T_U64);
    if (!p) return 0;
    if (r->test_type && !(rd(p + r->test_off, r->test_type) & r->test_mask)) return 0;
    if (!r->count_type) return write_field(r, p + r->field_off);
    uint64_t n = rd(p + r->count_off, r->count_type), e = rd(p + r->array_off, NXRT_HOOKROW_T_U64), w = 0;
    if (n > r->max) n = r->max;
    for (uint64_t i = 0; e && i < n; i++) w += write_field(r, e + i * r->stride + r->field_off);
    return (uint32_t)w;
}
uint32_t nxrt_hookrow_ortho(const NxrtHookRow *r, const uint64_t *regs, uint32_t nregs, float want, float info[3]) {
    if (!r || r->kind != NXRT_HOOKROW_ORTHO_WIDEN || !regs || r->from >= nregs) return 0;
    uint64_t p = regs[r->from];
    for (uint32_t k = 0; p && k < r->nchain; k++) p = rd(p + r->chain[k], NXRT_HOOKROW_T_U64);
    if (!p) return 0;
    float tb[2], lr[2];
    memcpy(tb, nxrt_g2h(p + r->tb_off), sizeof tb);
    memcpy(lr, nxrt_g2h(p + r->lr_off), sizeof lr);
    float h = tb[0] > tb[1] ? tb[0] - tb[1] : tb[1] - tb[0], a = h > 0 ? (lr[1] - lr[0]) / h : 0;
    if (!(isfinite(a) && a > 1.76f && a < 1.80f && want > a + 0.01f && want < 4.1f)) return 0;
    float mid = (lr[0] + lr[1]) * 0.5f, half = h * want * 0.5f;
    lr[0] = mid - half, lr[1] = mid + half;   // (kept: the game reads its bounds again, e.g. for what is on screen)
    memcpy(nxrt_g2h(p + r->lr_off), lr, sizeof lr);
    if (info) info[0] = a, info[1] = lr[0], info[2] = lr[1];
    return 1;
}
