// SPDX-License-Identifier: MIT
// screen_layout.h: an outside renderer's screens in the window. Pure.
#include <math.h>
#include <stddef.h>
#include "screen_layout.h"

uint32_t screen_layout_resolve(const ScreenArea *a, uint32_t n) {
    uint32_t l = a->layout < SCREEN_LAYOUT_N ? a->layout : SCREEN_AUTO;
    float lw = a->rot & 1 ? a->h : a->w, lh = a->rot & 1 ? a->w : a->h;   // (the arrangement's own space)
    if (l == SCREEN_AUTO) l = a->auto_hud > 1 || (a->auto_hud && lw >= lh) ? SCREEN_SINGLE_HUD : lw >= lh ? SCREEN_MAIN_LARGE : SCREEN_STACKED;
    if (n < 2) l = SCREEN_MAIN_ONLY;
    return l;
}

static void fit(float aw, float ah, float asp, float *w, float *h) {   // the largest asp-shaped box in aw x ah
    if (aw / ah > asp) *h = ah, *w = ah * asp;
    else *w = aw, *h = aw / asp;
}

// a rect of the arrangement's space (lw x lh) to whole pixels, then turned into the window (relative to the area)
static void turn(uint32_t rot, float lw, float lh, float rx, float ry, float rw, float rh, float *X, float *Y, float *W, float *H) {
    float x0 = floorf(rx + 0.5f), y0 = floorf(ry + 0.5f), x1 = floorf(rx + rw + 0.5f), y1 = floorf(ry + rh + 0.5f);
    switch (rot) {
    case 1: *X = lh - y1, *Y = x0, *W = y1 - y0, *H = x1 - x0; break;
    case 2: *X = lw - x1, *Y = lh - y1, *W = x1 - x0, *H = y1 - y0; break;
    case 3: *X = y0, *Y = lw - x1, *W = y1 - y0, *H = x1 - x0; break;
    default: *X = x0, *Y = y0, *W = x1 - x0, *H = y1 - y0; break;
    }
}
// the other way: a window rect (relative to the area) back to the arrangement's space
static void unturn(uint32_t rot, float lw, float lh, float X, float Y, float W, float H, float *rx, float *ry, float *rw, float *rh) {
    switch (rot) {
    case 1: *rx = Y, *rw = H, *rh = W, *ry = lh - X - W; break;
    case 2: *rx = lw - X - W, *ry = lh - Y - H, *rw = W, *rh = H; break;
    case 3: *rx = lw - Y - H, *rw = H, *rh = W, *ry = X; break;
    default: *rx = X, *ry = Y, *rw = W, *rh = H; break;
    }
}

bool screen_layout(const ScreenArea *a, const ScreenIn *in, uint32_t n, ScreenRect *out) {
    if (!a || !in || !out || n < 1 || n > SCREEN_LAYOUT_MAX || !(a->w > 0) || !(a->h > 0) || a->rot > 3) return false;
    uint32_t m = UINT32_MAX, nm = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!(in[i].aspect > 0) || !in[i].w || !in[i].h) return false;
        if (in[i].main) m = i, nm++;
    }
    if (nm != 1) return false;
    // the order: main first, then the subs in their order; swap: the subs first
    uint32_t ord[SCREEN_LAYOUT_MAX], k = 0;
    if (!a->swap) ord[k++] = m;
    for (uint32_t i = 0; i < n; i++) if (i != m) ord[k++] = i;
    if (a->swap) ord[k++] = m;
    uint32_t big = a->swap && n > 1 ? ord[0] : m;   // (large / overlay / only: the screen shown large)
    uint32_t l = screen_layout_resolve(a, n);
    if (l == SCREEN_SUB_ONLY) big = m == ord[0] ? ord[1] : ord[0];   // (the first sub; swap does not change it)
    float lw = a->rot & 1 ? a->h : a->w, lh = a->rot & 1 ? a->w : a->h;
    float ks = a->sub_scale > 0 && a->sub_scale <= 1 ? a->sub_scale : 0.35f;
    float op = a->opacity > 0 && a->opacity <= 1 ? a->opacity : 0.6f;
    float rx[SCREEN_LAYOUT_MAX], ry[SCREEN_LAYOUT_MAX], rw[SCREEN_LAYOUT_MAX], rh[SCREEN_LAYOUT_MAX];
    uint32_t vis[SCREEN_LAYOUT_MAX], order[SCREEN_LAYOUT_MAX];
    float opa[SCREEN_LAYOUT_MAX];
    for (uint32_t i = 0; i < n; i++) rx[i] = ry[i] = rw[i] = rh[i] = 0, vis[i] = 0, opa[i] = 1, order[i] = i;
    switch (l) {
    case SCREEN_STACKED: case SCREEN_SIDE: {
        bool col = l == SCREEN_STACKED;
        float amax = 0, asum = 0;
        for (uint32_t i = 0; i < n; i++) amax = fmaxf(amax, in[i].aspect), asum += in[i].aspect;
        float h = col ? fminf(lh / (float)n, lw / amax) : fminf(lh, lw / asum);
        float tot = col ? h * (float)n : h * asum, pos = col ? (lh - tot) / 2 : (lw - tot) / 2;
        for (uint32_t j = 0; j < n; j++) {
            uint32_t i = ord[j];
            rw[i] = h * in[i].aspect, rh[i] = h, vis[i] = 1, order[i] = j;
            if (col) rx[i] = (lw - rw[i]) / 2, ry[i] = pos, pos += h;
            else rx[i] = pos, ry[i] = (lh - h) / 2, pos += rw[i];
        }
        break;
    }
    case SCREEN_MAIN_LARGE: {
        // the large screen at height h, the others at ks * h in a column at its right, bottom-aligned
        uint32_t ns = n - 1;
        float k = fminf(ks, 1.0f / (float)ns), amax = 0;
        for (uint32_t i = 0; i < n; i++) if (i != big) amax = fmaxf(amax, in[i].aspect);
        float h = fminf(lh, lw / (in[big].aspect + k * amax));
        float tw = h * (in[big].aspect + k * amax), x0 = (lw - tw) / 2, y0 = (lh - h) / 2;
        rx[big] = x0, ry[big] = y0, rw[big] = h * in[big].aspect, rh[big] = h, vis[big] = 1, order[big] = 0;
        float yb = y0 + h;
        uint32_t o = 1;
        for (uint32_t j = 0; j < n; j++) {
            uint32_t i = ord[j];
            if (i == big) continue;
            rh[i] = k * h, rw[i] = k * h * in[i].aspect, rx[i] = x0 + rw[big], ry[i] = yb - rh[i], yb -= rh[i];
            vis[i] = 1, order[i] = o++;
        }
        break;
    }
    case SCREEN_SUB_OVERLAY: {
        fit(lw, lh, in[big].aspect, &rw[big], &rh[big]);
        rx[big] = (lw - rw[big]) / 2, ry[big] = (lh - rh[big]) / 2, vis[big] = 1, order[big] = 0;
        uint32_t o = 1;
        for (uint32_t j = 0; j < n && o < 2; j++) {   // (the first small one only; others not drawn)
            uint32_t i = ord[j];
            if (i == big) continue;
            rh[i] = ks * rh[big], rw[i] = rh[i] * in[i].aspect;
            if (rw[i] > rw[big]) rw[i] = rw[big], rh[i] = rw[i] / in[i].aspect;
            rx[i] = rx[big] + (rw[big] - rw[i]) / 2, ry[i] = ry[big] + rh[big] - rh[i];
            vis[i] = 1, opa[i] = op, order[i] = o++;
        }
        for (uint32_t i = 0; i < n; i++) if (!vis[i]) order[i] = o++;
        break;
    }
    default: {   // MAIN_ONLY, SUB_ONLY, SINGLE_HUD (its widgets: screen_hud): one screen fitted
        if (l != SCREEN_SUB_ONLY) big = m;
        fit(lw, lh, in[big].aspect, &rw[big], &rh[big]);
        rx[big] = (lw - rw[big]) / 2, ry[big] = (lh - rh[big]) / 2, vis[big] = 1, order[big] = 0;
        if (l == SCREEN_SINGLE_HUD && a->hud_top) ry[big] = 0;   // (HOST_ABI 51: the free space below as one strip)
        uint32_t o = 1;
        for (uint32_t i = 0; i < n; i++) if (i != big) order[i] = o++;
        break;
    }
    }
    for (uint32_t i = 0; i < n; i++) {
        float s = vis[i] && in[i].integer ? floorf(fminf(rw[i] / (float)in[i].w, rh[i] / (float)in[i].h)) : 0;
        if (s >= 1) {   // (whole multiples of the image, centred in its rect; smaller than 1x: the plain fit)
            float nw = s * (float)in[i].w, nh = s * (float)in[i].h;
            rx[i] += (rw[i] - nw) / 2, ry[i] += (rh[i] - nh) / 2, rw[i] = nw, rh[i] = nh;
        }
        float X, Y, W, H;   // (to whole pixels in the arrangement's space, then turned into the window)
        turn(a->rot, lw, lh, rx[i], ry[i], rw[i], rh[i], &X, &Y, &W, &H);
        out[i] = (ScreenRect){.x = a->x + X, .y = a->y + Y, .w = W, .h = H, .rot = a->rot, .visible = vis[i] && W > 0 && H > 0,
                              .opacity = opa[i], .order = order[i]};
    }
    return true;
}

// viewport fraction (px, py) of a turned rect -> image fraction (u, v), and back
static void to_uv(uint32_t rot, float px, float py, float *u, float *v) {
    switch (rot) {
    case 1: *u = py, *v = 1 - px; break;
    case 2: *u = 1 - px, *v = 1 - py; break;
    case 3: *u = 1 - py, *v = px; break;
    default: *u = px, *v = py; break;
    }
}
static void from_uv(uint32_t rot, float u, float v, float *px, float *py) {
    switch (rot) {
    case 1: *px = 1 - v, *py = u; break;
    case 2: *px = 1 - u, *py = 1 - v; break;
    case 3: *px = v, *py = 1 - u; break;
    default: *px = u, *py = v; break;
    }
}

uint32_t screen_map(const ScreenRect *r, const ScreenIn *in, uint32_t n, float wx, float wy, uint32_t want, float *sx,
                    float *sy, uint32_t *inside) {
    uint32_t hit = UINT32_MAX, best = 0;
    for (uint32_t i = 0; i < n; i++)   // (the one drawn last on top)
        if (r[i].visible && wx >= r[i].x && wx < r[i].x + r[i].w && wy >= r[i].y && wy < r[i].y + r[i].h &&
            (hit == UINT32_MAX || r[i].order >= best))
            hit = i, best = r[i].order;
    *inside = hit != UINT32_MAX;
    if (hit == UINT32_MAX) {
        hit = want < n ? want : UINT32_MAX;
        for (uint32_t i = 0; hit == UINT32_MAX && i < n; i++) if (in[i].main) hit = i;
        if (hit == UINT32_MAX || !(r[hit].w > 0) || !(r[hit].h > 0)) { *sx = *sy = 0; return UINT32_MAX; }
    }
    const ScreenRect *q = &r[hit];
    float px = (wx - q->x) / q->w, py = (wy - q->y) / q->h, u, v;
    px = px < 0 ? 0 : px > 1 ? 1 : px, py = py < 0 ? 0 : py > 1 ? 1 : py;
    to_uv(q->rot, px, py, &u, &v);
    *sx = u * (float)in[hit].w, *sy = v * (float)in[hit].h;
    if (*sx > (float)in[hit].w - 0.001f) *sx = (float)in[hit].w - 0.001f;   // (the right / bottom edge: the last pixel)
    if (*sy > (float)in[hit].h - 0.001f) *sy = (float)in[hit].h - 0.001f;
    return hit;
}

void screen_unmap(const ScreenRect *r, const ScreenIn *in, uint32_t i, float sx, float sy, float *wx, float *wy) {
    float px, py;
    from_uv(r[i].rot, sx / (float)in[i].w, sy / (float)in[i].h, &px, &py);
    *wx = r[i].x + px * r[i].w, *wy = r[i].y + py * r[i].h;
}

// ---- (HOST_ABI 47) HUD widgets
void screen_hud(const ScreenArea *a, const ScreenIn *in, uint32_t n, const ScreenRect *r, const HudIn *w, uint32_t n_w,
                ScreenRect *out, float *crop) {
    float lw = a->rot & 1 ? a->h : a->w, lh = a->rot & 1 ? a->w : a->h;
    uint32_t m = UINT32_MAX;
    for (uint32_t i = 0; i < n; i++) if (in[i].main) m = i;
    float mx = 0, my = 0, mw = lw, mh = lh;   // the main screen's rect in the arrangement's space (the area if not drawn)
    if (m != UINT32_MAX && r[m].visible) unturn(a->rot, lw, lh, r[m].x - a->x, r[m].y - a->y, r[m].w, r[m].h, &mx, &my, &mw, &mh);
    for (uint32_t i = 0; i < n_w; i++) {
        const HudIn *h = &w[i];
        out[i] = (ScreenRect){.rot = a->rot, .opacity = 1, .order = n + i};
        if (crop) crop[4 * i] = crop[4 * i + 1] = crop[4 * i + 2] = crop[4 * i + 3] = 0;
        if (h->screen >= n || in[h->screen].main) continue;
        const ScreenIn *s = &in[h->screen];
        float cx = fmaxf(h->sx, 0), cy = fmaxf(h->sy, 0);
        float cw = fminf(h->sx + h->sw, (float)s->w) - cx, ch = fminf(h->sy + h->sh, (float)s->h) - cy;
        if (!(cw > 0) || !(ch > 0)) continue;
        if (crop) crop[4 * i] = cx, crop[4 * i + 1] = cy, crop[4 * i + 2] = cw, crop[4 * i + 3] = ch;
        // the size: the source screen drawn at the main screen's height (its display aspect), the crop's part of that
        float k = (h->scale > 0 ? h->scale : 1.0f) * (a->hud_scale > 0 ? a->hud_scale : 1.0f);
        float hh = ch / (float)s->h * mh * k, ww = cw / (float)s->w * mh * s->aspect * k;
        if (ww > lw) hh *= lw / ww, ww = lw;   // (never larger than the area)
        if (hh > lh) ww *= lh / hh, hh = lh;
        if (h->flags & SCREEN_HUD_INTEGER) {   // (HOST_ABI 51) whole multiples of the crop's pixels, nearest the asked height
            float px = s->aspect * (float)s->h / (float)s->w;   // (a source pixel's width / its height)
            float m = fmaxf(floorf(hh / ch + 0.5f), 1.0f);
            while (m > 1 && (m * ch > lh || m * cw * px > lw + 0.01f)) m -= 1;
            hh = m * ch, ww = m * cw * px;
        }
        uint32_t an = h->anchor < 9 ? h->anchor : 0;
        float fx = (float)(an % 3) * 0.5f, fy = (float)(an / 3) * 0.5f;
        float sf = fminf(fmaxf(a->hud_safe, 0), 0.25f) * lh;   // (HOST_ABI 51) the safe margin of area-anchored widgets
        bool win = (h->flags & SCREEN_HUD_IN_WINDOW) != 0;
        if (!win && (h->flags & SCREEN_HUD_PREFER_BARS) && an != 4) {   // (HOST_ABI 51) the bar on the anchor's side holds it
            float bl = mx, br = lw - mx - mw, bt = my, bb = lh - my - mh;
            win = (an % 3 == 0 && bl + 0.5f >= ww + sf) || (an % 3 == 2 && br + 0.5f >= ww + sf) ||
                  (an / 3 == 0 && bt + 0.5f >= hh + sf) || (an / 3 == 2 && bb + 0.5f >= hh + sf);
        }
        float ax = mx, ay = my, aw = mw, ah = mh;   // the anchor's box
        if (win) ax = sf, ay = sf, aw = lw - 2 * sf, ah = lh - 2 * sf;
        float x = ax + fx * (aw - ww) + h->dx * mh, y = ay + fy * (ah - hh) + h->dy * mh;
        x = fminf(fmaxf(x, 0), lw - ww), y = fminf(fmaxf(y, 0), lh - hh);   // (inside the area)
        float X, Y, W, H;
        turn(a->rot, lw, lh, x, y, ww, hh, &X, &Y, &W, &H);
        if (X + W > a->w) X = floorf(a->w) - W;   // (the rounding never leaves the area)
        if (Y + H > a->h) Y = floorf(a->h) - H;
        out[i].x = a->x + X, out[i].y = a->y + Y, out[i].w = W, out[i].h = H, out[i].visible = W > 0 && H > 0;
    }
}

uint32_t screen_hud_top(const HudIn *w, uint32_t n_w) {
    for (uint32_t i = 0; i < n_w; i++)
        if ((w[i].flags & SCREEN_HUD_PREFER_BARS) && w[i].anchor >= 6 && w[i].anchor <= 8) return 1;
    return 0;
}

uint32_t screen_hud_map(const ScreenRect *wr, const float *crop, uint32_t n_w, float wx, float wy, float *sx, float *sy) {
    for (uint32_t j = n_w; j-- > 0;) {   // (the last drawn on top)
        const ScreenRect *q = &wr[j];
        if (!q->visible || !(wx >= q->x && wx < q->x + q->w && wy >= q->y && wy < q->y + q->h)) continue;
        float u, v;
        to_uv(q->rot, (wx - q->x) / q->w, (wy - q->y) / q->h, &u, &v);
        const float *c = &crop[4 * j];
        *sx = c[0] + fminf(u * c[2], c[2] - 0.001f), *sy = c[1] + fminf(v * c[3], c[3] - 0.001f);
        return j;
    }
    return UINT32_MAX;
}
