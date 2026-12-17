// On-screen notices (toasts): the queue and its rules (toast.h; CONTRACTS §1.23). One queue per process.
// Posters (any thread) take `mu` for a few hundred bytes of copying; the render thread only ever try-locks it.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "toast.h"
#include "utf8.h"
#include "i18n.h"

typedef struct {
    uint32_t sev, flags, dur_ms, interval_ms, id, count;
    uint64_t hash, until_ns;     // until_ns 0: not drawn yet (its time starts at the first frame that shows it)
    char key[TOAST_KEY], text[TOAST_COLS + 1], detail[TOAST_COLS + 1];
} Item;
typedef struct { uint64_t hash, gone_ns; uint8_t used, once, live; } Seen;  // gone_ns: when it left the screen (0: still there)

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static Item vis[GFXHOST_TOAST_VISIBLE], pend[TOAST_PENDING];   // (vis: arrival order; the readers list the errors last)
static int nvis, npend;
static Seen seen[TOAST_SEEN];
static uint64_t seq, bucket_ns;
static double bucket = TOAST_BURST;
static uint32_t next_id = 1, mode;
static GfxhostToastLookup lookup_fn;
static void *lookup_ctx;
static int log_on = -1;            // NXGLUE_DEBUG_LOG=toast_log
static long test_frame = -1;       // NXGLUE_DEBUG_SCRIPT=toast_test: the frame of the demo; -1 not read yet, 0 none
static long frames;
int gfxhost__toast_live = 1;       // (1: the first present reads NXGLUE_DEBUG_SCRIPT=toast_test)

static const char *sev_name(uint32_t s) { return s >= HOSTNOTICE_ERROR ? "error" : s == HOSTNOTICE_WARN ? "warn" : "info"; }
static bool logging(void) {
    if (log_on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:toast_log"); log_on = e && *e && strcmp(e, "0"); }
    return log_on;
}
static uint64_t hash_key(const char *k) {  // FNV-1a 64
    uint64_t h = 1469598103934665603ull;
    for (; *k; k++) h = (h ^ (uint8_t)*k) * 1099511628211ull;
    return h ? h : 1;
}

void gfxhost__toast_compose(char *out, const char *tmpl, const char *arg) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)(tmpl ? tmpl : ""); *p && n < TOAST_COLS;) {
        if (p[0] == '{' && p[1] == '0' && p[2] == '}') {
            p += 3;
            for (const unsigned char *a = (const unsigned char *)(arg ? arg : ""); *a && n < TOAST_COLS;) {
                if (*a >= 32 && *a < 127) out[n++] = (char)*a++;
                else { out[n++] = *a >= 0x80 ? '?' : ' '; a++; while ((*a & 0xC0) == 0x80) a++; }
            }
            continue;
        }
        if (*p >= 32 && *p < 127) out[n++] = (char)*p++;
        else { out[n++] = *p >= 0x80 ? '?' : ' '; p++; while ((*p & 0xC0) == 0x80) p++; }  // (one '?' a UTF-8 character; controls: a space)
    }
    out[n] = 0;
}

static Seen *seen_find(uint64_t h, bool make) {
    Seen *free_ = NULL, *old = NULL, *old_once = NULL;
    for (int i = 0; i < TOAST_SEEN; i++) {
        Seen *s = &seen[i];
        if (s->used && s->hash == h) return s;
        if (!s->used) { if (!free_) free_ = s; continue; }
        if (s->live) continue;
        if (!s->once) { if (!old || s->gone_ns < old->gone_ns) old = s; }
        else if (!old_once || s->gone_ns < old_once->gone_ns) old_once = s;
    }
    if (!make) return NULL;
    Seen *s = free_ ? free_ : old ? old : old_once;   // (64 keys on screen or queued at once cannot happen: 3 + 8)
    if (s) *s = (Seen){.hash = h, .used = 1};
    return s;
}
static void note_gone(const Item *it, uint64_t now) {
    Seen *s = seen_find(it->hash, false);
    if (s) s->live = 0, s->gone_ns = now ? now : 1;
}

// The queue moves: expired notices go, waiting ones take their place (their time starts at the next frame drawn)
static int count_err(void) { int n = 0; for (int i = 0; i < nvis; i++) n += vis[i].sev >= HOSTNOTICE_ERROR; return n; }
// The listing order: the others, then the errors, each oldest first. idx[] gets nvis indexes.
static void list_order(int *idx) {
    int k = 0;
    for (int i = 0; i < nvis; i++) if (vis[i].sev < HOSTNOTICE_ERROR) idx[k++] = i;
    for (int i = 0; i < nvis; i++) if (vis[i].sev >= HOSTNOTICE_ERROR) idx[k++] = i;
}
// Waiting ones take a place when their own stack has one (an error waits only for an error place; a full stack of
// others does not hold an error back, nor the other way round)
static bool promote(void) {
    bool changed = false;
    int ne = count_err();
    for (int i = 0; i < npend;) {
        bool err = pend[i].sev >= HOSTNOTICE_ERROR;
        if (err ? ne < (int)GFXHOST_TOAST_ERRORS : nvis - ne < (int)GFXHOST_TOAST_OTHERS) {
            vis[nvis++] = pend[i], ne += err, changed = true;
            memmove(&pend[i], &pend[i + 1], (size_t)(npend - i - 1) * sizeof pend[0]), npend--;
        } else i++;
    }
    return changed;
}
static bool advance(uint64_t now, bool start) {
    bool changed = false;
    for (int i = 0; i < nvis;) {
        if (vis[i].until_ns && now >= vis[i].until_ns) {
            if (logging()) LOG("[toast] hide %s\n", vis[i].key);
            note_gone(&vis[i], now);
            memmove(&vis[i], &vis[i + 1], (size_t)(nvis - i - 1) * sizeof vis[0]), nvis--, changed = true;
        } else i++;
    }
    if (promote()) changed = true;
    if (start)
        for (int i = 0; i < nvis; i++)
            if (!vis[i].until_ns) {
                vis[i].until_ns = now + (uint64_t)vis[i].dur_ms * 1000000ull;
                if (!vis[i].until_ns) vis[i].until_ns = 1;
                LOG("[toast] show %s %s: %s%s%s\n", sev_name(vis[i].sev), vis[i].key, vis[i].text, vis[i].detail[0] ? " | " : "", vis[i].detail);
                changed = true;
            }
    if (changed) seq++;
    __atomic_store_n(&gfxhost__toast_live, nvis + npend + (test_frame != 0), __ATOMIC_RELAXED);
    return changed;
}

static uint32_t suppressed(const char *key, const char *why) {
    if (logging()) LOG("[toast] drop %s (%s)\n", key, why);
    return HOSTNOTICE_SUPPRESSED;
}

uint32_t gfxhost__toast_post_at(const HostNotice *n, uint64_t now) {
    if (!n || n->size < offsetof(HostNotice, arg) || !n->key || !*n->key) return HOSTNOTICE_E_INVALID;
    const char *arg = n->size >= offsetof(HostNotice, arg) + sizeof n->arg ? n->arg : NULL;
    // the strings, outside the lock: the port's lookup may take its own locks (or even post)
    pthread_mutex_lock(&mu);
    GfxhostToastLookup fn = lookup_fn;
    void *fctx = lookup_ctx;
    pthread_mutex_unlock(&mu);
    char key[TOAST_KEY], dkey[TOAST_KEY + 8];
    size_t kl = strlen(n->key);
    if (kl >= sizeof key) return HOSTNOTICE_E_INVALID;
    memcpy(key, n->key, kl + 1);
    const char *t = fn ? fn(fctx, key) : NULL, *d = NULL;
    if (!t || !*t) t = n->text;
    if (!t || !*t) return HOSTNOTICE_E_INVALID;
    if (fn) { memcpy(dkey, key, kl), memcpy(dkey + kl, ".detail", 8); d = fn(fctx, dkey); }
    if (!d || !*d) d = n->detail;
    Item it = {.sev = n->severity > HOSTNOTICE_ERROR ? HOSTNOTICE_ERROR : n->severity, .flags = n->flags,
               .dur_ms = n->duration_ms ? n->duration_ms : TOAST_DURATION_MS,
               .interval_ms = n->interval_ms ? n->interval_ms : TOAST_INTERVAL_MS, .count = 1, .hash = hash_key(key)};
    memcpy(it.key, key, kl + 1);
    gfxhost__toast_compose(it.text, t, arg);
    gfxhost__toast_compose(it.detail, d, arg);

    pthread_mutex_lock(&mu);
    Seen *s = seen_find(it.hash, false);
    const bool is_err = it.sev >= HOSTNOTICE_ERROR;   // (an error: no ONCE, no interval, no rate limit; it merges by key)
    if (s && s->once && !is_err) { pthread_mutex_unlock(&mu); return suppressed(key, "once"); }
    // the same key on screen or waiting: merged (the newest text and detail, one more in the count, its time again)
    Item *same = NULL;
    for (int i = 0; i < nvis && !same; i++) if (vis[i].hash == it.hash && !strcmp(vis[i].key, key)) same = &vis[i];
    for (int i = 0; i < npend && !same; i++) if (pend[i].hash == it.hash && !strcmp(pend[i].key, key)) same = &pend[i];
    if (same) {
        memcpy(same->text, it.text, sizeof it.text);
        if (it.detail[0]) memcpy(same->detail, it.detail, sizeof it.detail);   // (a post without one keeps the detail)
        same->count++, same->sev = it.sev > same->sev ? it.sev : same->sev;
        if (same->until_ns) same->until_ns = now + (uint64_t)same->dur_ms * 1000000ull;
        if ((it.flags & HOSTNOTICE_ONCE) && !is_err && same->sev < HOSTNOTICE_ERROR) { if (s) s->once = 1; }
        seq++;
        pthread_mutex_unlock(&mu);
        if (logging()) LOG("[toast] post %s -> merged (x%u)\n", key, same->count);
        return HOSTNOTICE_OK;
    }
    if (!is_err && s && s->gone_ns && now < s->gone_ns + (uint64_t)it.interval_ms * 1000000ull) { pthread_mutex_unlock(&mu); return suppressed(key, "interval"); }
    if (it.sev < HOSTNOTICE_ERROR) {   // the rate limit (all keys together)
        if (bucket_ns) bucket += (double)(now - bucket_ns) / (double)TOAST_REFILL_NS;
        bucket_ns = now;
        if (bucket > TOAST_BURST) bucket = TOAST_BURST;
        if (bucket < 1.0) { pthread_mutex_unlock(&mu); return suppressed(key, "rate"); }
    }
    const char *where = "shown";
    int ne = count_err();
    bool fits = is_err ? ne < (int)GFXHOST_TOAST_ERRORS : nvis - ne < (int)GFXHOST_TOAST_OTHERS;
    for (int i = 0; i < npend && fits; i++) if ((pend[i].sev >= HOSTNOTICE_ERROR) == is_err) fits = false;   // (its own stack's queue first)
    if (fits) it.id = next_id++, vis[nvis++] = it;
    else {
        if (npend == TOAST_PENDING) {   // full: the oldest of the lowest severity gives way, if it is not above this one
            int lo = 0;
            for (int i = 1; i < npend; i++) if (pend[i].sev < pend[lo].sev) lo = i;
            if (pend[lo].sev > it.sev) { pthread_mutex_unlock(&mu); return suppressed(key, "full"); }
            if (logging()) LOG("[toast] drop %s (gave way to %s)\n", pend[lo].key, key);
            note_gone(&pend[lo], now);
            memmove(&pend[lo], &pend[lo + 1], (size_t)(npend - lo - 1) * sizeof pend[0]), npend--;
        }
        it.id = next_id++, pend[npend++] = it, where = "queued";
    }
    if (it.sev < HOSTNOTICE_ERROR) bucket -= 1.0;
    if (!s) s = seen_find(it.hash, true);
    if (s) s->live = 1, s->gone_ns = 0, s->once = (it.flags & HOSTNOTICE_ONCE) != 0 && !is_err;
    seq++;
    __atomic_store_n(&gfxhost__toast_live, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&mu);
    if (logging()) LOG("[toast] post %s -> %s\n", key, where);
    return HOSTNOTICE_OK;
}

static void view_item(GfxhostToastView *v, const Item *it, uint64_t now) {
    memset(v, 0, sizeof *v);
    v->size = sizeof *v, v->severity = it->sev, v->id = it->id, v->count = it->count;
    v->remaining_ms = it->until_ns ? (it->until_ns > now ? (uint32_t)((it->until_ns - now) / 1000000ull) : 0) : it->dur_ms;
    memcpy(v->key, it->key, sizeof v->key), memcpy(v->text, it->text, sizeof it->text), memcpy(v->detail, it->detail, sizeof it->detail);
}
uint32_t gfxhost__toast_view_at(GfxhostToastView *out, uint32_t cap, uint32_t *count, uint64_t *seqp, uint64_t now) {
    if (!count || (cap && (!out || out[0].size < sizeof(GfxhostToastView)))) return HOSTNOTICE_E_INVALID;
    pthread_mutex_lock(&mu);
    advance(now, true);
    *count = (uint32_t)nvis;
    int idx[GFXHOST_TOAST_VISIBLE];
    list_order(idx);
    for (uint32_t i = 0; i < cap && i < (uint32_t)nvis; i++) view_item(&out[i], &vis[idx[i]], now);
    if (seqp) *seqp = seq;
    pthread_mutex_unlock(&mu);
    return 0;
}

// NXGLUE_DEBUG_SCRIPT=toast_test (debug, scripted tests): =1 / on: at frame 300; =<frame> (2 or more): at that frame, post the demo
// set (one of each severity, a ONCE kind twice, a merge, a fourth other one that waits, six errors: one repeated, one
// ONCE, the sixth waits) and log what each post returned
static void test_parse(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_SCRIPT:toast_test");
    test_frame = 0;
    if (!e || !*e || !strcmp(e, "0")) return;
    long v = strtol(e, NULL, 10);
    test_frame = !strcmp(e, "on") || v == 1 ? 300 : v > 1 ? v : 0;
    if (!test_frame) LOG("[toast] NXGLUE_DEBUG_SCRIPT=toast_test=%s is not 1, on or a frame number: no demo\n", e);
    else LOG("[toast] test: the demo set at frame %ld\n", test_frame);
}
static void test_post(uint64_t now) {   // (called with mu not held)
    static const struct { uint32_t sev, flags; const char *key, *text, *detail, *arg; } d[] = {
        {HOSTNOTICE_INFO, 0, "test.info", "Toast test: Controller {0} connected", NULL, "1"},
        {HOSTNOTICE_WARN, HOSTNOTICE_ONCE, "test.warn", "Toast test: CPU-limited, frame rate lowered to 30", "Shown once per session", NULL},
        {HOSTNOTICE_ERROR, 0, "test.error", "Toast test: save failed ({0})", "The game keeps running; the old save is kept", "disk full"},
        {HOSTNOTICE_WARN, HOSTNOTICE_ONCE, "test.warn", "Toast test: this ONCE repeat must not show", NULL, NULL},
        {HOSTNOTICE_INFO, 0, "test.queued", "Toast test: queued until a place frees", NULL, NULL},
        {HOSTNOTICE_INFO, 0, "test.info", "Toast test: Controller {0} connected", NULL, "2"},
        {HOSTNOTICE_INFO, 0, "test.queued2", "Toast test: second one waiting", NULL, NULL},
        {HOSTNOTICE_ERROR, HOSTNOTICE_ONCE, "test.error.net", "Toast test: connection lost", "ERROR ignores ONCE and the rate limit", NULL},
        {HOSTNOTICE_ERROR, 0, "test.error.shader", "Toast test: shader build failed ({0})", NULL, "0x2a"},
        {HOSTNOTICE_ERROR, 0, "test.error", "Toast test: save failed ({0})", NULL, "disk full"},
        {HOSTNOTICE_ERROR, 0, "test.error.audio", "Toast test: audio device lost", NULL, NULL},
        {HOSTNOTICE_ERROR, 0, "test.error.net", "Toast test: connection lost", NULL, NULL},
        {HOSTNOTICE_ERROR, 0, "test.error.disk", "Toast test: out of disk space", "The fifth unique error", NULL},
        {HOSTNOTICE_ERROR, 0, "test.error.extra", "Toast test: a sixth error waits for a place", NULL, NULL},
    };
    // NXGLUE_DEBUG_SCRIPT=toast_test_at=tl|tr|bl|br: the demo's corner (the port's own choice in real use: gfxhost_toast_mode)
    const char *at = gfxhost__getenv("NXGLUE_DEBUG_SCRIPT:toast_test_at");
    if (at && *at) {
        uint32_t m = (at[0] == 't' ? GFXHOST_TOAST_TOP : 0u) | (at[1] == 'r' ? GFXHOST_TOAST_RIGHT : 0u);
        gfxhost_toast_mode(NULL, m);
    }
    char res[640];
    int k = 0;
    for (size_t i = 0; i < sizeof d / sizeof d[0]; i++) {
        HostNotice n = {.size = sizeof n, .severity = d[i].sev, .flags = d[i].flags, .key = d[i].key, .text = d[i].text, .detail = d[i].detail, .arg = d[i].arg};
        uint32_t r = gfxhost__toast_post_at(&n, now);
        k += snprintf(res + k, sizeof res - (size_t)k, "%s%s=%s", i ? " " : "", d[i].key, r == HOSTNOTICE_OK ? "ok" : r == HOSTNOTICE_SUPPRESSED ? "suppressed" : "invalid");
    }
    LOG("[toast] test: frame %ld: %s\n", frames, res);
}

static void log_snap(const ToastSnap *s) {  // NXGLUE_DEBUG_LOG=toast_log: the drawn text, as [menu] | lines
    LOG("[toast] text (%d)\n", s->n);
    for (int i = 0; i < s->n; i++) {
        LOG("[toast] |%s|%s\n", sev_name(s->t[i].sev), s->t[i].text);
        if (s->t[i].detail[0]) LOG("[toast] |%s|  %s\n", sev_name(s->t[i].sev), s->t[i].detail);
    }
}

bool gfxhost__toast_frame(uint64_t now, ToastSnap *snap) {
    frames++;
    if (test_frame < 0) test_parse();
    if (test_frame > 0 && frames >= test_frame) { test_frame = 0; test_post(now); }
    if (pthread_mutex_trylock(&mu)) return false;   // (a poster is copying: draw the last frame's notices)
    advance(now, !(mode & GFXHOST_TOAST_EXTERNAL));
    if (mode & GFXHOST_TOAST_EXTERNAL) { snap->n = 0; pthread_mutex_unlock(&mu); return true; }
    snap->place = mode & (GFXHOST_TOAST_TOP | GFXHOST_TOAST_RIGHT);
    bool changed = snap->seq != seq;
    if (changed) {
        snap->seq = seq, snap->n = nvis;
        int idx[GFXHOST_TOAST_VISIBLE];
        list_order(idx);
        for (int i = 0; i < nvis; i++) {
            const Item *it = &vis[idx[i]];
            ToastLine *l = &snap->t[i];
            l->sev = it->sev, l->count = it->count, l->id = it->id;
            if (it->count > 1) gfxhost__trf(l->text, sizeof l->text, "%1$s (x%2$d)", (GfxhostArg[]){TR_S(it->text), TR_D(it->count > 99 ? 99 : it->count)}, 2);
            else memcpy(l->text, it->text, sizeof it->text);
            memcpy(l->detail, it->detail, sizeof l->detail);
        }
    }
    pthread_mutex_unlock(&mu);
    if (changed && logging()) log_snap(snap);
    return true;
}

int gfxhost__toast_rows(const ToastLine *l, char rows[2][TOAST_COLS + 12], int *ncols) {
    int n = l->detail[0] ? 2 : 1;
    int w = gfxhost__utf8_len(l->text);   // (widths in codepoints: a cell each)
    if (n == 2 && gfxhost__utf8_len(l->detail) + 2 > w) w = gfxhost__utf8_len(l->detail) + 2;
    snprintf(rows[0], sizeof rows[0], " %-*s ", gfxhost__utf8_pad(l->text, w), l->text);
    if (n == 2) snprintf(rows[1], sizeof rows[1], "   %-*s ", gfxhost__utf8_pad(l->detail, w - 2), l->detail);
    *ncols = w + 2;
    return n;
}

void gfxhost__toast_reset(void) {
    pthread_mutex_lock(&mu);
    nvis = npend = 0, seq = 0, bucket_ns = 0, bucket = TOAST_BURST, next_id = 1, mode = 0, frames = 0;
    memset(seen, 0, sizeof seen);
    lookup_fn = NULL, lookup_ctx = NULL;
    test_frame = -1, log_on = -1;
    __atomic_store_n(&gfxhost__toast_live, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&mu);
}

// ---- the public calls (gfxhost_toast.h): inst is not needed (one queue a process)
uint32_t gfxhost_toast_post(struct GfxhostInstance *inst, const HostNotice *n) { (void)inst; return gfxhost__toast_post_at(n, gfxhost__now_ns()); }
static uint32_t sink_post(void *ctx, const HostNotice *n) { return gfxhost_toast_post((struct GfxhostInstance *)ctx, n); }
uint32_t gfxhost_toast_sink(struct GfxhostInstance *inst, HostNoticeSink *out) {
    if (!out || out->size < sizeof *out) return HOSTNOTICE_E_INVALID;
    out->version = NXGLUE_ABI, out->ctx = inst, out->post = sink_post;
    return 0;
}
uint32_t gfxhost_toast_strings(struct GfxhostInstance *inst, GfxhostToastLookup fn, void *ctx) {
    (void)inst;
    pthread_mutex_lock(&mu);
    lookup_fn = fn, lookup_ctx = fn ? ctx : NULL;
    pthread_mutex_unlock(&mu);
    return 0;
}
uint32_t gfxhost_toast_mode(struct GfxhostInstance *inst, uint32_t flags) {
    (void)inst;
    if (flags & ~(GFXHOST_TOAST_EXTERNAL | GFXHOST_TOAST_TOP | GFXHOST_TOAST_RIGHT)) return HOSTNOTICE_E_INVALID;
    pthread_mutex_lock(&mu);
    if (mode != flags) LOG("[toast] drawn by %s%s%s\n", flags & GFXHOST_TOAST_EXTERNAL ? "the front-end (external)" : "the library, ",
        flags & GFXHOST_TOAST_EXTERNAL ? "" : flags & GFXHOST_TOAST_TOP ? "top-" : "bottom-", flags & GFXHOST_TOAST_EXTERNAL ? "" : flags & GFXHOST_TOAST_RIGHT ? "right" : "left");
    mode = flags;
    pthread_mutex_unlock(&mu);
    return 0;
}
uint32_t gfxhost_toast_view(struct GfxhostInstance *inst, GfxhostToastView *out, uint32_t cap, uint32_t *count, uint64_t *seqp) {
    (void)inst;
    return gfxhost__toast_view_at(out, cap, count, seqp, gfxhost__now_ns());
}
