/* setdesc_conformance.h: generic conformance checks for a settings_desc.h v1 list (header-only, plain C11, also
 * compiles as C++17). Each library runs it on every list it publishes, from its own unit test (any harness: the
 * functions return a failure count and print one line per failure). Contract: gfx-host docs/CONTRACTS.md 1.20.
 *
 * One copy, beside settings_desc.h in the framework's shared/settings (framework CONTRACTS.md 5; the SDK bundle:
 * include/settings/); no library carries a copy.
 *
 * Calls (all return the number of failed checks; 0 = conforms):
 *   setdesc_conf_table(list, opts)             the item table alone (static or instance list): sizes and stride,
 *                                              keys, env suffixes, labels, pages, ranges, choices, defaults, flags
 *   setdesc_conf_static_vs_instance(st, in, o) the static list equals the instance list minus callbacks and ctx
 *   setdesc_conf_instance(list, opts)          the callbacks, on a FRESH instance (it checks defaults first; it
 *                                              changes values and puts each one back): round trips, refusals,
 *                                              restart pending, small buffers, unknown ids, dynamic choices
 *   setdesc_conf_list(st, in, opts)            all of the above for one static + instance pair
 *   setdesc_conf_lists(lists, n, opts)         several lists one port would aggregate: no key twice in one
 *                                              section + variant, no env suffix twice across lists
 *   setdesc_conf_threads(list, opts)           with SETDESC_CONF_THREADS defined (needs pthreads): two readers
 *                                              and the owner tick run while a writer calls set; every set returns
 *                                              within opts->set_bound_us. Run it under TSan.
 *   setdesc_conf_accepts(list)                 the sample consumer: 1 when an aggregator built with this header
 *                                              may use the list (major version, sizes, stride), else 0
 *
 * Instance rules checked (CONTRACTS 1.20): get / get_text / state / choices / generation never block and return the
 * stored value; set / set_text only store (OK or PENDING), refuse with E_RANGE leaving the value unchanged, and
 * E_INVALID for an unknown id, a NULL pointer or the wrong type; get_text returns the length needed and never
 * writes past n; a RESTART item reports state.pending = 1 while the stored value differs from the one in effect.
 * ACTION items are only set when opts->run_actions is 1.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef SETDESC_CONFORMANCE_H_V1
#define SETDESC_CONFORMANCE_H_V1

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings_desc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SetdescConfOpts {
    FILE *out;                                  /* NULL: stderr */
    const char *name;                           /* shown in each failure line; NULL: the list's owner */
    int (*env_known)(void *user, const char *suffix);   /* NULL: not checked; else 0 = suffix missing from settings.tsv */
    void (*tick)(void *user);                   /* the owner thread's safe point (apply pending values); NULL: none */
    void *user;
    uint32_t run_actions;                       /* 1: call set(id, 1) on ACTION items */
    uint32_t thread_ms;                         /* setdesc_conf_threads duration; 0: 200 */
    uint32_t set_bound_us;                      /* the longest one set may take; 0: 20000 */
    uint32_t quiet;                             /* 1: no output (negative self-tests) */
} SetdescConfOpts;

/* ---- reporting */
static inline int setdesc__fail(const SetdescConfOpts *o, const SetdescList *l, const SetdescItem *it,
                                const char *fmt, ...)
{
    va_list ap;
    FILE *f;
    if (o && o->quiet) return 1;
    f = (o && o->out) ? o->out : stderr;
    fprintf(f, "setdesc-conf: FAIL %s %s/%s%s%s", (o && o->name) ? o->name : (l && l->owner ? l->owner : "?"),
            (l && l->owner) ? l->owner : "?", (l && l->section) ? l->section : "?",
            (l && l->variant) ? "." : "", (l && l->variant) ? l->variant : "");
    if (it) fprintf(f, " item %u (%s)", (unsigned)it->id, it->key ? it->key : "NULL");
    fputs(": ", f);
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    return 1;
}
#define SETDESC__CHECK(cond, ...) do { if (!(cond)) fails += setdesc__fail(o, l, it, __VA_ARGS__); } while (0)

/* ---- string forms */
static inline int setdesc__printable(const char *s, size_t max)
{
    size_t n = 0;
    if (!s) return 0;
    for (; *s; s++, n++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7e) return 0;
    return n <= max;
}
static inline int setdesc__lower_snake(const char *s)       /* [a-z][a-z0-9_]* */
{
    if (!s || !(*s >= 'a' && *s <= 'z')) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
    return 1;
}
static inline int setdesc__upper_snake(const char *s)       /* [A-Z][A-Z0-9_]* */
{
    if (!s || !(*s >= 'A' && *s <= 'Z')) return 0;
    for (; *s; s++)
        if (!((*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
    return 1;
}
static inline int setdesc__choice_text(const char *s)       /* [a-z0-9][a-z0-9_.%:-]* (ini / env value form) */
{
    if (!s || !((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '.' || *s == '-' || *s == '%' ||
              *s == ':'))
            return 0;
    return 1;
}
static inline int setdesc__streq(const char *a, const char *b)
{
    if (!a || !b) return a == b;
    return strcmp(a, b) == 0;
}
/* scale: 0 or 1 = integer, else a power of ten up to 10^6; returns its number of decimals, or -1 */
static inline int setdesc__decimals(int32_t scale)
{
    int d = 0;
    if (scale == 0 || scale == 1) return 0;
    while (scale > 1 && scale % 10 == 0 && d < 6) { scale /= 10; d++; }
    return scale == 1 ? d : -1;
}
/* The v1 text form of an INT value (CONTRACTS 1.20): "%d" without a scale, else sign, integer part, '.', and as
 * many decimals as the scale has zeros ("0.80" for 80 at scale 100, "-0.05" for -5). */
static inline void setdesc_conf_int_text(int32_t v, int32_t scale, char *buf, size_t n)
{
    int d = setdesc__decimals(scale);
    if (d <= 0) { snprintf(buf, n, "%ld", (long)v); return; }
    {
        int64_t a = v < 0 ? -(int64_t)v : (int64_t)v;
        snprintf(buf, n, "%s%lld.%0*lld", v < 0 ? "-" : "", (long long)(a / scale), d, (long long)(a % scale));
    }
}

/* ---- the sample consumer */
static inline int setdesc_conf_accepts(const SetdescList *l)
{
    return l && l->version == NXGLUE_ABI && l->size >= SETDESC_LIST_V1_SIZE &&
           (l->count == 0 || (l->items && l->item_stride >= SETDESC_ITEM_V1_SIZE));
}

/* ---- the item table */
static inline int setdesc_conf_table(const SetdescList *l, const SetdescConfOpts *o)
{
    int fails = 0;
    const SetdescItem *it = NULL;
    uint32_t i, j;
    SETDESC__CHECK(l != NULL, "list is NULL");
    if (!l) return fails;
    SETDESC__CHECK(l->version == NXGLUE_ABI, "version %u, want %u", (unsigned)l->version, (unsigned)NXGLUE_ABI);
    SETDESC__CHECK(l->size >= SETDESC_LIST_V1_SIZE, "list size %u < v1 size %u", (unsigned)l->size,
                   (unsigned)SETDESC_LIST_V1_SIZE);
    SETDESC__CHECK(l->owner && setdesc__lower_snake(l->owner), "owner missing or not lower_snake");
    SETDESC__CHECK(l->section && setdesc__lower_snake(l->section), "section missing or not lower_snake");
    SETDESC__CHECK(!l->variant || (*l->variant && setdesc__printable(l->variant, 200) && !strchr(l->variant, ']')),
                   "variant empty, not printable ASCII, or has ']'");
    SETDESC__CHECK(l->count == 0 || l->items, "count %u but items NULL", (unsigned)l->count);
    SETDESC__CHECK(l->count == 0 || l->item_stride >= SETDESC_ITEM_V1_SIZE, "item_stride %u < v1 item size %u",
                   (unsigned)l->item_stride, (unsigned)SETDESC_ITEM_V1_SIZE);
    SETDESC__CHECK(l->item_stride % sizeof(void *) == 0, "item_stride %u not a multiple of the pointer size",
                   (unsigned)l->item_stride);
    if (!setdesc_conf_accepts(l)) return fails + (fails ? 0 : 1);
    for (i = 0; i < l->count; i++) {
        it = SETDESC_ITEM_AT(l, i);
        SETDESC__CHECK(it->size >= SETDESC_ITEM_V1_SIZE && it->size <= l->item_stride,
                       "item size %u outside v1 size %u .. stride %u", (unsigned)it->size,
                       (unsigned)SETDESC_ITEM_V1_SIZE, (unsigned)l->item_stride);
        SETDESC__CHECK(it->type >= SETDESC_BOOL && it->type <= SETDESC_TYPE_LAST_V1, "type %u unknown",
                       (unsigned)it->type);
        SETDESC__CHECK((it->flags & ~SETDESC_F_KNOWN_V1) == 0, "flags 0x%x has non-v1 bits", (unsigned)it->flags);
        SETDESC__CHECK(!(it->flags & SETDESC_F_REBUILD) || (it->flags & SETDESC_F_RESTART),
                       "flags 0x%x: REBUILD without RESTART", (unsigned)it->flags);
        SETDESC__CHECK(it->audience >= SETDESC_AUD_PLAYER && it->audience <= SETDESC_AUD_DEBUG, "audience %u invalid",
                       (unsigned)it->audience);
        SETDESC__CHECK(setdesc__lower_snake(it->key), "key missing or not lower_snake");
        SETDESC__CHECK(!it->env || setdesc__upper_snake(it->env), "env suffix '%s' not UPPER_SNAKE", it->env);
        if (it->env && o && o->env_known)
            SETDESC__CHECK(o->env_known(o->user, it->env), "env suffix %s not in settings.tsv", it->env);
        SETDESC__CHECK(it->label && *it->label && setdesc__printable(it->label, SETDESC_LABEL_MAX),
                       "label missing, over %u characters or not printable ASCII", SETDESC_LABEL_MAX);
        SETDESC__CHECK(it->help && *it->help && setdesc__printable(it->help, 200) ,
                       "help missing, over 200 characters or not one printable ASCII line");
        SETDESC__CHECK(it->type == SETDESC_ACTION || setdesc__lower_snake(it->page), "page missing or not lower_snake");
        SETDESC__CHECK(!it->page || setdesc__lower_snake(it->page), "page not lower_snake");
        SETDESC__CHECK(!it->unit || setdesc__printable(it->unit, 8), "unit over 8 characters or not printable");
        for (j = 0; j < i; j++) {
            const SetdescItem *p = SETDESC_ITEM_AT(l, j);
            SETDESC__CHECK(p->id != it->id, "id repeats item %u", (unsigned)j);
            SETDESC__CHECK(!setdesc__streq(p->key, it->key), "key repeats item %u", (unsigned)j);
            SETDESC__CHECK(!it->env || !setdesc__streq(p->env, it->env), "env suffix repeats item %u", (unsigned)j);
        }
        switch (it->type) {
        case SETDESC_BOOL:
            SETDESC__CHECK(it->def == 0 || it->def == 1, "BOOL default %d", (int)it->def);
            break;
        case SETDESC_INT:
            SETDESC__CHECK(it->min <= it->max, "min %d > max %d", (int)it->min, (int)it->max);
            SETDESC__CHECK(it->step >= 1, "step %d < 1", (int)it->step);
            SETDESC__CHECK(setdesc__decimals(it->scale) >= 0, "scale %d not 0, 1 or a power of ten", (int)it->scale);
            SETDESC__CHECK(it->def >= it->min && it->def <= it->max, "default %d outside %d..%d", (int)it->def,
                           (int)it->min, (int)it->max);
            if (it->step >= 1 && it->min <= it->max)
                SETDESC__CHECK(((int64_t)it->def - it->min) % it->step == 0, "default %d not on a step from %d by %d",
                               (int)it->def, (int)it->min, (int)it->step);
            break;
        case SETDESC_ENUM:
            SETDESC__CHECK(it->choices && it->choice_count >= 1, "ENUM without choices");
            if (it->choices) {
                uint32_t k, m, def_found = 0;
                for (k = 0; k < it->choice_count; k++) {
                    const SetdescChoice *c = &it->choices[k];
                    SETDESC__CHECK(c->label && *c->label && setdesc__printable(c->label, SETDESC_CHOICE_LABEL_MAX),
                                   "choice %u label missing, over %u characters or not printable ASCII",
                                   (unsigned)k, SETDESC_CHOICE_LABEL_MAX);
                    SETDESC__CHECK(setdesc__choice_text(c->text), "choice %u text '%s' not [a-z0-9][a-z0-9_.%%:-]*",
                                   (unsigned)k, c->text ? c->text : "NULL");
                    for (m = 0; m < k; m++) {
                        SETDESC__CHECK(it->choices[m].value != c->value, "choice %u value repeats %u", (unsigned)k,
                                       (unsigned)m);
                        SETDESC__CHECK(!setdesc__streq(it->choices[m].text, c->text), "choice %u text repeats %u",
                                       (unsigned)k, (unsigned)m);
                    }
                    if (c->value == it->def) def_found = 1;
                }
                SETDESC__CHECK(def_found, "default %d is not a choice", (int)it->def);
            }
            break;
        case SETDESC_DYNENUM:
        case SETDESC_STRING:
            SETDESC__CHECK(it->def_text != NULL, "def_text NULL (use \"\" for system default / auto)");
            break;
        case SETDESC_ACTION:
            SETDESC__CHECK(it->flags & SETDESC_F_NO_PERSIST, "ACTION without SETDESC_F_NO_PERSIST");
            SETDESC__CHECK(!(it->flags & SETDESC_F_RESTART), "ACTION with SETDESC_F_RESTART");
            break;
        default:
            break;
        }
    }
    return fails;
}

/* ---- static versus instance */
static inline int setdesc_conf_static_vs_instance(const SetdescList *st, const SetdescList *in,
                                                  const SetdescConfOpts *o)
{
    int fails = 0;
    const SetdescList *l = st;
    const SetdescItem *it = NULL;
    uint32_t i, k;
    SETDESC__CHECK(st && in, "static or instance list is NULL");
    if (!st || !in) return fails;
    SETDESC__CHECK(!st->ctx && !st->get && !st->set && !st->get_text && !st->set_text && !st->state &&
                   !st->choices && !st->generation, "static list has ctx or a callback");
    SETDESC__CHECK(st->version == in->version && st->size == in->size, "version / size differ from the instance list");
    SETDESC__CHECK(setdesc__streq(st->owner, in->owner) && setdesc__streq(st->section, in->section) &&
                   setdesc__streq(st->variant, in->variant), "owner / section / variant differ");
    SETDESC__CHECK(st->count == in->count && st->item_stride == in->item_stride, "count %u/%u or stride %u/%u differ",
                   (unsigned)st->count, (unsigned)in->count, (unsigned)st->item_stride, (unsigned)in->item_stride);
    if (fails || !setdesc_conf_accepts(st)) return fails;
    for (i = 0; i < st->count; i++) {
        const SetdescItem *a = SETDESC_ITEM_AT(st, i), *b = SETDESC_ITEM_AT(in, i);
        it = a;
        SETDESC__CHECK(a->size == b->size && a->id == b->id && a->type == b->type && a->flags == b->flags &&
                       a->audience == b->audience && a->order == b->order, "item header differs");
        SETDESC__CHECK(setdesc__streq(a->key, b->key) && setdesc__streq(a->env, b->env) &&
                       setdesc__streq(a->label, b->label) && setdesc__streq(a->page, b->page) &&
                       setdesc__streq(a->help, b->help) && setdesc__streq(a->unit, b->unit) &&
                       setdesc__streq(a->def_text, b->def_text), "item strings differ");
        SETDESC__CHECK(a->min == b->min && a->max == b->max && a->step == b->step && a->def == b->def &&
                       a->scale == b->scale && a->choice_count == b->choice_count, "item numbers differ");
        if (a->choice_count == b->choice_count && a->choices && b->choices)
            for (k = 0; k < a->choice_count; k++)
                SETDESC__CHECK(a->choices[k].value == b->choices[k].value &&
                               setdesc__streq(a->choices[k].label, b->choices[k].label) &&
                               setdesc__streq(a->choices[k].text, b->choices[k].text), "choice %u differs", (unsigned)k);
    }
    return fails;
}

/* ---- instance helpers */
static inline int setdesc__stored_ok(int32_t r) { return r == SETDESC_OK || r == SETDESC_PENDING; }
/* get_text into a buffer of at least n + 8 bytes (SETDESC__TBUF for n <= 256) with a canary check */
#define SETDESC__TBUF (256 + 8)
static inline int32_t setdesc__text(const SetdescList *l, uint32_t id, char *buf, uint32_t n, int *overrun)
{
    int32_t r;
    memset(buf, 0x5a, (size_t)n + 8);
    r = l->get_text(l->ctx, id, buf, n);
    {
        uint32_t k;
        for (k = n; k < n + 8; k++) if ((unsigned char)buf[k] != 0x5a) *overrun = 1;
    }
    return r;
}
static inline int setdesc__state(const SetdescList *l, uint32_t id, SetdescState *s)
{
    memset(s, 0, sizeof *s);
    s->size = (uint32_t)sizeof *s;
    return (int)l->state(l->ctx, id, s);
}

/* the restart rule: after a change, pending = 1; back to the start value (and a tick), pending = 0 */
static inline int setdesc__check_restart(const SetdescList *l, const SetdescItem *it, int32_t start, int32_t other,
                                         const SetdescConfOpts *o)
{
    int fails = 0;
    SetdescState s;
    int32_t r;
    if (!(it->flags & SETDESC_F_RESTART) || other == start) return 0;
    r = l->set(l->ctx, it->id, other, SETDESC_ORIGIN_MENU);
    SETDESC__CHECK(setdesc__stored_ok(r), "restart: set(%d) = %d", (int)other, (int)r);
    if (o && o->tick) o->tick(o->user);
    SETDESC__CHECK(setdesc__state(l, it->id, &s) == SETDESC_OK && s.pending == 1,
                   "restart: stored %d != in effect %d but state.pending = %u", (int)other, (int)start,
                   (unsigned)s.pending);
    {
        int32_t v = 0;
        SETDESC__CHECK(l->get(l->ctx, it->id, &v) == SETDESC_OK && v == other,
                       "restart: get = %d, want the stored %d", (int)v, (int)other);
    }
    r = l->set(l->ctx, it->id, start, SETDESC_ORIGIN_MENU);
    SETDESC__CHECK(setdesc__stored_ok(r), "restart: set back = %d", (int)r);
    if (o && o->tick) o->tick(o->user);
    SETDESC__CHECK(setdesc__state(l, it->id, &s) == SETDESC_OK && s.pending == 0,
                   "restart: back at the value in effect but state.pending = %u", (unsigned)s.pending);
    return fails;
}

/* set v, then check get and get_text (want_text: NULL = do not compare) */
static inline int setdesc__set_and_read(const SetdescList *l, const SetdescItem *it, int32_t v, const char *want_text,
                                        const SetdescConfOpts *o)
{
    int fails = 0, over = 0;
    int32_t r = l->set(l->ctx, it->id, v, SETDESC_ORIGIN_MENU), g = INT32_MIN;
    char buf[SETDESC__TBUF];
    SETDESC__CHECK(setdesc__stored_ok(r), "set(%d) = %d, want OK or PENDING", (int)v, (int)r);
    SETDESC__CHECK(l->get(l->ctx, it->id, &g) == SETDESC_OK && g == v, "set(%d) then get = %d", (int)v, (int)g);
    r = setdesc__text(l, it->id, buf, 256, &over);
    SETDESC__CHECK(r >= 0 && r < 256 && !over, "get_text after set(%d) = %d%s", (int)v, (int)r,
                   over ? " (wrote past n)" : "");
    if (r >= 0 && r < 256 && want_text)
        SETDESC__CHECK(strcmp(buf, want_text) == 0, "set(%d): text '%s', want '%s'", (int)v, buf, want_text);
    if (r >= 0 && r < 256) {                    /* set_text(get_text()) changes nothing */
        char copy[256];
        int32_t g2 = INT32_MIN;
        memcpy(copy, buf, (size_t)r + 1);
        r = l->set_text(l->ctx, it->id, copy, SETDESC_ORIGIN_INI);
        SETDESC__CHECK(setdesc__stored_ok(r), "set_text('%s') = %d", copy, (int)r);
        SETDESC__CHECK(l->get(l->ctx, it->id, &g2) == SETDESC_OK && g2 == v,
                       "set_text(get_text()) moved %d to %d", (int)v, (int)g2);
    }
    return fails;
}
/* a refused set: E_RANGE and nothing changed */
static inline int setdesc__refused(const SetdescList *l, const SetdescItem *it, int32_t bad, const SetdescConfOpts *o)
{
    int fails = 0;
    int32_t before = INT32_MIN, after = INT32_MIN, r;
    l->get(l->ctx, it->id, &before);
    r = l->set(l->ctx, it->id, bad, SETDESC_ORIGIN_MENU);
    l->get(l->ctx, it->id, &after);
    SETDESC__CHECK(r == SETDESC_E_RANGE, "set(%d) out of range = %d, want E_RANGE", (int)bad, (int)r);
    SETDESC__CHECK(after == before, "refused set(%d) changed %d to %d", (int)bad, (int)before, (int)after);
    return fails;
}
static inline int setdesc__refused_text(const SetdescList *l, const SetdescItem *it, const char *bad,
                                        const SetdescConfOpts *o)
{
    int fails = 0;
    int32_t before = INT32_MIN, after = INT32_MIN, r;
    l->get(l->ctx, it->id, &before);
    r = l->set_text(l->ctx, it->id, bad, SETDESC_ORIGIN_INI);
    l->get(l->ctx, it->id, &after);
    SETDESC__CHECK(r == SETDESC_E_RANGE, "set_text('%s') = %d, want E_RANGE", bad, (int)r);
    SETDESC__CHECK(after == before, "refused set_text('%s') changed %d to %d", bad, (int)before, (int)after);
    return fails;
}

/* ---- the callbacks */
static inline int setdesc_conf_instance(const SetdescList *l, const SetdescConfOpts *o)
{
    int fails = 0;
    const SetdescItem *it = NULL;
    uint32_t i, k, max_id = 0, has_dyn = 0;
    char buf[SETDESC__TBUF];
    SETDESC__CHECK(l && setdesc_conf_accepts(l), "list not usable by a v1 consumer");
    if (!l || !setdesc_conf_accepts(l)) return fails;
    SETDESC__CHECK(l->get && l->set && l->get_text && l->set_text && l->state,
                   "instance list lacks get, set, get_text, set_text or state");
    if (!(l->get && l->set && l->get_text && l->set_text && l->state)) return fails;
    for (i = 0; i < l->count; i++) {
        const SetdescItem *p = SETDESC_ITEM_AT(l, i);
        if (p->id > max_id) max_id = p->id;
        if (p->type == SETDESC_DYNENUM) has_dyn = 1;
    }
    SETDESC__CHECK(!has_dyn || l->choices, "list has a DYNENUM item but no choices callback");
    if (l->generation) {
        uint32_t g1 = l->generation(l->ctx), g2 = l->generation(l->ctx);
        SETDESC__CHECK(g1 == g2, "generation moved with no change (%u, %u)", (unsigned)g1, (unsigned)g2);
    }
    /* unknown id and NULL pointers */
    if (max_id < UINT32_MAX) {
        uint32_t bad = max_id + 1;
        int32_t v = 0;
        SetdescState s;
        SETDESC__CHECK(l->get(l->ctx, bad, &v) == SETDESC_E_INVALID, "get(unknown id %u) not E_INVALID", (unsigned)bad);
        SETDESC__CHECK(l->set(l->ctx, bad, 0, SETDESC_ORIGIN_MENU) == SETDESC_E_INVALID, "set(unknown id) not E_INVALID");
        SETDESC__CHECK(l->get_text(l->ctx, bad, buf, 256) == SETDESC_E_INVALID, "get_text(unknown id) not E_INVALID");
        SETDESC__CHECK(l->set_text(l->ctx, bad, "0", SETDESC_ORIGIN_INI) == SETDESC_E_INVALID,
                       "set_text(unknown id) not E_INVALID");
        SETDESC__CHECK(setdesc__state(l, bad, &s) == SETDESC_E_INVALID, "state(unknown id) not E_INVALID");
    }
    for (i = 0; i < l->count; i++) {
        SetdescState s;
        int32_t start = INT32_MIN, r;
        int over = 0;
        it = SETDESC_ITEM_AT(l, i);
        r = setdesc__state(l, it->id, &s);
        SETDESC__CHECK(r == SETDESC_OK, "state = %d", (int)r);
        SETDESC__CHECK(r != SETDESC_OK || (s.locked <= 1 && s.pending <= 1 && s.available <= 1 && s.reserved == 0),
                       "state fields not 0/1 (locked %u pending %u available %u reserved %u)", (unsigned)s.locked,
                       (unsigned)s.pending, (unsigned)s.available, (unsigned)s.reserved);
        SETDESC__CHECK(r != SETDESC_OK || s.pending == 0, "fresh instance reports pending");
        SETDESC__CHECK(l->state(l->ctx, it->id, NULL) == SETDESC_E_INVALID, "state(NULL) not E_INVALID");
        {   /* a state struct shorter than v1 is refused */
            SetdescState small;
            memset(&small, 0, sizeof small);
            small.size = 4;
            SETDESC__CHECK(l->state(l->ctx, it->id, &small) == SETDESC_E_INVALID, "state(size 4) not E_INVALID");
        }
        /* get_text: length needed, never past n */
        r = setdesc__text(l, it->id, buf, 0, &over);
        SETDESC__CHECK(r >= 0 && !over, "get_text(n = 0) = %d%s", (int)r, over ? " (wrote)" : "");
        if (r >= 1) {
            int32_t r1 = setdesc__text(l, it->id, buf, 1, &over);
            SETDESC__CHECK(r1 == r && buf[0] == 0 && !over, "get_text(n = 1) = %d (want %d, \"\")", (int)r1, (int)r);
        }
        if (r >= 0 && r < 256) {
            int32_t r2 = setdesc__text(l, it->id, buf, 256, &over);
            SETDESC__CHECK(r2 == r && (int32_t)strlen(buf) == r && !over, "get_text length %d, needed %d",
                           (int)r2, (int)r);
        }
        if (it->type == SETDESC_ACTION) {
            int32_t v = 0;
            SETDESC__CHECK(l->get(l->ctx, it->id, &v) == SETDESC_OK && v == 0, "ACTION get = %d, want 0", (int)v);
            SETDESC__CHECK(l->set(l->ctx, it->id, 2, SETDESC_ORIGIN_MENU) == SETDESC_E_RANGE, "ACTION set(2) not E_RANGE");
            if (o && o->run_actions)
                SETDESC__CHECK(setdesc__stored_ok(l->set(l->ctx, it->id, 1, SETDESC_ORIGIN_MENU)), "ACTION set(1) failed");
            continue;
        }
        if (it->type == SETDESC_STRING) {
            int32_t v = 0;
            char start_text[SETDESC__TBUF];
            SETDESC__CHECK(l->get(l->ctx, it->id, &v) == SETDESC_E_INVALID, "STRING get not E_INVALID (wrong type)");
            SETDESC__CHECK(l->set(l->ctx, it->id, 0, SETDESC_ORIGIN_MENU) == SETDESC_E_INVALID,
                           "STRING set not E_INVALID (wrong type)");
            r = setdesc__text(l, it->id, start_text, 255, &over);
            SETDESC__CHECK(r >= 0 && r < 255 && strcmp(start_text, it->def_text ? it->def_text : "") == 0,
                           "fresh STRING text is not def_text");
            if (r >= 0 && r < 255) {
                char tmp[SETDESC__TBUF];
                const char *probe = "setdesc conf probe/\xc3\xa9";   /* UTF-8 must survive */
                SETDESC__CHECK(setdesc__stored_ok(l->set_text(l->ctx, it->id, probe, SETDESC_ORIGIN_INI)),
                               "STRING set_text failed");
                r = setdesc__text(l, it->id, tmp, 255, &over);
                SETDESC__CHECK(r >= 0 && strcmp(tmp, probe) == 0, "STRING text did not round trip");
                SETDESC__CHECK(setdesc__stored_ok(l->set_text(l->ctx, it->id, start_text, SETDESC_ORIGIN_INI)),
                               "STRING restore failed");
            }
            continue;
        }
        SETDESC__CHECK(l->get(l->ctx, it->id, NULL) == SETDESC_E_INVALID, "get(NULL) not E_INVALID");
        SETDESC__CHECK(l->set_text(l->ctx, it->id, NULL, SETDESC_ORIGIN_INI) == SETDESC_E_INVALID,
                       "set_text(NULL) not E_INVALID");
        r = l->get(l->ctx, it->id, &start);
        SETDESC__CHECK(r == SETDESC_OK, "get = %d", (int)r);
        if (r != SETDESC_OK) continue;
        if (it->type != SETDESC_DYNENUM)
            SETDESC__CHECK(start == it->def, "fresh value %d, default %d", (int)start, (int)it->def);
        switch (it->type) {
        case SETDESC_BOOL:
            fails += setdesc__set_and_read(l, it, 0, "0", o);
            fails += setdesc__set_and_read(l, it, 1, "1", o);
            fails += setdesc__refused(l, it, 2, o);
            fails += setdesc__refused(l, it, -1, o);
            fails += setdesc__refused_text(l, it, "maybe", o);
            fails += setdesc__set_and_read(l, it, start, NULL, o);
            fails += setdesc__check_restart(l, it, start, !start, o);
            break;
        case SETDESC_INT: {
            int32_t probes[4];
            char want[64];
            uint32_t np = 0, q;
            probes[np++] = it->min;
            probes[np++] = it->max - (int32_t)(((int64_t)it->max - it->min) % (it->step >= 1 ? it->step : 1));
            if ((int64_t)it->min + it->step <= it->max) probes[np++] = it->min + it->step;
            probes[np++] = it->def;
            for (q = 0; q < np; q++) {
                setdesc_conf_int_text(probes[q], it->scale, want, sizeof want);
                fails += setdesc__set_and_read(l, it, probes[q], want, o);
            }
            if (it->max < INT32_MAX) fails += setdesc__refused(l, it, it->max + 1, o);
            if (it->min > INT32_MIN) fails += setdesc__refused(l, it, it->min - 1, o);
            if (it->step > 1) fails += setdesc__refused(l, it, it->min + 1, o);
            fails += setdesc__refused_text(l, it, "not_a_number", o);
            fails += setdesc__set_and_read(l, it, start, NULL, o);
            fails += setdesc__check_restart(l, it, start, start == it->min ? probes[1] : it->min, o);
            break;
        }
        case SETDESC_ENUM: {
            int32_t nonchoice = INT32_MIN;
            for (k = 0; it->choices && k < it->choice_count; k++) {
                int32_t g = INT32_MIN;
                r = l->set_text(l->ctx, it->id, it->choices[k].text, SETDESC_ORIGIN_INI);
                SETDESC__CHECK(setdesc__stored_ok(r) && l->get(l->ctx, it->id, &g) == SETDESC_OK &&
                               g == it->choices[k].value, "choice text '%s' parses to %d, want %d",
                               it->choices[k].text, (int)g, (int)it->choices[k].value);
                fails += setdesc__set_and_read(l, it, it->choices[k].value, it->choices[k].text, o);
            }
            for (;;) {                          /* the smallest value that is no choice */
                int taken = 0;
                for (k = 0; it->choices && k < it->choice_count; k++) if (it->choices[k].value == nonchoice) taken = 1;
                if (!taken || nonchoice == INT32_MAX) break;
                nonchoice++;
            }
            fails += setdesc__refused(l, it, nonchoice, o);
            fails += setdesc__refused_text(l, it, "zz_no_such_choice", o);
            fails += setdesc__set_and_read(l, it, start, NULL, o);
            if (it->choices && it->choice_count > 1)
                fails += setdesc__check_restart(l, it, start, it->choices[0].value == start ?
                                                it->choices[1].value : it->choices[0].value, o);
            break;
        }
        case SETDESC_DYNENUM: {
            uint32_t n = 0, cap;
            SetdescDynChoice *dc;
            char start_text[SETDESC__TBUF];
            r = setdesc__text(l, it->id, start_text, 255, &over);
            SETDESC__CHECK(r >= 0 && r < 255, "DYNENUM get_text = %d", (int)r);
            SETDESC__CHECK(r < 0 || r >= 255 || strcmp(start_text, it->def_text ? it->def_text : "") == 0,
                           "fresh DYNENUM text '%s' is not def_text", start_text);
            if (!l->choices || r < 0 || r >= 255) break;
            r = l->choices(l->ctx, it->id, NULL, 0, &n);
            SETDESC__CHECK(r == SETDESC_OK, "choices(cap 0) = %d", (int)r);
            SETDESC__CHECK(l->choices(l->ctx, it->id, NULL, 0, NULL) == SETDESC_E_INVALID, "choices(n NULL) not E_INVALID");
            if (r != SETDESC_OK || n == 0) break;
            cap = n;
            dc = (SetdescDynChoice *)calloc((size_t)cap + 1, sizeof *dc);
            if (!dc) break;
            memset(&dc[cap], 0x5a, sizeof dc[cap]);
            r = l->choices(l->ctx, it->id, dc, cap, &n);
            SETDESC__CHECK(r == SETDESC_OK && n == cap, "choices(cap %u) = %d, n %u", (unsigned)cap, (int)r,
                           (unsigned)n);
            SETDESC__CHECK(dc[cap].value == 0x5a5a5a5a, "choices wrote past cap");
            for (k = 0; k < cap && k < n; k++) {
                char t[SETDESC__TBUF];
                SETDESC__CHECK(memchr(dc[k].label, 0, sizeof dc[k].label) && memchr(dc[k].text, 0, sizeof dc[k].text),
                               "dynamic choice %u not NUL-terminated", (unsigned)k);
                dc[k].text[sizeof dc[k].text - 1] = 0;
                r = l->set_text(l->ctx, it->id, dc[k].text, SETDESC_ORIGIN_MENU);
                SETDESC__CHECK(setdesc__stored_ok(r), "set_text(dynamic choice '%s') = %d", dc[k].text, (int)r);
                r = setdesc__text(l, it->id, t, 255, &over);
                SETDESC__CHECK(r >= 0 && strcmp(t, dc[k].text) == 0, "dynamic choice '%s' reads back as '%s'",
                               dc[k].text, r >= 0 ? t : "?");
                {
                    int32_t g = INT32_MIN;
                    SETDESC__CHECK(l->get(l->ctx, it->id, &g) == SETDESC_OK && g == dc[k].value,
                                   "dynamic choice '%s': get = %d, want its value %d", dc[k].text, (int)g,
                                   (int)dc[k].value);
                }
                if (cap > 1 && k == 0) {        /* cap below the count: fills cap, still reports the count */
                    uint32_t n1 = 0;
                    SetdescDynChoice one;
                    SETDESC__CHECK(l->choices(l->ctx, it->id, &one, 1, &n1) == SETDESC_OK && n1 == cap,
                                   "choices(cap 1) n = %u, want %u", (unsigned)n1, (unsigned)cap);
                }
            }
            {   /* a value that is no current choice is refused */
                int32_t nonchoice = INT32_MIN + 1;
                for (;;) {
                    int taken = 0;
                    for (k = 0; k < cap && k < n; k++) if (dc[k].value == nonchoice) taken = 1;
                    if (!taken || nonchoice == INT32_MAX) break;
                    nonchoice++;
                }
                fails += setdesc__refused(l, it, nonchoice, o);
            }
            SETDESC__CHECK(setdesc__stored_ok(l->set_text(l->ctx, it->id, start_text, SETDESC_ORIGIN_INI)),
                           "DYNENUM restore failed");
            free(dc);
            break;
        }
        default:
            break;
        }
        if (it->type != SETDESC_DYNENUM && l->choices)
            SETDESC__CHECK(l->choices(l->ctx, it->id, NULL, 0, &k) == SETDESC_E_INVALID,
                           "choices on a non-DYNENUM item not E_INVALID");
        {
            int32_t end = INT32_MIN;
            l->get(l->ctx, it->id, &end);
            SETDESC__CHECK(end == start, "value not put back (%d, start %d)", (int)end, (int)start);
        }
    }
    return fails;
}

/* ---- several lists of one port */
static inline int setdesc_conf_lists(const SetdescList *const *lists, uint32_t n, const SetdescConfOpts *o)
{
    int fails = 0;
    uint32_t a, b, i, j;
    for (a = 0; a < n; a++)
        for (b = a + 1; b < n; b++) {
            const SetdescList *l = lists[a], *m = lists[b];
            const SetdescItem *it = NULL;
            int same_sec;
            if (!setdesc_conf_accepts(l) || !setdesc_conf_accepts(m)) continue;
            same_sec = setdesc__streq(l->section, m->section) && setdesc__streq(l->variant, m->variant);
            for (i = 0; i < l->count; i++)
                for (j = 0; j < m->count; j++) {
                    const SetdescItem *x = SETDESC_ITEM_AT(l, i), *y = SETDESC_ITEM_AT(m, j);
                    it = x;
                    if (same_sec)
                        SETDESC__CHECK(!setdesc__streq(x->key, y->key), "key also in list %s/%s", m->owner, m->section);
                    /* variant lists repeat their base list's env names on purpose (env reaches the base only) */
                    if (!l->variant && !m->variant)
                        SETDESC__CHECK(!x->env || !setdesc__streq(x->env, y->env), "env suffix %s also in list %s/%s",
                                       x->env, m->owner, m->section);
                }
        }
    return fails;
}

static inline int setdesc_conf_list(const SetdescList *st, const SetdescList *in, const SetdescConfOpts *o)
{
    int fails = setdesc_conf_table(st, o);
    if (in && in != st) fails += setdesc_conf_table(in, o) + setdesc_conf_static_vs_instance(st, in, o);
    if (in) fails += setdesc_conf_instance(in, o);
    return fails;
}

/* ---- threads */
#ifdef SETDESC_CONF_THREADS
#include <pthread.h>
#include <time.h>
typedef struct SetdescConfThr {
    const SetdescList *l;
    const SetdescConfOpts *o;
    volatile int stop;
    int errors;
    uint64_t max_set_us;
} SetdescConfThr;
static inline uint64_t setdesc__now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
/* CPU time of the calling thread: a set() that does device work burns CPU (or blocks on it, which the wall check below
   sees); a set() that was merely preempted on a loaded box burns none */
static inline uint64_t setdesc__thread_cpu_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
static inline int setdesc__stopped(SetdescConfThr *t) { return __atomic_load_n(&t->stop, __ATOMIC_ACQUIRE); }
static inline void *setdesc__reader(void *arg)
{
    SetdescConfThr *t = (SetdescConfThr *)arg;
    char buf[256];
    while (!setdesc__stopped(t)) {
        uint32_t i;
        for (i = 0; i < t->l->count; i++) {
            const SetdescItem *it = SETDESC_ITEM_AT(t->l, i);
            int32_t v;
            SetdescState s;
            int32_t r;
            if (it->type != SETDESC_STRING && t->l->get(t->l->ctx, it->id, &v) != SETDESC_OK)
                __atomic_add_fetch(&t->errors, 1, __ATOMIC_RELAXED);
            memset(&s, 0, sizeof s);
            s.size = (uint32_t)sizeof s;
            if (t->l->state(t->l->ctx, it->id, &s) != SETDESC_OK) __atomic_add_fetch(&t->errors, 1, __ATOMIC_RELAXED);
            r = t->l->get_text(t->l->ctx, it->id, buf, sizeof buf);
            if (r < 0) __atomic_add_fetch(&t->errors, 1, __ATOMIC_RELAXED);
            if (t->l->generation) (void)t->l->generation(t->l->ctx);
        }
    }
    return NULL;
}
static inline void *setdesc__ticker(void *arg)
{
    SetdescConfThr *t = (SetdescConfThr *)arg;
    while (!setdesc__stopped(t)) {
        struct timespec ts = {0, 200000};
        if (t->o && t->o->tick) t->o->tick(t->o->user);
        nanosleep(&ts, NULL);
    }
    return NULL;
}
static inline int setdesc_conf_threads(const SetdescList *l, const SetdescConfOpts *o)
{
    int fails = 0;
    const SetdescItem *it = NULL;
    SetdescConfThr t;
    pthread_t rd[2], tk;
    uint64_t end, bound = (o && o->set_bound_us) ? o->set_bound_us : 20000u;
    uint32_t round = 0;
    uint64_t calls = 0, slow = 0;
    SETDESC__CHECK(l && setdesc_conf_accepts(l) && l->get && l->set && l->state && l->get_text, "list not usable");
    if (fails) return fails;
    memset(&t, 0, sizeof t);
    t.l = l;
    t.o = o;
    pthread_create(&rd[0], NULL, setdesc__reader, &t);
    pthread_create(&rd[1], NULL, setdesc__reader, &t);
    pthread_create(&tk, NULL, setdesc__ticker, &t);
    end = setdesc__now_us() + 1000u * (uint64_t)((o && o->thread_ms) ? o->thread_ms : 200u);
    while (setdesc__now_us() < end) {
        uint32_t i;
        for (i = 0; i < l->count; i++) {
            const SetdescItem *p = SETDESC_ITEM_AT(l, i);
            int32_t v, r;
            uint64_t t0, c0, dt, dc;
            if (p->type == SETDESC_BOOL) v = (int32_t)(round & 1u);
            else if (p->type == SETDESC_INT) v = (round & 1u) ? p->min : p->def;
            else if (p->type == SETDESC_ENUM && p->choices) v = p->choices[round % p->choice_count].value;
            else continue;
            t0 = setdesc__now_us();
            c0 = setdesc__thread_cpu_us();
            r = l->set(l->ctx, p->id, v, SETDESC_ORIGIN_MENU);
            dc = setdesc__thread_cpu_us() - c0;
            dt = setdesc__now_us() - t0;
            if (dt > t.max_set_us) t.max_set_us = dt;
            calls++;
            if (dt > bound) slow++;
            it = p;
            SETDESC__CHECK(setdesc__stored_ok(r), "threads: set(%d) = %d", (int)v, (int)r);
            /* CPU time: strict (a loaded box cannot add CPU time to a set that does none) */
            SETDESC__CHECK(dc <= bound, "threads: set used %llu us of CPU (bound %llu): device work inside set?",
                           (unsigned long long)dc, (unsigned long long)bound);
        }
        round++;
    }
    __atomic_store_n(&t.stop, 1, __ATOMIC_RELEASE);
    pthread_join(rd[0], NULL);
    pthread_join(rd[1], NULL);
    pthread_join(tk, NULL);
    it = NULL;
    /* wall time: a loaded box preempts a few calls past the bound (random, rare); a set that blocks on device work or a
       lock held across it is slow on a large share of calls. Fail when more than a quarter of the calls were slow. */
    SETDESC__CHECK(slow * 4u <= calls, "threads: %llu of %llu set calls took over %llu us wall (max %llu): device work or a long lock inside set?",
                   (unsigned long long)slow, (unsigned long long)calls, (unsigned long long)bound, (unsigned long long)t.max_set_us);
    SETDESC__CHECK(t.errors == 0, "threads: %d reader calls failed", t.errors);
    for (round = 0; round < l->count; round++) {   /* back to the defaults */
        const SetdescItem *p = SETDESC_ITEM_AT(l, round);
        if (p->type == SETDESC_BOOL || p->type == SETDESC_INT || p->type == SETDESC_ENUM)
            l->set(l->ctx, p->id, p->def, SETDESC_ORIGIN_DEFAULT);
    }
    if (o && o->tick) o->tick(o->user);
    return fails;
}
#endif /* SETDESC_CONF_THREADS */

#undef SETDESC__CHECK

#ifdef __cplusplus
}
#endif

#endif /* SETDESC_CONFORMANCE_H_V1 */
