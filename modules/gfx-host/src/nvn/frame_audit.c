// SPDX-License-Identifier: MIT
// The frame audit (frame_audit.h; research/no-fixed-frames-20261202.md NF1). Pure classifier + a small collector.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame_audit.h"
#include "host.h"

static bool near1(uint32_t a, uint32_t b) { return a + 1 >= b && b + 1 >= a; }
static bool same(uint32_t w, uint32_t h, uint32_t w2, uint32_t h2) { return near1(w, w2) && near1(h, h2); }

bool fa_size_fits(uint32_t w, uint32_t h, uint32_t aw, uint32_t ah) {
    if (!aw || !ah) return false;
    for (uint32_t k = 1; k <= 16; k++)
        if (same(w, h, aw / k, ah / k) || same(w, h, (aw + k - 1) / k, (ah + k - 1) / k)) return true;
    return false;
}

const char *fa_kind_name(int k) {
    static const char *const n[FA_K_N] = {"linear", "fsr1", "asr", "sgsr2", "fsr3", "aa+linear", "aa+fsr1", "gsr1", "aa+gsr1"};
    return k >= 0 && k < FA_K_N ? n[k] : "-";
}

static void add_fixed(FaResult *r, uint32_t w, uint32_t h) {
    for (int i = 0; i < r->nfixed; i++) if (r->fixed[i].w == w && r->fixed[i].h == h) return;
    if (r->nfixed < FA_MAX_TARGETS + 1) r->fixed[r->nfixed++] = (FaTarget){w, h, 0, 0};
}

void fa_classify(const FaFrame *f, FaResult *r) {
    memset(r, 0, sizeof *r);
    r->kind = -1;
    bool inf = f->inframe >= 0;
    r->uw = inf ? f->idw : f->pw, r->uh = inf ? f->idh : f->ph;
    // the scene: the in-frame upscale's input, else the largest scalable frame-shaped target outside the UI group
    uint64_t best = 0;
    if (inf) r->sw = f->isw, r->sh = f->ish;
    else
        for (int i = 0; i < f->nt; i++)
            if (f->t[i].scalable && !f->t[i].ui && (uint64_t)f->t[i].w * f->t[i].h > best)
                best = (uint64_t)f->t[i].w * f->t[i].h, r->sw = f->t[i].w, r->sh = f->t[i].h;
    if (!r->sw) r->sw = f->pw, r->sh = f->ph;
    r->pct = f->ah ? (int)((200u * r->sh + f->ah) / (2u * f->ah)) : 0;
    r->present_1to1 = same(f->pw, f->ph, f->aw, f->ah);
    char *p = r->points;
    size_t n = sizeof r->points;
    if (inf && !same(r->sw, r->sh, r->uw, r->uh)) {
        r->resamples++, r->kind = f->inframe;
        snprintf(p, n, "in-frame");
    } else if (!inf && !same(r->sw, r->sh, f->pw, f->ph)) {
        r->resamples++;   // (the game's own pass draws the scene into the presented frame: a linear sample as far as we know)
        snprintf(p, n, "game");
        r->kind = FA_K_LINEAR;
    }
    if (!r->present_1to1) {
        r->resamples++;
        size_t l = strlen(p);
        snprintf(p + l, n - l, "%spresent", l ? "+" : "");
        r->kind = f->post;   // (the present's kind wins when both: the last step to the window)
    }
    if (!*p) snprintf(p, n, "none");
    for (int i = 0; i < f->nt; i++)
        if (!f->t[i].scalable && !fa_size_fits(f->t[i].w, f->t[i].h, f->aw, f->ah)) add_fixed(r, f->t[i].w, f->t[i].h);
    if (!f->p_scalable && !fa_size_fits(f->pw, f->ph, f->aw, f->ah)) add_fixed(r, f->pw, f->ph);
}

static int by_area(const void *a, const void *b) {
    const FaTarget *x = a, *y = b;
    uint64_t ax = (uint64_t)x->w * x->h, ay = (uint64_t)y->w * y->h;
    return ax < ay ? 1 : ax > ay ? -1 : x->w < y->w ? 1 : x->w > y->w ? -1 : x->ui - y->ui;
}

int fa_format(const FaFrame *f, const FaResult *r, char *buf, size_t n) {
    char fx[160] = "", tg[192] = "", pr[48];
    size_t l = 0;
    for (int i = 0; i < r->nfixed && l < sizeof fx - 24; i++)
        l += (size_t)snprintf(fx + l, sizeof fx - l, "%s%ux%u", i ? "," : " fixed_sizes=", r->fixed[i].w, r->fixed[i].h);
    FaTarget s[FA_MAX_TARGETS];
    int nt = f->nt < FA_MAX_TARGETS ? f->nt : FA_MAX_TARGETS;
    memcpy(s, f->t, sizeof s[0] * (size_t)nt);
    qsort(s, (size_t)nt, sizeof s[0], by_area);
    l = 0;
    for (int i = 0; i < nt && i < 6 && l < sizeof tg - 24; i++) {
        char c = s[i].ui ? 'u' : s[i].scalable ? 's' : fa_size_fits(s[i].w, s[i].h, f->aw, f->ah) ? 'f' : 'F';
        l += (size_t)snprintf(tg + l, sizeof tg - l, "%s%ux%u%c", i ? "," : "", s[i].w, s[i].h, c);
    }
    if (!nt) snprintf(tg, sizeof tg, "-");
    if (r->present_1to1) snprintf(pr, sizeof pr, "1:1");
    else snprintf(pr, sizeof pr, "%ux%u->%ux%u", f->pw, f->ph, f->aw, f->ah);
    return snprintf(buf, n, "drawable=%ux%u A=%ux%u ui=%ux%u scene=%ux%u pct=%d upscale=%s kind=%s resamples=%d present=%s fixed=%d%s targets=%s",
                    f->dw, f->dh, f->aw, f->ah, r->uw, r->uh, r->sw, r->sh, r->pct, r->points, r->resamples ? fa_kind_name(r->kind) : "-",
                    r->resamples, pr, r->nfixed, fx, tg);
}

// ---- collector
static pthread_mutex_t g_fa_mu = PTHREAD_MUTEX_INITIALIZER;
static FaFrame g_fa = {.inframe = -1};   // (what was noted since the last present)
static bool g_fa_any;
static uint64_t g_fa_cand, g_fa_logged;
static int g_fa_held, g_fa_lines;
enum { FA_HOLD = 30, FA_MAX_LINES = 100 };

void fa_note_target(uint32_t w, uint32_t h, bool scalable, bool ui) {
    pthread_mutex_lock(&g_fa_mu);
    g_fa_any = true;
    int i = 0;
    for (; i < g_fa.nt; i++)
        if (g_fa.t[i].w == w && g_fa.t[i].h == h && g_fa.t[i].scalable == scalable && g_fa.t[i].ui == ui) break;
    if (i == g_fa.nt && g_fa.nt < FA_MAX_TARGETS) g_fa.t[g_fa.nt++] = (FaTarget){w, h, (uint8_t)scalable, (uint8_t)ui};
    pthread_mutex_unlock(&g_fa_mu);
}

void fa_note_inframe(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int kind) {
    pthread_mutex_lock(&g_fa_mu);
    g_fa_any = true;
    g_fa.inframe = kind, g_fa.isw = sw, g_fa.ish = sh, g_fa.idw = dw, g_fa.idh = dh;
    pthread_mutex_unlock(&g_fa_mu);
}

static uint64_t fnv(const char *s) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    return h;
}

void fa_present(unsigned long long frame, uint32_t dw, uint32_t dh, uint32_t aw, uint32_t ah, uint32_t pw, uint32_t ph,
                bool p_scalable, int post) {
    FaFrame f;
    pthread_mutex_lock(&g_fa_mu);
    bool any = g_fa_any;
    f = g_fa;
    memset(&g_fa, 0, sizeof g_fa);
    g_fa.inframe = -1;
    g_fa_any = false;
    pthread_mutex_unlock(&g_fa_mu);
    if (!any || g_fa_lines >= FA_MAX_LINES) return;
    f.dw = dw, f.dh = dh, f.aw = aw, f.ah = ah, f.pw = pw, f.ph = ph, f.p_scalable = p_scalable, f.post = post;
    FaResult r;
    fa_classify(&f, &r);
    char line[640];
    fa_format(&f, &r, line, sizeof line);
    uint64_t h = fnv(line);
    if (h != g_fa_cand) g_fa_cand = h, g_fa_held = 0;
    if (++g_fa_held == FA_HOLD && h != g_fa_logged) {
        g_fa_logged = h;
        g_fa_lines++;
        LOG("[frame-audit] frame=%llu %s\n", frame, line);
    }
}

void fa_test_reset(void) {
    pthread_mutex_lock(&g_fa_mu);
    memset(&g_fa, 0, sizeof g_fa);
    g_fa.inframe = -1;
    g_fa_any = false;
    g_fa_cand = g_fa_logged = 0, g_fa_held = g_fa_lines = 0;
    pthread_mutex_unlock(&g_fa_mu);
}
