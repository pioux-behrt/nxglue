// tests/setdesc/t_setdesc.c: the settings-descriptor conformance header (shared/settings/setdesc_conformance.h) run on a fake
// library list ("fakelib": every v1 type, a restart item, a deferred live apply with a slow fake device behind the
// owner tick), plus broken variants that each check must catch, and the versioning rules (CONTRACTS 1.20).
// SPDX-License-Identifier: MIT
#include "th.h"                     // first: it sets _GNU_SOURCE (clock_gettime, nanosleep for the threads check)
#define SETDESC_CONF_THREADS 1
#include "settings_desc.h"
#include "setdesc_conformance.h"
#include "settings_desc.h"          // a second include is a no-op (the port sees several copies)
#include <pthread.h>

// ---- the fake library
enum { BAD_LAX_RANGE = 1, BAD_TEXT = 2, BAD_NO_PENDING = 4, BAD_OVERRUN = 8, BAD_SLOW_SET = 16, BAD_UNKNOWN_OK = 32,
       BAD_ENUM_TEXT = 64, BAD_NOT_RESTORED = 128 };
enum { I_VIB, I_VOL, I_HOLD, I_PRESENT, I_LANG, I_AUDIO, I_FONT, I_TEST_VIB, I_DELAY, N_ITEMS };

static const SetdescChoice present_choices[] = { {0, "FIFO (vsync)", "fifo"}, {1, "Mailbox", "mailbox"},
                                                 {2, "Immediate", "immediate"} };
static const SetdescChoice lang_choices[] = { {0, "English", "en"}, {1, "Francais", "fr"}, {2, "Japanese", "ja"} };

#define ITEM(id_, type_, flags_, aud_, key_, env_, label_, page_, help_, unit_, min_, max_, step_, def_, scale_, ch_, \
             nch_, deft_) \
    { (uint32_t)sizeof(SetdescItem), id_, type_, flags_, aud_, id_, key_, env_, label_, page_, help_, unit_, min_, max_, \
      step_, def_, scale_, ch_, nch_, deft_, NULL, NULL, NULL }
static const SetdescItem fake_items[N_ITEMS] = {
    ITEM(I_VIB, SETDESC_BOOL, SETDESC_F_LEGACY_FLAT, SETDESC_AUD_PLAYER, "vibration", "VIBRATION", "Vibration",
         "controls", "rumble on or off", NULL, 0, 1, 1, 1, 0, NULL, 0, NULL),
    ITEM(I_VOL, SETDESC_INT, SETDESC_F_LEGACY_FLAT, SETDESC_AUD_PLAYER, "volume", "VOLUME", "Volume", "audio",
         "master volume, 0.00 to 1.00", NULL, 0, 100, 5, 80, 100, NULL, 0, NULL),
    ITEM(I_HOLD, SETDESC_INT, 0, SETDESC_AUD_ADVANCED, "menu_hold_ms", "MENU_HOLD_MS", "Start hold time", "controls",
         "hold Start this long to open the menu", " ms", 100, 2000, 50, 500, 0, NULL, 0, NULL),
    ITEM(I_PRESENT, SETDESC_ENUM, SETDESC_F_LEGACY_FLAT, SETDESC_AUD_PLAYER, "present_mode", "PRESENT", "Vsync",
         "display", "present mode", NULL, 0, 0, 0, 0, 0, present_choices, 3, NULL),
    ITEM(I_LANG, SETDESC_ENUM, SETDESC_F_RESTART | SETDESC_F_LEGACY_FLAT, SETDESC_AUD_PLAYER, "language", "LANGUAGE",
         "Language", "system", "game language", NULL, 0, 0, 0, 0, 0, lang_choices, 3, NULL),
    ITEM(I_AUDIO, SETDESC_DYNENUM, 0, SETDESC_AUD_PLAYER, "audio_device", "AUDIO_DEVICE", "Audio output", "audio",
         "output device by name; empty = system default", NULL, 0, 0, 0, 0, 0, NULL, 0, ""),
    ITEM(I_FONT, SETDESC_STRING, SETDESC_F_RESTART, SETDESC_AUD_ADVANCED, "font_file", "FONT", "Font file", "system",
         "a TrueType file to use instead of the system font", NULL, 0, 0, 0, 0, 0, NULL, 0, ""),
    ITEM(I_TEST_VIB, SETDESC_ACTION, SETDESC_F_NO_PERSIST, SETDESC_AUD_PLAYER, "test_vibration", NULL,
         "Test vibration", "controls", "one short pulse on the player's pad", NULL, 0, 1, 1, 0, 0, NULL, 0, NULL),
    ITEM(I_DELAY, SETDESC_INT, 0, SETDESC_AUD_DEBUG, "audio_delay", "AUDIO_DELAY", "Audio delay", "debug",
         "seconds, negative = earlier", " s", -50, 50, 1, -5, 10, NULL, 0, NULL),
};

static const char *const fake_devices[] = { "", "HDMI 1", "USB Headset \xc3\xa9 (a long device name that goes on)" };
static const char *const fake_dev_labels[] = { "System default", "HDMI 1", "USB Headset \xc3\xa9" };

typedef struct Fake {
    pthread_mutex_t mu;                 // the library's internal lock: never held while calling out
    int32_t stored[N_ITEMS], effect[N_ITEMS];
    char audio[SETDESC_DYN_TEXT_SIZE], font[256];
    uint32_t actions_run, ticks, gen;
    uint32_t bad;
    uint32_t tick_sleep_us;             // the fake device's slow apply, on the owner thread only
} Fake;

static void fake_init(Fake *f, uint32_t bad)
{
    memset(f, 0, sizeof *f);
    pthread_mutex_init(&f->mu, NULL);
    for (int i = 0; i < N_ITEMS; i++) f->stored[i] = f->effect[i] = fake_items[i].def;
    f->bad = bad;
    f->tick_sleep_us = 2000;
}
static const SetdescItem *fake_item(uint32_t id) { return id < N_ITEMS ? &fake_items[id] : NULL; }
static int dec_of(int32_t scale) { int d = 0; while (scale > 1) { scale /= 10; d++; } return d; }

static int32_t fake_check(const SetdescItem *it, int32_t v, uint32_t bad)
{
    switch (it->type) {
    case SETDESC_BOOL: return (v == 0 || v == 1 || (bad & BAD_LAX_RANGE)) ? SETDESC_OK : SETDESC_E_RANGE;
    case SETDESC_INT:
        if (bad & BAD_LAX_RANGE) return SETDESC_OK;
        return (v >= it->min && v <= it->max && ((int64_t)v - it->min) % it->step == 0) ? SETDESC_OK : SETDESC_E_RANGE;
    case SETDESC_ENUM:
        for (uint32_t k = 0; k < it->choice_count; k++) if (it->choices[k].value == v) return SETDESC_OK;
        return SETDESC_E_RANGE;
    case SETDESC_DYNENUM: return (v >= 0 && v < 3) ? SETDESC_OK : SETDESC_E_RANGE;
    case SETDESC_ACTION: return (v == 1) ? SETDESC_OK : SETDESC_E_RANGE;
    default: return SETDESC_E_INVALID;
    }
}
static int32_t fake_get(void *ctx, uint32_t id, int32_t *v)
{
    Fake *f = ctx;
    const SetdescItem *it = fake_item(id);
    if (!it) return (f->bad & BAD_UNKNOWN_OK) && v ? (*v = 0, SETDESC_OK) : SETDESC_E_INVALID;
    if (!v || it->type == SETDESC_STRING) return SETDESC_E_INVALID;
    pthread_mutex_lock(&f->mu);
    if (it->type == SETDESC_ACTION) *v = 0;
    else if (it->type == SETDESC_DYNENUM) {
        *v = -1;
        for (int k = 0; k < 3; k++) if (!strcmp(f->audio, fake_devices[k])) *v = k;
    } else *v = f->stored[id];
    pthread_mutex_unlock(&f->mu);
    return SETDESC_OK;
}
static int32_t fake_set(void *ctx, uint32_t id, int32_t v, uint32_t origin)
{
    Fake *f = ctx;
    const SetdescItem *it = fake_item(id);
    int32_t r;
    (void)origin;
    if (!it || it->type == SETDESC_STRING) return SETDESC_E_INVALID;
    if ((r = fake_check(it, v, f->bad)) != SETDESC_OK) return r;
    if (f->bad & BAD_SLOW_SET) usleep(30000);           // device work inside set: the threads check must catch it
    pthread_mutex_lock(&f->mu);
    if (it->type == SETDESC_ACTION) f->actions_run++;
    else if (it->type == SETDESC_DYNENUM) snprintf(f->audio, sizeof f->audio, "%s", fake_devices[v]);
    else if (!(f->bad & BAD_NOT_RESTORED) || v != it->def) f->stored[id] = v;
    pthread_mutex_unlock(&f->mu);
    // restart items wait for the next start; live items wait for the owner tick
    return (it->type == SETDESC_ACTION) ? SETDESC_OK : SETDESC_PENDING;
}
static int32_t fake_get_text(void *ctx, uint32_t id, char *buf, uint32_t n)
{
    Fake *f = ctx;
    const SetdescItem *it = fake_item(id);
    char tmp[300];
    if (!it) return SETDESC_E_INVALID;
    if (!buf && n) return SETDESC_E_INVALID;
    pthread_mutex_lock(&f->mu);
    int32_t v = f->stored[id];
    switch (it->type) {
    case SETDESC_BOOL: snprintf(tmp, sizeof tmp, "%d", (int)v); break;
    case SETDESC_INT:
        if (f->bad & BAD_TEXT) snprintf(tmp, sizeof tmp, "%d", (int)v);
        else setdesc_conf_int_text(v, it->scale, tmp, sizeof tmp);
        break;
    case SETDESC_ENUM: {
        tmp[0] = 0;
        for (uint32_t k = 0; k < it->choice_count; k++)
            if (it->choices[k].value == v) snprintf(tmp, sizeof tmp, "%s", (f->bad & BAD_ENUM_TEXT) ? it->choices[k].label : it->choices[k].text);
        break;
    }
    case SETDESC_DYNENUM: snprintf(tmp, sizeof tmp, "%s", f->audio); break;
    case SETDESC_STRING: snprintf(tmp, sizeof tmp, "%s", f->font); break;
    default: tmp[0] = 0; break;
    }
    pthread_mutex_unlock(&f->mu);
    size_t len = strlen(tmp);
    if (n) {
        size_t c = len < n - 1 ? len : n - 1;
        if (f->bad & BAD_OVERRUN) c = len < n ? len : n;     // one byte too many
        memcpy(buf, tmp, c);
        buf[c] = 0;
    }
    return (int32_t)len;
}
static int parse_int(const char *s, int32_t scale, int32_t *out)   // "-0.05" at scale 100 -> -5; exact decimals or fewer
{
    int neg = 0, d = dec_of(scale > 1 ? scale : 1), nd = 0;
    int64_t ip = 0, fp = 0;
    if (*s == '-') { neg = 1; s++; }
    if (!(*s >= '0' && *s <= '9')) return 0;
    while (*s >= '0' && *s <= '9') { ip = ip * 10 + (*s++ - '0'); if (ip > INT32_MAX) return 0; }
    if (*s == '.' && d > 0) {
        s++;
        while (*s >= '0' && *s <= '9' && nd < d) { fp = fp * 10 + (*s++ - '0'); nd++; }
        if (nd == 0) return 0;
    }
    if (*s) return 0;
    while (nd < d) { fp *= 10; nd++; }
    int64_t v = ip * (scale > 1 ? scale : 1) + fp;
    if (neg) v = -v;
    if (v < INT32_MIN || v > INT32_MAX) return 0;
    *out = (int32_t)v;
    return 1;
}
static int32_t fake_set_text(void *ctx, uint32_t id, const char *text, uint32_t origin)
{
    Fake *f = ctx;
    const SetdescItem *it = fake_item(id);
    int32_t v;
    if (!it || !text || it->type == SETDESC_ACTION) return SETDESC_E_INVALID;
    switch (it->type) {
    case SETDESC_BOOL:
        if (!strcmp(text, "1") || !strcmp(text, "true") || !strcmp(text, "on")) v = 1;
        else if (!strcmp(text, "0") || !strcmp(text, "false") || !strcmp(text, "off")) v = 0;
        else return SETDESC_E_RANGE;
        return fake_set(ctx, id, v, origin);
    case SETDESC_INT:
        if (!parse_int(text, it->scale, &v)) return SETDESC_E_RANGE;
        return fake_set(ctx, id, v, origin);
    case SETDESC_ENUM:
        for (uint32_t k = 0; k < it->choice_count; k++)
            if (!strcmp(text, it->choices[k].text)) return fake_set(ctx, id, it->choices[k].value, origin);
        return SETDESC_E_RANGE;
    case SETDESC_DYNENUM:                       // saved by name: any name is kept (a missing device falls back)
        pthread_mutex_lock(&f->mu);
        snprintf(f->audio, sizeof f->audio, "%s", text);
        pthread_mutex_unlock(&f->mu);
        return SETDESC_PENDING;
    case SETDESC_STRING:
        pthread_mutex_lock(&f->mu);
        snprintf(f->font, sizeof f->font, "%s", text);
        pthread_mutex_unlock(&f->mu);
        return SETDESC_PENDING;
    default: return SETDESC_E_INVALID;
    }
}
static int32_t fake_state(void *ctx, uint32_t id, SetdescState *out)
{
    Fake *f = ctx;
    const SetdescItem *it = fake_item(id);
    if (!it || !out || out->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    pthread_mutex_lock(&f->mu);
    uint32_t pending = f->stored[id] != f->effect[id];
    if (f->bad & BAD_NO_PENDING) pending = 0;
    pthread_mutex_unlock(&f->mu);
    SetdescState s = { out->size, SETDESC_ORIGIN_DEFAULT, 0, pending, 1, 0 };
    memcpy(out, &s, out->size < sizeof s ? out->size : sizeof s);
    return SETDESC_OK;
}
static int32_t fake_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n)
{
    (void)ctx;
    const SetdescItem *it = fake_item(id);
    if (!it || !n || it->type != SETDESC_DYNENUM || (cap && !out)) return SETDESC_E_INVALID;
    for (uint32_t k = 0; k < 3 && k < cap; k++) {
        out[k].value = (int32_t)k;
        snprintf(out[k].label, sizeof out[k].label, "%s", fake_dev_labels[k]);
        snprintf(out[k].text, sizeof out[k].text, "%s", fake_devices[k]);
    }
    *n = 3;
    return SETDESC_OK;
}
static uint32_t fake_generation(void *ctx) { Fake *f = ctx; return __atomic_load_n(&f->gen, __ATOMIC_ACQUIRE); }
static void fake_tick(void *user)               // the owner thread's safe point: live items take effect
{
    Fake *f = user;
    pthread_mutex_lock(&f->mu);
    int32_t want[N_ITEMS];
    memcpy(want, f->stored, sizeof want);
    pthread_mutex_unlock(&f->mu);
    if (f->tick_sleep_us) usleep(f->tick_sleep_us);   // slow device apply: outside the lock, never inside set
    pthread_mutex_lock(&f->mu);
    for (int i = 0; i < N_ITEMS; i++)
        if (!(fake_items[i].flags & SETDESC_F_RESTART) && f->stored[i] == want[i]) f->effect[i] = want[i];
    f->ticks++;
    pthread_mutex_unlock(&f->mu);
}

static SetdescList fake_static(const SetdescItem *items, uint32_t count, uint32_t stride)
{
    SetdescList l;
    memset(&l, 0, sizeof l);
    l.size = sizeof l;
    l.version = NXGLUE_ABI;
    l.owner = "fakelib";
    l.section = "fake";
    l.items = items;
    l.count = count;
    l.item_stride = stride;
    return l;
}
static SetdescList fake_instance(Fake *f, const SetdescItem *items, uint32_t count, uint32_t stride)
{
    SetdescList l = fake_static(items, count, stride);
    l.ctx = f;
    l.get = fake_get;
    l.set = fake_set;
    l.get_text = fake_get_text;
    l.set_text = fake_set_text;
    l.state = fake_state;
    l.choices = fake_choices;
    l.generation = fake_generation;
    return l;
}
static int env_known(void *user, const char *suffix)
{
    (void)user;
    static const char *const tsv[] = { "VIBRATION", "VOLUME", "MENU_HOLD_MS", "PRESENT", "LANGUAGE", "AUDIO_DEVICE",
                                       "FONT", "AUDIO_DELAY" };
    for (size_t i = 0; i < sizeof tsv / sizeof *tsv; i++) if (!strcmp(tsv[i], suffix)) return 1;
    return 0;
}
static SetdescConfOpts opts_for(Fake *f, int quiet)
{
    SetdescConfOpts o;
    memset(&o, 0, sizeof o);
    o.name = "t_setdesc";
    o.env_known = env_known;
    o.tick = fake_tick;
    o.user = f;
    o.run_actions = 1;
    o.quiet = (uint32_t)quiet;
    return o;
}
// run the full conformance on a fake with these misbehaviours; returns the failure count
static int run_bad(uint32_t bad)
{
    Fake f;
    fake_init(&f, bad);
    SetdescList st = fake_static(fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescList in = fake_instance(&f, fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescConfOpts o = opts_for(&f, 1);
    return setdesc_conf_list(&st, &in, &o);
}

// ---- positive
static void t_fake_conforms(void)
{
    Fake f;
    fake_init(&f, 0);
    SetdescList st = fake_static(fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescList in = fake_instance(&f, fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescConfOpts o = opts_for(&f, 0);
    CHECK_EQ(setdesc_conf_table(&st, &o), 0);
    CHECK_EQ(setdesc_conf_static_vs_instance(&st, &in, &o), 0);
    CHECK_EQ(setdesc_conf_instance(&in, &o), 0);
    CHECK_EQ(setdesc_conf_list(&st, &in, &o), 0);
    EXPECT(f.actions_run >= 2);                  // run_actions = 1: the ACTION item ran (twice: two instance passes)
    EXPECT(f.ticks > 0);
}
static void t_int_text_forms(void)
{
    char b[64];
    setdesc_conf_int_text(80, 100, b, sizeof b);   CHECK_STR(b, "0.80");
    setdesc_conf_int_text(-5, 100, b, sizeof b);   CHECK_STR(b, "-0.05");
    setdesc_conf_int_text(-5, 10, b, sizeof b);    CHECK_STR(b, "-0.5");
    setdesc_conf_int_text(125, 100, b, sizeof b);  CHECK_STR(b, "1.25");
    setdesc_conf_int_text(500, 0, b, sizeof b);    CHECK_STR(b, "500");
    setdesc_conf_int_text(-7, 1, b, sizeof b);     CHECK_STR(b, "-7");
    setdesc_conf_int_text(INT32_MIN, 1000, b, sizeof b); CHECK_STR(b, "-2147483.648");
}
static void t_threads_and_bound(void)       // readers + owner tick + writer; the slow device is behind tick only
{
    Fake f;
    fake_init(&f, 0);
    SetdescList in = fake_instance(&f, fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescConfOpts o = opts_for(&f, 0);
    o.thread_ms = 300;
    CHECK_EQ(setdesc_conf_threads(&in, &o), 0);
    CHECK(f.ticks > 0);
}

// ---- versioning and layout
typedef struct LongItem { SetdescItem v1; int64_t appended; const char *more; } LongItem;   // the producer side
// a newer consumer's view of an item: the v1 fields, then one appended field (a minor step)
typedef struct ConsumerItemV1x {
    uint32_t size, id, type, flags, audience, order;
    const char *key, *env, *label, *page, *help, *unit;
    int32_t min, max, step, def, scale;
    const SetdescChoice *choices;
    uint32_t choice_count;
    const char *def_text;
    const char *player_help, *cost, *section;   // (minor step, format 1.1)
    int64_t appended;
} ConsumerItemV1x;
_Static_assert(offsetof(ConsumerItemV1x, def_text) == offsetof(SetdescItem, def_text), "v1 prefix");
_Static_assert(offsetof(ConsumerItemV1x, appended) == sizeof(SetdescItem), "appended after the current fields");
static void t_longer_stride_walks(void)     // a producer built with a longer (minor-step) item struct
{
    static LongItem longs[N_ITEMS];
    for (int i = 0; i < N_ITEMS; i++) {
        longs[i].v1 = fake_items[i];
        longs[i].v1.size = sizeof(LongItem);
        longs[i].appended = 1000 + i;
        longs[i].more = "x";
    }
    Fake f;
    fake_init(&f, 0);
    SetdescList st = fake_static(&longs[0].v1, N_ITEMS, sizeof(LongItem));
    SetdescList in = fake_instance(&f, &longs[0].v1, N_ITEMS, sizeof(LongItem));
    SetdescConfOpts o = opts_for(&f, 0);
    CHECK_EQ(setdesc_conf_list(&st, &in, &o), 0);
    for (uint32_t i = 0; i < N_ITEMS; i++) {
        const SetdescItem *it = SETDESC_ITEM_AT(&in, i);
        CHECK_STR(it->key, fake_items[i].key);
        CHECK(SETDESC_HAS(it, def_text));
        const ConsumerItemV1x *x = (const ConsumerItemV1x *)(const void *)it;
        CHECK(SETDESC_HAS(x, appended));
        CHECK_EQ(x->appended, 1000 + i);
    }
    // a v1-size producer seen by the newer consumer: the appended field is absent
    const ConsumerItemV1x *x = (const ConsumerItemV1x *)(const void *)&fake_items[0];
    CHECK(SETDESC_HAS(x, def_text));
    CHECK(!SETDESC_HAS(x, appended));
    SetdescItem shortened = fake_items[0];      // a producer shorter than v1: def_text is out of reach
    shortened.size = SETDESC_ITEM_V1_SIZE - (uint32_t)sizeof(void *);
    CHECK(!SETDESC_HAS(&shortened, def_text));
    CHECK(SETDESC_HAS(&shortened, choice_count));
}
static void t_other_version_rejected(void)
{
    SetdescList l = fake_static(fake_items, N_ITEMS, sizeof(SetdescItem));
    CHECK(setdesc_conf_accepts(&l));
    l.version = NXGLUE_ABI + 1;
    CHECK(!setdesc_conf_accepts(&l));
    SetdescConfOpts o;
    memset(&o, 0, sizeof o);
    o.quiet = 1;
    CHECK(setdesc_conf_table(&l, &o) > 0);
    l.version = NXGLUE_ABI;
    l.size = SETDESC_LIST_V1_SIZE - 8;
    CHECK(!setdesc_conf_accepts(&l));
    l.size = sizeof l;
    l.item_stride = SETDESC_ITEM_V1_SIZE - 8;
    CHECK(!setdesc_conf_accepts(&l));
    l.count = 0;
    l.items = NULL;
    CHECK(setdesc_conf_accepts(&l));          // an empty list is fine
}
static void t_v1_sizes(void)
{
    CHECK(SETDESC_ITEM_V1_SIZE < sizeof(SetdescItem));   // (format 1.1 appended player_help, cost, section)
    CHECK(SETDESC_HAS(&fake_items[0], section));
    SetdescItem v1 = fake_items[0];             // a v1-size producer: the appended fields are out of reach
    v1.size = SETDESC_ITEM_V1_SIZE;
    CHECK(SETDESC_HAS(&v1, def_text));
    CHECK(!SETDESC_HAS(&v1, player_help));
    CHECK(!SETDESC_HAS(&v1, section));
    CHECK_EQ(SETDESC_LIST_V1_SIZE, sizeof(SetdescList));
    CHECK_EQ(SETDESC_STATE_V1_SIZE, sizeof(SetdescState));
}

// ---- negative: each broken variant is caught
static void t_bad_table(void)
{
    SetdescItem items[N_ITEMS];
    SetdescConfOpts o;
    memset(&o, 0, sizeof o);
    o.quiet = 1;
    o.env_known = env_known;
    struct { int field; const char *what; } cases[] = { {0, "long label"}, {1, "dup key"}, {2, "enum default"},
        {3, "int default"}, {4, "bad flag"}, {5, "action persists"}, {6, "env not in tsv"}, {7, "no page"},
        {8, "choice label"}, {9, "bad scale"}, {10, "dup id"}, {11, "key form"}, {12, "item size"} };
    for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
        static SetdescChoice ch[3];
        memcpy(items, fake_items, sizeof items);
        memcpy(ch, present_choices, sizeof ch);
        switch (cases[c].field) {
        case 0: items[I_VIB].label = "A label that is 27 chars ok"; break;
        case 1: items[I_HOLD].key = "volume"; break;
        case 2: items[I_PRESENT].def = 7; break;
        case 3: items[I_HOLD].def = 525; break;           // in range, off step
        case 4: items[I_VOL].flags |= 1u << 20; break;
        case 5: items[I_TEST_VIB].flags = 0; break;
        case 6: items[I_VOL].env = "VOLUMEZ"; break;
        case 7: items[I_VOL].page = NULL; break;
        case 8: ch[1].label = "Seventeen chars!!"; items[I_PRESENT].choices = ch; break;
        case 9: items[I_VOL].scale = 50; break;
        case 10: items[I_HOLD].id = I_VOL; break;
        case 11: items[I_VOL].key = "Volume"; break;
        case 12: items[I_VOL].size = 16; break;
        }
        SetdescList l = fake_static(items, N_ITEMS, sizeof(SetdescItem));
        int n = setdesc_conf_table(&l, &o);
        CHECKF(n > 0, "table check missed: %s", cases[c].what);
    }
    memcpy(items, fake_items, sizeof items);
    SetdescList l = fake_static(items, N_ITEMS, sizeof(SetdescItem));
    CHECK_EQ(setdesc_conf_table(&l, &o), 0);
}
static void t_bad_instance(void)
{
    struct { uint32_t bad; const char *what; } cases[] = { {BAD_LAX_RANGE, "accepts out of range"},
        {BAD_TEXT, "wrong fixed-point text"}, {BAD_NO_PENDING, "restart never pending"},
        {BAD_OVERRUN, "get_text writes past n"}, {BAD_UNKNOWN_OK, "unknown id accepted"},
        {BAD_ENUM_TEXT, "enum text is the label"}, {BAD_NOT_RESTORED, "set to default ignored"} };
    CHECK_EQ(run_bad(0), 0);
    for (size_t c = 0; c < sizeof cases / sizeof *cases; c++)
        CHECKF(run_bad(cases[c].bad) > 0, "instance check missed: %s", cases[c].what);
}
static void t_bad_static(void)
{
    Fake f;
    fake_init(&f, 0);
    SetdescItem items[N_ITEMS];
    memcpy(items, fake_items, sizeof items);
    SetdescList st = fake_static(items, N_ITEMS, sizeof(SetdescItem));
    SetdescList in = fake_instance(&f, fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescConfOpts o = opts_for(&f, 1);
    CHECK_EQ(setdesc_conf_static_vs_instance(&st, &in, &o), 0);
    items[I_VOL].label = "Loudness";
    CHECK(setdesc_conf_static_vs_instance(&st, &in, &o) > 0);
    items[I_VOL].label = fake_items[I_VOL].label;
    st.get = fake_get;
    CHECK(setdesc_conf_static_vs_instance(&st, &in, &o) > 0);
    st.get = NULL;
    st.count = N_ITEMS - 1;
    CHECK(setdesc_conf_static_vs_instance(&st, &in, &o) > 0);
}
static void t_bad_slow_set(void)
{
    Fake f;
    fake_init(&f, BAD_SLOW_SET);
    SetdescList in = fake_instance(&f, fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescConfOpts o = opts_for(&f, 1);
    o.thread_ms = 50;
    CHECK(setdesc_conf_threads(&in, &o) > 0);
}
static void t_lists_clash(void)
{
    SetdescItem other[2];
    memcpy(other, &fake_items[I_VOL], sizeof other);   // volume + menu_hold_ms
    other[0].key = "gain";                              // new key, same env suffix VOLUME
    other[1].env = "HOLD2";                             // same key menu_hold_ms
    SetdescList a = fake_static(fake_items, N_ITEMS, sizeof(SetdescItem));
    SetdescList b = fake_static(other, 2, sizeof(SetdescItem));
    b.owner = "otherlib";
    const SetdescList *both[2] = { &a, &b };
    SetdescConfOpts o;
    memset(&o, 0, sizeof o);
    o.quiet = 1;
    CHECK_EQ(setdesc_conf_lists(both, 2, &o), 2);       // key in the same section + env suffix across lists
    b.section = "other";
    CHECK_EQ(setdesc_conf_lists(both, 2, &o), 1);       // other section: the key may repeat, the env suffix not
    b.variant = "pad.serial:ABCD";
    a.variant = NULL;
    CHECK_EQ(setdesc_conf_lists(both, 2, &o), 0);       // a variant list repeats its base's env names on purpose
}

static const th_case cases[] = {
    TH_CASE(t_fake_conforms, "CONTRACTS 1.20"),
    TH_CASE(t_int_text_forms, "CONTRACTS 1.20 text forms"),
    TH_CASE(t_threads_and_bound, "CONTRACTS 1.20 threads"),
    TH_CASE(t_longer_stride_walks, "CONTRACTS 1.20 versioning"),
    TH_CASE(t_other_version_rejected, "CONTRACTS 1.20 versioning"),
    TH_CASE(t_v1_sizes, "CONTRACTS 1.20 layout"),
    TH_CASE(t_bad_table, "CONTRACTS 1.20 table"),
    TH_CASE(t_bad_instance, "CONTRACTS 1.20 callbacks"),
    TH_CASE(t_bad_static, "CONTRACTS 1.20 static list"),
    TH_CASE(t_bad_slow_set, "CONTRACTS 1.20 threads"),
    TH_CASE(t_lists_clash, "CONTRACTS 1.20 aggregation"),
};
TH_MAIN(cases)
