// src/front/menu.c: the standard Audio and System menu rows (CONTRACTS 6.1, r4), one instance's values, and the
// language and region the game sees (6.2). One table for every port: the rows of src/settings/settings.tsv with an
// audience, generated as menu_rows.inc by tools/gen_menu.sh (make settings-doc; settings-check fails when stale).
// Language and region tables: the codes and the region rule the v0.2.x ports served before (MIT);
// the console language list order is the SDK's SetLanguage order as libnx documents it (ISC).
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

typedef struct { const char *text, *label; } Choice;
typedef struct MenuDef {
    uint32_t section, type, audience, live;
    const char *name, *env, *label, *unit, *help, *def_text;
    int32_t min, max, step, def;
    const Choice *ch;
    uint32_t nch;
} MenuDef;
// The order inside a section is the table's order.
#include "menu_rows.inc"
#define NCH(a) (uint32_t)(sizeof(a) / sizeof(a)[0])
// Button prompts (r13): Positional is the last value every player sees; "Console font" (console) comes after it and is
// listed only when the player's dump has the console's button font (syshost_menu_rows hides it otherwise), so the
// values' numbers never move.
#define BTN_CONSOLE 6
_Static_assert(NCH(k_ch_button_prompts) == BTN_CONSOLE + 1, "BTN_CONSOLE");   // (console: the last choice)
_Static_assert(M_COUNT <= SYSHOST_MENU_MAX_ROWS, "SYSHOST_MENU_MAX_ROWS");
#define ROW_V1_SIZE (offsetof(SyshostMenuRow, choice_count) + sizeof(uint32_t))

static void fill(int m, int pos, SyshostMenuRow *r) {
    const MenuDef *d = &k_menu[m];
    SyshostMenuRow o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o, o.section = d->section, o.order = d->section * 100u + (uint32_t)pos, o.setting = m;
    o.name = d->name, o.label = d->label, o.help = d->help, o.unit = d->unit, o.type = d->type;
    o.audience = d->audience, o.live = d->live, o.min = d->min, o.max = d->max, o.step = d->step, o.def = d->def, o.scale = 1;
    o.choice_count = d->nch, o.page = d->section == SYSHOST_MENU_AUDIO ? "audio" : "system", o.env = d->env, o.def_text = d->def_text;
    uint32_t keep = r->size < sizeof o ? r->size : (uint32_t)sizeof o;
    memcpy(r, &o, keep);
    r->size = keep;
}

int syshost_menu_rows_all(int section, SyshostMenuRow *out, int cap, int *count) {
    if (!count || cap < 0 || (cap && !out) || section < SYSHOST_MENU_ALL || section >= SYSHOST_MENU_SECTIONS) return SYSHOST_E_INVALID;
    for (int i = 0; i < cap; i++) if (out[i].size < ROW_V1_SIZE) return SYSHOST_E_INVALID;
    int n = 0, pos[SYSHOST_MENU_SECTIONS] = {0};
    for (int m = 0; m < M_COUNT; m++) {
        int p = ++pos[k_menu[m].section];
        if (section != SYSHOST_MENU_ALL && (uint32_t)section != k_menu[m].section) continue;
        if (n < cap) fill(m, p, &out[n]);
        n++;
    }
    *count = n;
    return n > cap ? SYSHOST_E_LIMIT : SYSHOST_OK;
}
int syshost_menu_rows(SyshostInstance *inst, int section, SyshostMenuRow *out, int cap, int *count) {
    if (!inst) return SYSHOST_E_INVALID;
    int rc = syshost_menu_rows_all(section, out, cap, count);
    if (rc != SYSHOST_OK) return rc;
    // "Console font" only with a dump that has the console's button font
    int has_ext = -1;
    for (int i = 0; i < *count; i++)
        if (out[i].setting == M_BUTTON_PROMPTS && SYSHOST_HAS(&out[i], SyshostMenuRow, choice_count)) {
            if (has_ext < 0) has_ext = syshost__pl_dump_has_ext(inst);
            if (!has_ext) out[i].choice_count = BTN_CONSOLE;
            if (out[i].max >= BTN_CONSOLE && !has_ext) out[i].max = BTN_CONSOLE - 1;
        }
    return SYSHOST_OK;
}
int syshost_menu_choice(const SyshostMenuRow *row, int k, int32_t *value, const char **label, const char **text) {
    if (!row || row->size < ROW_V1_SIZE || row->setting < 0 || row->setting >= M_COUNT) return SYSHOST_E_INVALID;
    const MenuDef *d = &k_menu[row->setting];
    if (d->type != SYSHOST_SET_CHOICE || k < 0 || (uint32_t)k >= d->nch) return SYSHOST_E_INVALID;
    if (value) *value = k;
    if (label) *label = d->ch[k].label;
    if (text) *text = d->ch[k].text;
    return SYSHOST_OK;
}

// ---- text forms
static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}
// 0 ok (*v set), -1 not a form of the row
static int parse(const MenuDef *d, const char *t, int32_t *v) {
    while (*t == ' ' || *t == '\t') t++;
    switch (d->type) {
    case SYSHOST_SET_BOOL:
        if (!strcmp(t, "1") || ieq(t, "on") || ieq(t, "true") || ieq(t, "yes")) return *v = 1, 0;
        if (!strcmp(t, "0") || ieq(t, "off") || ieq(t, "false") || ieq(t, "no")) return *v = 0, 0;
        return -1;
    case SYSHOST_SET_INT: {
        char *e;
        double x = strtod(t, &e);
        if (e == t) return -1;
        int frac = memchr(t, '.', (size_t)(e - t)) != NULL;
        while (*e == ' ') e++;
        if (d->unit && *e == '%' && !strcmp(d->unit, "%")) e++, frac = 0;   // ("100%": a percentage, even "62.5%")
        while (*e == ' ') e++;
        if (*e) return -1;
        if (frac) {
            if (!d->unit || strcmp(d->unit, "%")) return -1;   // (a fraction only on a "%" row)
            x *= 100.0;
        }
        long r = (long)(x < 0 ? x - 0.5 : x + 0.5);
        if (r < d->min || r > d->max) return -1;
        return *v = (int32_t)r, 0;
    }
    case SYSHOST_SET_CHOICE:
        for (uint32_t k = 0; k < d->nch; k++)
            if (ieq(t, d->ch[k].text) || ieq(t, d->ch[k].label)) return *v = (int32_t)k, 0;
        return -1;
    default: return -1;
    }
}
static int is_pct(const MenuDef *d) { return d->type == SYSHOST_SET_INT && d->unit && !strcmp(d->unit, "%"); }
// The text form is what the ini stores. A "%" row stores the v0.2.1 fraction (volume 80 % is "0.80"),
// so a v0.2.1 / RC binary that reads a newer ini gets the same level (it parses a float, 0..2); the menu shows 80%.
static void text_of(const SyshostInstance *inst, int m, char *buf, uint32_t n) {
    const MenuDef *d = &k_menu[m];
    int32_t v = inst->menu.v[m];
    if (d->type == SYSHOST_SET_DEVICE) snprintf(buf, n, "%s", inst->menu.device);
    else if (d->type == SYSHOST_SET_TEXT) snprintf(buf, n, "%s", inst->menu.user_name);
    else if (d->type == SYSHOST_SET_CHOICE) snprintf(buf, n, "%s", d->ch[v].text);
    else if (is_pct(d)) snprintf(buf, n, "%s%d.%02d", v < 0 ? "-" : "", abs((int)v) / 100, abs((int)v) % 100);
    else snprintf(buf, n, "%d", (int)v);
}
static int find(const char *name) {
    for (int m = 0; name && m < M_COUNT; m++) if (!strcmp(k_menu[m].name, name)) return m;
    return -1;
}
static void apply(SyshostInstance *inst, int m) {   // (under menu.lock; the effects sys-host owns)
    if (m == M_REVERB) syshost__audio_reverb(inst, inst->menu.v[m] != 0);
}
// A TEXT row's stored form: valid UTF-8 only (control characters and broken sequences dropped), cut at a whole
// character to SYSHOST_USER_NAME_MAX bytes (acc's nickname[0x20]), leading / trailing blanks trimmed; "" = the default.
static void text_clean(const char *in, char *out, size_t cap) {
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)in;
    while (*s == ' ' || *s == '\t') s++;
    while (*s) {
        unsigned c = *s;
        size_t k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        size_t j = 1;
        for (; k && j < k; j++) if ((s[j] & 0xC0) != 0x80) break;
        if (!k || j < k || (k == 2 && c < 0xC2)) { s++; continue; }   // (a broken or overlong lead: dropped)
        if (k == 1 && (c < 0x20 || c == 0x7F)) { s++; continue; }
        if (o + k > SYSHOST_USER_NAME_MAX || o + k >= cap) break;
        memcpy(out + o, s, k), o += k, s += k;
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}
static int store(SyshostInstance *inst, int m, const char *text, uint32_t origin) {
    const MenuDef *d = &k_menu[m];
    int32_t v = 0;
    char clean[SYSHOST_USER_NAME_MAX + 1];
    if (d->type == SYSHOST_SET_DEVICE) {
        if (strlen(text) >= SYSHOST_MENU_TEXT_SIZE) return SYSHOST_E_INVALID;
    } else if (d->type == SYSHOST_SET_TEXT) {
        text_clean(text, clean, sizeof clean);
        text = clean;
    } else if (parse(d, text, &v)) return SYSHOST_E_INVALID;
    pthread_mutex_lock(&inst->menu.lock);
    if (inst->menu.origin[m] == SYSHOST_ORIGIN_ENV && origin < SYSHOST_ORIGIN_ENV) {
        pthread_mutex_unlock(&inst->menu.lock);
        return SYSHOST_E_LOCKED;
    }
    if (d->type == SYSHOST_SET_DEVICE) snprintf(inst->menu.device, sizeof inst->menu.device, "%s", text);
    else if (d->type == SYSHOST_SET_TEXT) snprintf(inst->menu.user_name, sizeof inst->menu.user_name, "%s", *text ? text : d->def_text);
    else inst->menu.v[m] = v;
    inst->menu.origin[m] = origin;
    apply(inst, m);
    pthread_mutex_unlock(&inst->menu.lock);
    return SYSHOST_OK;
}

int syshost_menu_set(SyshostInstance *inst, const char *name, const char *text, uint32_t origin) {
    if (!inst || !name || !text || origin > SYSHOST_ORIGIN_ENV) return SYSHOST_E_INVALID;
    int m = find(name);
    if (m < 0) return SYSHOST_E_NOT_FOUND;
    int r = store(inst, m, text, origin);
    if (r == SYSHOST_OK && m == M_BUTTON_PROMPTS) syshost__pl_buttons_refresh(inst);   // (outside menu.lock)
    char t[SYSHOST_MENU_TEXT_SIZE];
    if (r == SYSHOST_OK && origin == SYSHOST_ORIGIN_MENU) {
        pthread_mutex_lock(&inst->menu.lock);
        text_of(inst, m, t, sizeof t);
        int32_t pv = inst->menu.v[m];
        pthread_mutex_unlock(&inst->menu.lock);
        if (is_pct(&k_menu[m])) syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] menu %s = %s (%d%%)", name, t, (int)pv);
        else syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] menu %s = %s", name, t);
    }
    return r;
}
int syshost_menu_get(SyshostInstance *inst, const char *name, int32_t *v, char *text, uint32_t n, uint32_t *origin) {
    if (!inst || !name) return SYSHOST_E_INVALID;
    int m = find(name);
    if (m < 0) return SYSHOST_E_NOT_FOUND;
    pthread_mutex_lock(&inst->menu.lock);
    if (v) *v = k_menu[m].type == SYSHOST_SET_DEVICE || k_menu[m].type == SYSHOST_SET_TEXT ? 0 : inst->menu.v[m];
    if (text && n) text_of(inst, m, text, n);
    if (origin) *origin = inst->menu.origin[m];
    pthread_mutex_unlock(&inst->menu.lock);
    return SYSHOST_OK;
}

void syshost__menu_init(SyshostInstance *inst) {
    pthread_mutex_init(&inst->menu.lock, NULL);
    for (int m = 0; m < M_COUNT; m++) inst->menu.v[m] = k_menu[m].def;
    snprintf(inst->menu.user_name, sizeof inst->menu.user_name, "%s", k_menu[M_USER_NAME].def_text);
    // the environment locks a row (NXGLUE_<X>: one env prefix); literal names for settings-check
    const char *env[M_COUNT] = {
        syshost__setting_env(inst, "NXGLUE_VOLUME"), syshost__setting_env(inst, "NXGLUE_AUDIO_DEVICE"),
        syshost__setting_env(inst, "NXGLUE_REVERB"), syshost__setting_env(inst, "NXGLUE_MOVIE_AUDIO"),
        syshost__setting_env(inst, "NXGLUE_GAME_LANGUAGE"), syshost__setting_env(inst, "NXGLUE_REGION"),
        syshost__setting_env(inst, "NXGLUE_SETUP_JOBS"), syshost__setting_env(inst, "NXGLUE_BUTTON_PROMPTS"),
        syshost__setting_env(inst, "NXGLUE_USER_NAME")};
    for (int m = 0; m < M_COUNT; m++) {
        if (env[m]) {
            if (store(inst, m, env[m], SYSHOST_ORIGIN_ENV) != SYSHOST_OK)
                syshost__log(inst, SYSHOST_LOG_WARN, "[syshost] %s: '%s' is not one of its forms, default kept", k_menu[m].env, env[m]);
            continue;
        }
        // no env value: the port profile's [hos] row is the port default (ORIGIN_PORT: the ini and the menu win)
        const char *pv = syshost__profile_get(k_menu[m].env);
        if (pv && store(inst, m, pv, SYSHOST_ORIGIN_PORT) != SYSHOST_OK)
            syshost__log(inst, SYSHOST_LOG_WARN, "[syshost] profile %s: '%s' is not one of its forms, default kept", k_menu[m].env, pv);
    }
    pthread_mutex_lock(&inst->menu.lock);
    apply(inst, M_REVERB);
    pthread_mutex_unlock(&inst->menu.lock);
}
void syshost__menu_destroy(SyshostInstance *inst) { pthread_mutex_destroy(&inst->menu.lock); }

// ---- the language and region the game sees (6.2)
// the console's language list (MakeLanguageCode index = SetLanguage)
static const char *const k_console_lang[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl",
                                             "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans",
                                             "zh-Hant", "pt-BR"};
static const char *const k_region_names[] = {"jpn", "usa", "eur", "aus", "chn", "kor", "twn"};
enum { R_JPN, R_USA, R_EUR, R_AUS, R_CHN, R_KOR, R_TWN, R_COUNT };
#define RB(r) (1u << ((r) + 1))   // (a game-locale region bit: the Region row's choice = SetRegion + 1)
#define ALL_REGIONS (((1u << R_COUNT) - 1u) << 1)
#define ALL_LANGS (((1u << (NCH(k_ch_game_language) - 1)) - 1u) << 1)

static int lang_index(const char *code) {   // the Language row choice of a code, 0 = none
    for (uint32_t k = 1; k < NCH(k_ch_game_language); k++) if (!strcmp(code, k_ch_game_language[k].text)) return (int)k;
    return 0;
}
// the region a language implies (the v0.2.x ports' rule): ja 0; en-US es-419 fr-CA pt-BR 1; en-GB fr de it es nl pt ru 2;
// zh-CN / zh-Hans 4; ko 5; zh-TW / zh-Hant 6; else 1
static int lang_region(const char *code) {
    static const struct { const char *code; int region; } map[] = {
        {"ja", 0}, {"en-US", 1}, {"es-419", 1}, {"fr-CA", 1}, {"pt-BR", 1}, {"en-GB", 2}, {"fr", 2}, {"de", 2},
        {"it", 2}, {"es", 2}, {"nl", 2}, {"pt", 2}, {"ru", 2}, {"zh-CN", 4}, {"zh-Hans", 4}, {"zh-TW", 6},
        {"zh-Hant", 6}, {"ko", 5}};
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (!strcmp(code, map[i].code)) return map[i].region;
    return 1;
}
// the regions where a menu language is a release language (a game that ships only these languages was released there)
static uint32_t lang_home_regions(int k) {
    const char *c = k_ch_game_language[k].text;
    if (!strcmp(c, "ja")) return RB(R_JPN);
    if (!strcmp(c, "en-US")) return RB(R_USA) | RB(R_EUR) | RB(R_AUS);
    if (!strcmp(c, "es") || !strcmp(c, "fr")) return RB(R_USA) | RB(R_EUR);
    if (!strcmp(c, "ko")) return RB(R_KOR);
    if (!strcmp(c, "zh-CN")) return RB(R_CHN);
    if (!strcmp(c, "zh-TW")) return RB(R_TWN);
    return RB(R_EUR);   // de it nl ru
}
// a two-letter country code -> SetRegion, -1 unknown
static int country_region(const char *cc) {
    static const struct { const char *cc; int region; } map[] = {
        {"JP", R_JPN}, {"US", R_USA}, {"CA", R_USA}, {"MX", R_USA}, {"BR", R_USA}, {"AR", R_USA}, {"CL", R_USA},
        {"CO", R_USA}, {"PE", R_USA}, {"AU", R_AUS}, {"NZ", R_AUS}, {"CN", R_CHN}, {"KR", R_KOR}, {"TW", R_TWN},
        {"HK", R_TWN}, {"MO", R_TWN}, {"GB", R_EUR}, {"UK", R_EUR}, {"IE", R_EUR}, {"FR", R_EUR}, {"DE", R_EUR},
        {"AT", R_EUR}, {"CH", R_EUR}, {"BE", R_EUR}, {"NL", R_EUR}, {"LU", R_EUR}, {"IT", R_EUR}, {"ES", R_EUR},
        {"PT", R_EUR}, {"RU", R_EUR}, {"PL", R_EUR}, {"CZ", R_EUR}, {"SK", R_EUR}, {"HU", R_EUR}, {"RO", R_EUR},
        {"BG", R_EUR}, {"GR", R_EUR}, {"SE", R_EUR}, {"NO", R_EUR}, {"DK", R_EUR}, {"FI", R_EUR}, {"IS", R_EUR},
        {"EU", R_EUR}};
    char u[3] = {(char)toupper((unsigned char)cc[0]), cc[0] ? (char)toupper((unsigned char)cc[1]) : 0, 0};
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) if (!strcmp(u, map[i].cc)) return map[i].region;
    return -1;
}

static const char *host_locale(const char *locale, const char **source) {
    const char *e = locale;
    *source = "setting";
    if (!e) {
        *source = "default";
#ifdef __linux__
        static const char *const v[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
        for (int i = 0; i < 3 && !e; i++) {
            const char *x = getenv(v[i]);
            if (x && *x) e = x, *source = v[i];
        }
#endif
    }
    return e;
}
static const char *host_language(const char *e) {
    if (!e || !*e || !strcmp(e, "C") || !strcmp(e, "POSIX")) return "en-US";
    char l[8] = {0};
    size_t n = 0;
    for (const char *p = e; *p && *p != '.' && *p != '@' && *p != '_' && *p != '-' && n < sizeof l - 1; p++) l[n++] = (char)tolower((unsigned char)*p);
    static const char *const same[] = {"ja", "ko", "ru", "nl", "de", "it", "fr", "es"};
    for (size_t i = 0; i < sizeof same / sizeof *same; i++) if (!strcmp(l, same[i])) return same[i];
    if (!strcmp(l, "zh")) {   // (TW / HK / Hant: traditional)
        const char *r = e + n + 1;
        return e[n] && (toupper((unsigned char)r[0]) == 'T' || toupper((unsigned char)r[0]) == 'H') ? "zh-TW" : "zh-CN";
    }
    return "en-US";
}
static int host_country_region(const char *e) {   // "en_GB.UTF-8" -> EUR; -1 when the locale names no known country
    if (!e) return -1;
    const char *p = e;
    while (*p && *p != '_' && *p != '-' && *p != '.' && *p != '@') p++;
    if (*p != '_' && *p != '-') return -1;
    p++;
    if (!isalpha((unsigned char)p[0]) || !isalpha((unsigned char)p[1]) || isalpha((unsigned char)p[2])) return -1;   // (zh-Hant: a script, no country)
    return country_region(p);
}

static void mask_names(uint32_t m, const char *const *names, int nn, int bias, char *buf, size_t n) {
    size_t o = 0;
    buf[0] = 0;
    for (int i = 0; i < nn; i++)
        if (m & (1u << (i + bias))) o += (size_t)snprintf(buf + o, o < n ? n - o : 0, "%s%s", o ? "," : "", names[i]);
    if (!o) snprintf(buf, n, "-");
}

int syshost_system_resolve(int32_t language, int32_t region, const char *locale, const SyshostGameLocales *game, SyshostSystem *out) {
    if (!out || out->size < offsetof(SyshostSystem, region_name) + sizeof(const char *)) return SYSHOST_E_INVALID;
    if (language < 0 || language >= (int32_t)NCH(k_ch_game_language) || region < 0 || region >= (int32_t)NCH(k_ch_region)) return SYSHOST_E_INVALID;
    if (game && game->size < offsetof(SyshostGameLocales, source)) return SYSHOST_E_INVALID;
    uint32_t gl = game ? game->languages & ALL_LANGS : 0, gr = game ? game->regions & ALL_REGIONS : 0;
    SyshostSystem o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    const char *loc = host_locale(locale, &o.source), *code;
    if (language) code = k_ch_game_language[language].text, o.source = "setting";
    else {
        code = host_language(loc);
        if (gl && !(gl & (1u << lang_index(code)))) {   // (the OS language is not in the game: English, else its first)
            int k = gl & (1u << lang_index("en-US")) ? lang_index("en-US") : 0;
            for (uint32_t i = 1; !k && i < NCH(k_ch_game_language); i++) if (gl & (1u << i)) k = (int)i;
            code = k_ch_game_language[k].text, o.source = "game";
        }
    }
    snprintf(o.language, sizeof o.language, "%s", code);
    memcpy(&o.language_code, o.language, strlen(o.language));   // (little-endian packing: the first byte lowest)
    o.set_language = -1;
    for (int i = 0; i < (int)(sizeof k_console_lang / sizeof *k_console_lang); i++) if (!strcmp(code, k_console_lang[i])) o.set_language = i;
    if (region) o.region = region - 1, o.region_source = "setting";
    else {
        // auto: the regions the game was released in (its own files: gr, else the regions of its languages), one of
        // them by the OS locale (the locale's country; with a Language setting that language first), else the first
        // in the order usa eur jpn aus kor chn twn
        uint32_t cand = gr;
        for (uint32_t k = 1; !gr && k < NCH(k_ch_game_language); k++) if (gl & (1u << k)) cand |= lang_home_regions((int)k);
        if (!cand) cand = ALL_REGIONS;
        int byc = host_country_region(loc), byl = lang_region(code);
        int first = language ? byl : byc, second = language ? byc : byl;
        const char *fs = language ? "language" : "OS locale country", *ss = language ? "OS locale country" : "language";
        static const int order[] = {R_USA, R_EUR, R_JPN, R_AUS, R_KOR, R_CHN, R_TWN};
        if ((cand & (cand - 1)) == 0) {
            for (int r = 0; r < R_COUNT; r++) if (cand == RB(r)) o.region = r;
            o.region_source = "game";
        } else if (first >= 0 && (cand & RB(first))) o.region = first, o.region_source = fs;
        else if (second >= 0 && (cand & RB(second))) o.region = second, o.region_source = ss;
        else {
            for (int i = R_COUNT - 1; i >= 0; i--) if (cand & RB(order[i])) o.region = order[i];
            o.region_source = "game";
        }
    }
    o.region_name = k_region_names[o.region];
    uint32_t keep = out->size < sizeof o ? out->size : (uint32_t)sizeof o;
    memcpy(out, &o, keep);
    out->size = keep;
    return SYSHOST_OK;
}

// ---- the game's own locales, from the user's dump at run time (nothing derived from a dump is shipped)
// control data (the NACP, 0x4000 bytes): SupportedLanguageFlag u32 at 0x302C, bit i = title language i in the order
// of Ryujinx's TitleLanguage (MIT): AmericanEnglish BritishEnglish Japanese French German LatinAmericanSpanish Spanish
// Italian Dutch CanadianFrench Portuguese Russian Korean TraditionalChinese SimplifiedChinese BrazilianPortuguese.
// A flag of 0: the title entries with a name (0x300 bytes each from 0, the name first) say the same.
int syshost_game_locales_nacp(const void *nacp, size_t size, SyshostGameLocales *out) {
    if (!nacp || !out || out->size < offsetof(SyshostGameLocales, source) || size < 0x3030) return SYSHOST_E_INVALID;
    static const struct { const char *lang; int region; } t[16] = {
        {"en-US", R_USA}, {"en-US", R_EUR}, {"ja", R_JPN}, {"fr", R_EUR}, {"de", R_EUR}, {"es", R_USA}, {"es", R_EUR},
        {"it", R_EUR}, {"nl", R_EUR}, {"fr", R_USA}, {NULL, R_EUR}, {"ru", R_EUR}, {"ko", R_KOR}, {"zh-TW", R_TWN},
        {"zh-CN", R_CHN}, {NULL, R_USA}};
    const unsigned char *b = nacp;
    uint32_t flag = (uint32_t)b[0x302C] | (uint32_t)b[0x302D] << 8 | (uint32_t)b[0x302E] << 16 | (uint32_t)b[0x302F] << 24;
    const char *src = "control data";
    if (!(flag & 0xFFFFu)) {
        for (int i = 0; i < 16; i++) if (b[i * 0x300]) flag |= 1u << i;
        src = "control data titles";
    }
    SyshostGameLocales o = {sizeof o, 0, 0, src};
    for (int i = 0; i < 16; i++) {
        if (!(flag & (1u << i))) continue;
        if (t[i].lang) o.languages |= 1u << lang_index(t[i].lang);
        o.regions |= RB(t[i].region);
    }
    if (!o.languages) return SYSHOST_E_NOT_FOUND;
    // AUS takes the EUR release (the same files and languages)
    if (o.regions & RB(R_EUR)) o.regions |= RB(R_AUS);
    memcpy(out, &o, out->size < sizeof o ? out->size : sizeof o);
    return SYSHOST_OK;
}
// locale names the game's files are sorted by: "USen" "EUfr" "JPja" "KRko" "CNzh" "TWzh" (region + language, the
// layout of many first-party romfs folders) or "en-US" / "fr_CA" / "ja" (language [+ country]). Others are skipped.
int syshost_game_locales_names(const char *const *names, uint32_t n, SyshostGameLocales *out) {
    if (!out || out->size < offsetof(SyshostGameLocales, source) || (n && !names)) return SYSHOST_E_INVALID;
    static const struct { const char *pre; int region; } rp[] = {{"US", R_USA}, {"EU", R_EUR}, {"JP", R_JPN},
        {"KR", R_KOR}, {"CN", R_CHN}, {"TW", R_TWN}, {"AU", R_AUS}};
    SyshostGameLocales o = {sizeof o, 0, 0, "game file names"};
    for (uint32_t i = 0; i < n; i++) {
        const char *s = names[i];
        if (!s) continue;
        size_t len = strlen(s);
        char l[3] = {0};
        int r = -1;
        if (len == 4 && isupper((unsigned char)s[0]) && isupper((unsigned char)s[1]) && islower((unsigned char)s[2]) && islower((unsigned char)s[3])) {
            for (size_t k = 0; k < sizeof rp / sizeof *rp; k++) if (!strncmp(s, rp[k].pre, 2)) r = rp[k].region;
            if (r < 0) continue;
            l[0] = s[2], l[1] = s[3];
        } else if ((len == 2 || ((len == 5) && (s[2] == '-' || s[2] == '_'))) && isalpha((unsigned char)s[0]) && isalpha((unsigned char)s[1])) {
            l[0] = (char)tolower((unsigned char)s[0]), l[1] = (char)tolower((unsigned char)s[1]);
            if (len == 5) r = country_region(s + 3);
        } else continue;
        const char *code = NULL;
        static const char *const same[] = {"ja", "es", "fr", "de", "it", "nl", "ru", "ko"};
        for (size_t k = 0; k < sizeof same / sizeof *same; k++) if (!strcmp(l, same[k])) code = same[k];
        if (!strcmp(l, "en")) code = "en-US";
        if (!strcmp(l, "zh")) code = r == R_TWN ? "zh-TW" : "zh-CN";
        if (!code) continue;
        o.languages |= 1u << lang_index(code);
        o.regions |= r >= 0 ? RB(r) : lang_home_regions(lang_index(code));
    }
    if (!o.languages) return SYSHOST_E_NOT_FOUND;
    if (o.regions & RB(R_EUR)) o.regions |= RB(R_AUS);
    memcpy(out, &o, out->size < sizeof o ? out->size : sizeof o);
    return SYSHOST_OK;
}

static int system_out(SyshostInstance *inst, SyshostSystem *out);
static void system_log(SyshostInstance *inst, const SyshostSystem *s, const SyshostGameLocales *g) {
    char gl[96], gr[64];
    const char *ln[NCH(k_ch_game_language) - 1];
    for (uint32_t k = 1; k < NCH(k_ch_game_language); k++) ln[k - 1] = k_ch_game_language[k].text;
    mask_names(g ? g->languages : 0, ln, (int)NCH(k_ch_game_language) - 1, 1, gl, sizeof gl);
    mask_names(g ? g->regions : 0, k_region_names, R_COUNT, 1, gr, sizeof gr);
    syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] system: language %s (%s), region %s (%s); game locales %s: languages %s, regions %s",
                 s->language, s->source, s->region_name, s->region_source, g && g->source ? g->source : "none", gl, gr);
}
int syshost_system_game(SyshostInstance *inst, const SyshostGameLocales *game) {
    if (!inst || (game && game->size < offsetof(SyshostGameLocales, source))) return SYSHOST_E_INVALID;
    pthread_mutex_lock(&inst->menu.lock);
    memset(&inst->menu.game, 0, sizeof inst->menu.game);
    if (game) memcpy(&inst->menu.game, game, game->size < sizeof inst->menu.game ? game->size : sizeof inst->menu.game);
    inst->menu.game.size = sizeof inst->menu.game;
    inst->menu.has_game = game != NULL;
    inst->menu.logged = 0;   // (the next syshost_system logs the outcome)
    pthread_mutex_unlock(&inst->menu.lock);
    SyshostSystem s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    return system_out(inst, &s);
}
int syshost_system(SyshostInstance *inst, SyshostSystem *out) {
    if (!inst || !out || out->size < offsetof(SyshostSystem, region_name) + sizeof(const char *)) return SYSHOST_E_INVALID;
    return system_out(inst, out);
}
static int system_out(SyshostInstance *inst, SyshostSystem *out) {
    pthread_mutex_lock(&inst->menu.lock);
    int32_t l = inst->menu.v[M_GAME_LANGUAGE], r = inst->menu.v[M_REGION];
    SyshostGameLocales g = inst->menu.game;
    int has = inst->menu.has_game;
    pthread_mutex_unlock(&inst->menu.lock);
    SyshostSystem s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    int rc = syshost_system_resolve(l, r, NULL, has ? &g : NULL, &s);
    if (rc != SYSHOST_OK) return rc;
    uint64_t key = s.language_code ^ (uint64_t)(s.region + 1) << 56;   // (log each new outcome once)
    pthread_mutex_lock(&inst->menu.lock);
    int fresh = inst->menu.logged != key;
    inst->menu.logged = key;
    pthread_mutex_unlock(&inst->menu.lock);
    if (fresh) system_log(inst, &s, has ? &g : NULL);
    uint32_t keep = out->size < sizeof s ? out->size : (uint32_t)sizeof s;
    memcpy(out, &s, keep);
    out->size = keep;
    return SYSHOST_OK;
}

int syshost_audio_device_pick(const char *saved, const char *const *present, uint32_t n) {
    if (!saved || !*saved || !present) return -1;
    for (uint32_t i = 0; i < n; i++) if (present[i] && !strcmp(present[i], saved)) return (int)i;
    for (uint32_t i = 0; i < n; i++) if (present[i] && ieq(present[i], saved)) return (int)i;
    return -1;
}
