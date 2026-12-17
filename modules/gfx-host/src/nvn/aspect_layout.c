// SPDX-License-Identifier: MIT
// The present's aspect layout: aspect_layout.h (research/aspect-narrow-design-20261202.md §4.1). Pure.
#include "aspect_layout.h"
#include <math.h>
#include <string.h>

static const char *const names[ASPECT_N] = {"fit", "fill", "crop", "zoom", "stretch"};
const char *aspect_name(int m) { return m >= 0 && m < ASPECT_N ? names[m] : "?"; }
int aspect_parse(const char *s) {
    if (!s || !*s) return -1;
    for (int i = 0; i < ASPECT_N; i++)
        if (!strcmp(s, names[i])) return i;
    if (s[0] >= '0' && s[0] < '0' + ASPECT_N && !s[1]) return s[0] - '0';
    return -1;
}

static double clamp(double v, double a, double b) { return v < a ? a : v > b ? b : v; }

void aspect_layout(double dw, double dh, int mode, double z, double zmax, double fx, double fy, AspectLayout *o) {
    memset(o, 0, sizeof *o);
    if (!(dw > 0) || !(dh > 0)) dw = 1920, dh = 1080;
    double fit = fmin(dw / 1920.0, dh / 1080.0), cover = fmax(dw / 1920.0, dh / 1080.0);
    o->fit = fit, o->cover = cover, o->shape = 1.0, o->ui_k = 1.0;
    double sw, sh;   // the scene image's size in window pixels
    if (mode == ASPECT_FILL || mode == ASPECT_STRETCH) {
        sw = dw, sh = dh;
        o->s = dh / 1080.0;
        if (mode == ASPECT_FILL) o->shape = (dw / dh) / (16.0 / 9.0);
    } else {
        double zz = mode == ASPECT_CROP ? 1.0 : mode == ASPECT_ZOOM ? clamp(z, 0, 1) : 0.0;
        zz *= clamp(zmax, 0, 1);
        o->s = fit * pow(cover / fit, zz);
        sw = 1920.0 * o->s, sh = 1080.0 * o->s;
        o->ui_k = fit / o->s;
    }
    // the scene rect: centred, moved by the focus within the overflow only
    double ox = sw > dw ? (sw - dw) * 0.5 : 0, oy = sh > dh ? (sh - dh) * 0.5 : 0;
    o->scene_w = sw, o->scene_h = sh;
    o->scene_x = (dw - sw) * 0.5 - clamp(fx, -1, 1) * ox;
    o->scene_y = (dh - sh) * 0.5 - clamp(fy, -1, 1) * oy;
    o->vis_x = fmax(0, o->scene_x), o->vis_y = fmax(0, o->scene_y);
    o->vis_w = fmin(dw, o->scene_x + sw) - o->vis_x, o->vis_h = fmin(dh, o->scene_y + sh) - o->vis_y;
    o->uv_x = (o->vis_x - o->scene_x) / sw, o->uv_y = (o->vis_y - o->scene_y) / sh;
    o->uv_w = o->vis_w / sw, o->uv_h = o->vis_h / sh;
    o->cut = o->uv_w < 1 - 1e-9 || o->uv_h < 1 - 1e-9;
    // the UI: whole at the fit scale, centred in the window (fill / stretch: the image's own, exec_draw's 16:9 box)
    if (mode == ASPECT_FILL || mode == ASPECT_STRETCH) {
        o->ui_w = mode == ASPECT_FILL ? 1920.0 * dh / 1080.0 : dw, o->ui_h = dh;
        if (o->ui_w > dw) o->ui_w = dw, o->ui_h = dw * 1080.0 / 1920.0;
    } else o->ui_w = 1920.0 * fit, o->ui_h = 1080.0 * fit;
    o->ui_x = (dw - o->ui_w) * 0.5, o->ui_y = (dh - o->ui_h) * 0.5;
    o->ui_cx = (dw * 0.5 - o->scene_x) / sw, o->ui_cy = (dh * 0.5 - o->scene_y) / sh;
}

int aspect_draw_composite(char split_kind, int reads_scene, int fade, int fill_after_comp) {
    return split_kind == 'c' || reads_scene || fade || fill_after_comp;
}

int aspect_present_source(unsigned gen, unsigned tex_gen, int tex_squeezed, unsigned frame_gen) {
    if (tex_gen == gen && tex_squeezed) return 2;
    if (frame_gen == gen) return 1;
    return 0;
}
