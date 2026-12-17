// src/setdesc/setdesc.c: the menu rows as a shared settings list (include/inputhost_setdesc.h). Public calls only:
// it sits outside the core's seam and adds no state to the instance.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "inputhost_setdesc.h"

#define API __attribute__((visibility("default")))
#define MAXR INPUTHOST_MENU_MAX_ROWS
#define MAXC (INPUTHOST_MAX_CONTROLS + 8)

static InputhostMenuRow g_rows[MAXR];
static SetdescItem g_items[MAXR];
static SetdescChoice g_ch[MAXR][MAXC];
static char g_clab[MAXR][MAXC][SETDESC_CHOICE_LABEL_MAX + 1];
static char g_env[MAXR][40];
static int g_n = -1;
static const InputhostLayout *g_layout;
static SetdescList g_static, g_inst;

static uint32_t sd_type(uint32_t t) {
    return t == INPUTHOST_SET_BOOL ? SETDESC_BOOL : t == INPUTHOST_SET_INT || t == INPUTHOST_SET_FLOAT ? SETDESC_INT : SETDESC_ENUM;
}
// (a choice label is at most 16 characters: a layout's "Right stick press" is shown as "Right stick")
static void short_label(char *dst, const char *src) {
    size_t n = strlen(src);
    if (n > SETDESC_CHOICE_LABEL_MAX && n > 6 && !strcmp(src + n - 6, " press")) n -= 6;
    if (n > SETDESC_CHOICE_LABEL_MAX) n = SETDESC_CHOICE_LABEL_MAX;
    memcpy(dst, src, n), dst[n] = 0;
}

static int build(const InputhostLayout *layout) {
    if (g_n >= 0) return g_n;
    int n = 0;
    for (int i = 0; i < MAXR; i++) g_rows[i].size = sizeof g_rows[i];
    if (inputhost_menu_rows_all(layout, INPUTHOST_MENU_ALL, g_rows, MAXR, &n) != INPUTHOST_OK) return -1;
    for (int i = 0; i < n; i++) {
        const InputhostMenuRow *r = &g_rows[i];
        SetdescItem *it = &g_items[i];
        memset(it, 0, sizeof *it);
        it->size = sizeof *it, it->id = (uint32_t)r->setting, it->type = sd_type(r->type);
        it->flags = SETDESC_F_LEGACY_FLAT | (r->live ? 0 : SETDESC_F_RESTART) | SETDESC_F_ENV_NXGLUE;   // (menu rows: NXGLUE_<NAME>)
        it->audience = r->audience == INPUTHOST_AUD_PLAYER ? SETDESC_AUD_PLAYER
                     : r->audience == INPUTHOST_AUD_ADVANCED ? SETDESC_AUD_ADVANCED : SETDESC_AUD_DEBUG;
        it->order = r->order, it->key = r->name, it->label = r->label, it->page = "controls", it->help = r->help;
        it->unit = r->unit, it->min = r->min, it->max = r->max, it->step = r->step, it->def = r->def;
        it->scale = r->type == INPUTHOST_SET_FLOAT ? r->scale : 0;
        size_t k = 0;
        for (const char *p = r->name; *p && k + 1 < sizeof g_env[i]; p++) g_env[i][k++] = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
        g_env[i][k] = 0;
        it->env = g_env[i];
        if (it->type == SETDESC_ENUM) {
            uint32_t c = 0;
            for (; c < r->choice_count && c < MAXC; c++) {
                const char *lab = NULL, *txt = NULL;
                int32_t v = 0;
                if (inputhost_menu_choice(layout, r, (int)c, &v, &lab, &txt) != INPUTHOST_OK) break;
                short_label(g_clab[i][c], lab);
                g_ch[i][c] = (SetdescChoice){v, g_clab[i][c], txt};
            }
            it->choices = g_ch[i], it->choice_count = c;
        }
    }
    g_layout = layout, g_n = n;
    return n;
}
static const InputhostMenuRow *row_by_id(uint32_t id, int *idx) {
    for (int i = 0; i < g_n; i++) if ((uint32_t)g_rows[i].setting == id) { if (idx) *idx = i; return &g_rows[i]; }
    return NULL;
}
static uint32_t origin_in(uint32_t o) { return o > SETDESC_ORIGIN_ENV ? INPUTHOST_ORIGIN_ENV : o; }   // (CLI: ENV)
static int32_t err_out(InputhostErr e) {
    return e == INPUTHOST_OK ? SETDESC_OK : e == INPUTHOST_E_DENIED ? SETDESC_E_LOCKED : SETDESC_E_RANGE;
}

static int32_t cb_get(void *ctx, uint32_t id, int32_t *v) {
    int i;
    const InputhostMenuRow *r = row_by_id(id, &i);
    InputhostSetting s = {sizeof s};
    if (!r || !v || inputhost_setting_get((InputhostInstance *)ctx, r->name, &s) != INPUTHOST_OK) return SETDESC_E_INVALID;
    *v = r->type == INPUTHOST_SET_FLOAT ? (int32_t)lround(s.f * r->scale) : s.i;
    return SETDESC_OK;
}
static int32_t cb_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    int i;
    const InputhostMenuRow *r = row_by_id(id, &i);
    if (!r) return SETDESC_E_INVALID;
    char t[64];
    const SetdescItem *it = &g_items[i];
    if (it->type == SETDESC_ENUM) {
        const char *txt = NULL;
        for (uint32_t c = 0; c < it->choice_count; c++) if (it->choices[c].value == v) txt = it->choices[c].text;
        if (!txt) return SETDESC_E_RANGE;
        snprintf(t, sizeof t, "%s", txt);
    } else {
        if (v < r->min || v > r->max) return SETDESC_E_RANGE;
        if (r->type == INPUTHOST_SET_FLOAT) snprintf(t, sizeof t, "%.6g", (double)v / r->scale);
        else snprintf(t, sizeof t, "%d", (int)v);
    }
    return err_out(inputhost_setting_set((InputhostInstance *)ctx, r->name, t, (int)origin_in(origin)));
}
static int32_t cb_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    int i;
    const InputhostMenuRow *r = row_by_id(id, &i);
    int32_t v;
    if (!r || cb_get(ctx, id, &v) != SETDESC_OK) return SETDESC_E_INVALID;
    char t[64] = "";
    const SetdescItem *it = &g_items[i];
    if (it->type == SETDESC_ENUM) {
        for (uint32_t c = 0; c < it->choice_count; c++) if (it->choices[c].value == v) snprintf(t, sizeof t, "%s", it->choices[c].text);
    } else if (it->scale > 1) {   // (the aggregator's text form: "1.00" for 100 with scale 100)
        int d = 0;
        for (int32_t s = it->scale; s > 1 && s % 10 == 0; s /= 10) d++;
        snprintf(t, sizeof t, "%.*f", d, (double)v / it->scale);
    } else snprintf(t, sizeof t, "%d", (int)v);
    int32_t len = (int32_t)strlen(t);
    if (buf && n) snprintf(buf, n, "%s", t);
    return len;
}
static int32_t cb_set_text(void *ctx, uint32_t id, const char *text, uint32_t origin) {
    const InputhostMenuRow *r = row_by_id(id, NULL);
    if (!r || !text) return SETDESC_E_INVALID;
    return err_out(inputhost_setting_set((InputhostInstance *)ctx, r->name, text, (int)origin_in(origin)));
}
static int32_t cb_state(void *ctx, uint32_t id, SetdescState *out) {
    const InputhostMenuRow *r = row_by_id(id, NULL);
    if (!r || !out || out->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    InputhostSetting s = {sizeof s};
    if (inputhost_setting_get((InputhostInstance *)ctx, r->name, &s) != INPUTHOST_OK) return SETDESC_E_INVALID;
    InputhostMenuRow shown[MAXR];
    int n = 0, avail = 0;
    for (int k = 0; k < MAXR; k++) shown[k].size = sizeof shown[k];
    inputhost_menu_rows((InputhostInstance *)ctx, (int)r->section, shown, MAXR, &n);
    for (int k = 0; k < n && k < MAXR; k++) avail |= shown[k].setting == r->setting;
    SetdescState st = {sizeof st, s.origin, s.origin == INPUTHOST_ORIGIN_ENV, 0, (uint32_t)avail, 0};
    memcpy(out, &st, out->size < sizeof st ? out->size : sizeof st);
    return SETDESC_OK;
}
static int32_t cb_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)ctx, (void)id, (void)out, (void)cap;
    if (n) *n = 0;
    return SETDESC_E_INVALID;   // (no DYNENUM rows)
}

static void list_init(SetdescList *l) {
    memset(l, 0, sizeof *l);
    l->size = sizeof *l, l->version = NXGLUE_ABI, l->owner = "inputhost", l->section = "input";
    l->items = g_items, l->count = (uint32_t)g_n, l->item_stride = sizeof(SetdescItem);
}
API const SetdescList *inputhost_setdesc_static(const InputhostLayout *layout) {
    if (build(layout) < 0 || g_layout != layout) return NULL;
    if (!g_static.size) list_init(&g_static);
    return &g_static;
}
API const SetdescList *inputhost_setdesc_list(InputhostInstance *ih, const InputhostLayout *layout) {
    if (!ih || build(layout) < 0 || g_layout != layout) return NULL;
    list_init(&g_inst);
    g_inst.ctx = ih, g_inst.get = cb_get, g_inst.set = cb_set, g_inst.get_text = cb_get_text, g_inst.set_text = cb_set_text;
    g_inst.state = cb_state, g_inst.choices = cb_choices;
    return &g_inst;
}
