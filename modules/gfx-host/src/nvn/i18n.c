// The UI string tables at run time: see i18n.h.
// SPDX-License-Identifier: MIT
#include "i18n.h"
#include <stdio.h>
#include <string.h>

static int active = -1;        // index into gfxhost__i18n_tables; -1: English (written by gfxhost__i18n_set, read anywhere)
static uint32_t epoch;

static uint32_t fnv1a(const char *s) {   // (the same hash as tools/i18n_gen.c)
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
static const char *lookup(int li, const char *key) {
    if (li < 0 || li >= gfxhost__i18n_ntables) return NULL;
    const GfxhostI18nLang *L = &gfxhost__i18n_tables[li];
    uint32_t h = fnv1a(key);
    int lo = 0, hi = L->n - 1;
    while (lo <= hi) {   // (sorted by hash, then key)
        int m = (lo + hi) / 2;
        const GfxhostI18nEnt *e = &L->ents[m];
        int c = e->hash != h ? (e->hash < h ? -1 : 1) : strcmp(gfxhost__i18n_blob + e->key, key);
        if (!c) return gfxhost__i18n_blob + e->text;
        if (c < 0) lo = m + 1;
        else hi = m - 1;
    }
    return NULL;
}
static const char *english(const char *key) {   // the key, less a "ctx|" prefix (lower-case letters, digits, '_')
    const char *p = key;
    while ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_') p++;
    return *p == '|' && p > key ? p + 1 : key;
}
static int lang_index(const char *code) {
    for (int i = 0; code && i < gfxhost__i18n_ntables; i++)
        if (!strcmp(gfxhost__i18n_tables[i].code, code)) return i;
    return -1;
}
static const char *tr_at(int li, const char *key) {
    if (!key) return "";
    const char *t = lookup(li, key);
    return t ? t : english(key);
}
const char *gfxhost__tr(const char *key) { return tr_at(__atomic_load_n(&active, __ATOMIC_ACQUIRE), key); }
const char *gfxhost__tr_in(const char *code, const char *key) { return tr_at(lang_index(code), key); }

bool gfxhost__i18n_set(const char *code) {
    int li = -1;
    if (!code || strcmp(code, "en")) {
        li = lang_index(code);
        if (li < 0) return false;
    }
    if (__atomic_exchange_n(&active, li, __ATOMIC_ACQ_REL) != li) __atomic_add_fetch(&epoch, 1, __ATOMIC_RELEASE);
    return true;
}
const char *gfxhost__i18n_lang(void) {
    int li = __atomic_load_n(&active, __ATOMIC_ACQUIRE);
    return li >= 0 && li < gfxhost__i18n_ntables ? gfxhost__i18n_tables[li].code : "en";
}
uint32_t gfxhost__i18n_epoch(void) { return __atomic_load_n(&epoch, __ATOMIC_ACQUIRE); }

static const char *short_at(int li, const char *key) {   // (only the language's own short form: never another language's)
    char k[256];
    if (!key || snprintf(k, sizeof k, "short|%s", key) >= (int)sizeof k) return NULL;
    return lookup(li < 0 ? lang_index("en") : li, k);
}
const char *gfxhost__tr_short(const char *key) { return short_at(__atomic_load_n(&active, __ATOMIC_ACQUIRE), key); }
const char *gfxhost__tr_short_in(const char *code, const char *key) { return short_at(code && strcmp(code, "en") ? lang_index(code) : -1, key); }

// ---- the Language row (plan 5)
const GfxhostI18nName gfxhost__i18n_names[] = {
    {"en", "English"}, {"de", "Deutsch"}, {"fr", "Fran\u00e7ais"}, {"es", "Espa\u00f1ol"}, {"it", "Italiano"},
    {"pt", "Portugu\u00eas"}, {"nl", "Nederlands"}, {"pl", "Polski"}, {NULL, NULL},
};
const char *gfxhost__i18n_name(const char *code) {
    for (const GfxhostI18nName *n = gfxhost__i18n_names; code && n->code; n++)
        if (!strcmp(n->code, code)) return n->name;
    return code ? code : "";
}
const char *gfxhost__i18n_detect_from(const char *lc_all, const char *lc_messages, const char *lang) {
    const char *v = lc_all && *lc_all ? lc_all : lc_messages && *lc_messages ? lc_messages : lang;
    if (!v || !*v) return "en";
    char c[3] = {0};   // (the language part: two letters, then the end or one of _ . @ -; "C", "POSIX" and the rest: en)
    for (int i = 0; i < 2; i++) {
        char ch = v[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        if (ch < 'a' || ch > 'z') return "en";
        c[i] = ch;
    }
    if (v[2] && !strchr("_.@-", v[2])) return "en";
    for (const GfxhostI18nName *n = gfxhost__i18n_names; n->code; n++)
        if (!strcmp(n->code, c)) return n->code;
    return "en";
}
static char os_locale[64];   // (the port side's NXGLUE_DEBUG_FACT=os_locale: the core never reads the environment, F5.4)
void gfxhost__i18n_set_os_locale(const char *v) { snprintf(os_locale, sizeof os_locale, "%s", v ? v : ""); }
const char *gfxhost__i18n_detect(void) { return gfxhost__i18n_detect_from(os_locale, NULL, NULL); }
const char *gfxhost__i18n_apply(const char *choice) {
    bool aut = !choice || !*choice || !strcmp(choice, "auto");
    const char *code = aut ? gfxhost__i18n_detect() : choice;
    if (!gfxhost__i18n_set(code)) {
        static char last[8];   // (one line per change of the wish, not per frame)
        if (strncmp(last, code, sizeof last - 1)) {
            snprintf(last, sizeof last, "%s", code);
            fprintf(stderr, "[i18n] language %s%s: no table yet, English shown\n", code, aut ? " (from the OS locale)" : "");
        }
        gfxhost__i18n_set("en");
    }
    return gfxhost__i18n_lang();
}

// ---- the positional formatter (plan 3.2)
typedef struct { char *o; size_t n, w; } Out;
static void put(Out *b, const char *s, size_t l) {
    for (size_t i = 0; i < l; i++) {
        if (b->w + 1 >= b->n) return;
        b->o[b->w++] = s[i];
    }
}
static void cut_utf8(Out *b) {   // (the output was cut: drop a partial UTF-8 sequence at its end)
    size_t w = b->w, k = 0;
    while (k < w && k < 4 && ((unsigned char)b->o[w - 1 - k] & 0xC0) == 0x80) k++;
    if (k < w) {
        unsigned char lead = (unsigned char)b->o[w - 1 - k];
        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (need != k + 1) b->w = w - 1 - k;
    }
}
// -1: a type mismatch or a slot that is not positional
static long fmt_run(Out *b, const char *fmt, const GfxhostArg *a, int na) {
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { put(b, p, 1); continue; }
        p++;
        if (*p == '%') { put(b, "%", 1); continue; }
        const char *q = p;
        int k = 0;
        while (*p >= '0' && *p <= '9') k = k * 10 + (*p++ - '0');
        if (*p != '$' || k < 1) {   // (a % that is not a slot: "25% of display" keeps it as written)
            put(b, "%", 1);
            p = q - 1;
            continue;
        }
        p++;
        int prec = -1;
        if (*p == '.') {
            prec = 0, p++;
            while (*p >= '0' && *p <= '9') prec = prec * 10 + (*p++ - '0');
        }
        char t = *p;
        if (t != 's' && t != 'd' && t != 'f') return -1;
        if (k > na) continue;   // (a slot with no argument prints nothing)
        const GfxhostArg *x = &a[k - 1];
        if (x->t != t) return -1;
        char num[64];
        if (t == 's') { const char *s = x->s ? x->s : ""; put(b, s, strlen(s)); }
        else if (t == 'd') { snprintf(num, sizeof num, "%ld", x->d); put(b, num, strlen(num)); }
        else { snprintf(num, sizeof num, "%.*f", prec < 0 ? 6 : prec, x->f); put(b, num, strlen(num)); }
    }
    return 0;
}
size_t gfxhost__fmt(char *out, size_t n, const char *fmt, const GfxhostArg *a, int na) {
    if (!out || !n) return 0;
    Out b = {out, n, 0};
    long r = fmt_run(&b, fmt ? fmt : "", a, na);
    if (b.w + 1 >= n) cut_utf8(&b);
    out[b.w] = 0;
    return r < 0 ? (size_t)-1 : b.w;
}
size_t gfxhost__trf(char *out, size_t n, const char *key, const GfxhostArg *a, int na) {
    size_t w = gfxhost__fmt(out, n, gfxhost__tr(key), a, na);
    if (w != (size_t)-1) return w;
    static int logged;
    if (!__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED)) fprintf(stderr, "[i18n] %s: \"%s\": slot types differ; English used\n", gfxhost__i18n_lang(), key);
    w = gfxhost__fmt(out, n, english(key), a, na);
    return w == (size_t)-1 ? (out && n ? (out[0] = 0, 0) : 0) : w;
}
