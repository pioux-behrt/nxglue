// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "display_line.h"

static int put(char *o, size_t n, int at, const char *f, ...) __attribute__((format(printf, 4, 5)));
#include <stdarg.h>
static int put(char *o, size_t n, int at, const char *f, ...) {
    va_list a;
    va_start(a, f);
    int r = vsnprintf(at < (int)n ? o + at : NULL, at < (int)n ? n - (size_t)at : 0, f, a);
    va_end(a);
    return at + (r > 0 ? r : 0);
}

int gfxhost__display_format(const GfxhostDisplay *d, char *out, size_t n) {
    int at = 0;
    char mon[sizeof d->monitor];
    size_t k = 0;
    for (const char *s = d->monitor; *s && k < sizeof mon - 1; s++) mon[k++] = (*s == '"' || *s < 32) ? '\'' : *s;   // (the value is quoted: no quote or control char inside)
    mon[k] = 0;
    at = put(out, n, at, "[display] target=%s monitor=", d->target && *d->target ? d->target : "unknown");
    at = put(out, n, at, *mon ? "\"%s\"" : "%s", *mon ? mon : "-");
    if (d->mode_w > 0 && d->mode_h > 0) at = put(out, n, at, " mode=%dx%d@%.0f(%s)", d->mode_w, d->mode_h, d->mode_hz, d->mode_src ? d->mode_src : "kms");
    else if (d->mode_hz > 1) at = put(out, n, at, " mode=-@%.0f(%s)", d->mode_hz, d->mode_src ? d->mode_src : "sdl");
    else at = put(out, n, at, " mode=-");
    if (d->sc_w > 0) at = put(out, n, at, " swapchain=%dx%d(vk)", d->sc_w, d->sc_h);
    else at = put(out, n, at, " swapchain=-");
    if (d->render_w > 0) at = put(out, n, at, " render=%dx%d(game)", d->render_w, d->render_h);
    else at = put(out, n, at, " render=-");
    if (d->scale > 0) at = put(out, n, at, " scale=%.3f", d->scale);
    else at = put(out, n, at, " scale=-");
    at = put(out, n, at, " upscaler=%s present=%s", d->upscaler && *d->upscaler ? d->upscaler : "-", d->present && *d->present ? d->present : "-");
    if (d->req_w > 0) {
        at = put(out, n, at, " requested=%dx%d", d->req_w, d->req_h);
        if (d->sc_w > 0 && (d->sc_w != d->req_w || d->sc_h != d->req_h)) at = put(out, n, at, " mismatch=1");
    }
    return at;
}

#include <pthread.h>
static pthread_mutex_t now_mu = PTHREAD_MUTEX_INITIALIZER;
static GfxhostDisplay now_d;
static bool now_have;
void gfxhost__display_now_set(const GfxhostDisplay *d) {
    pthread_mutex_lock(&now_mu);
    now_d = *d, now_have = true;
    pthread_mutex_unlock(&now_mu);
}
bool gfxhost__display_now_get(GfxhostDisplay *out) {
    pthread_mutex_lock(&now_mu);
    bool h = now_have;
    if (h) *out = now_d;
    pthread_mutex_unlock(&now_mu);
    return h;
}
void gfxhost__display_now_reset(void) {
    pthread_mutex_lock(&now_mu);
    memset(&now_d, 0, sizeof now_d), now_have = false;
    pthread_mutex_unlock(&now_mu);
}
