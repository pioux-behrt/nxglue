// src/setdesc/setdesc.c: the menu rows as shared settings lists (include/syshost_setdesc.h). Public calls only: it
// sits outside the front end and adds no state to the instance.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "syshost_setdesc.h"

#define MAXR SYSHOST_MENU_MAX_ROWS
#define MAXC 16
#define MAXDEV 32

static SyshostMenuRow g_rows[MAXR];
static SetdescItem g_items[SYSHOST_MENU_SECTIONS][MAXR];
static int g_row_of[SYSHOST_MENU_SECTIONS][MAXR];   // item -> g_rows index
static uint32_t g_count[SYSHOST_MENU_SECTIONS];
static SetdescChoice g_ch[MAXR][MAXC];
static int g_n = -1;
static SetdescList g_static[SYSHOST_MENU_SECTIONS], g_inst[SYSHOST_MENU_SECTIONS];
static uint32_t (*g_dev_names)(void *user, const char **out, uint32_t cap);
static void *g_dev_user;
static const char *const k_sec[] = {"audio", "system"};

static uint32_t sd_type(uint32_t t) {
    return t == SYSHOST_SET_BOOL ? SETDESC_BOOL : t == SYSHOST_SET_INT ? SETDESC_INT : t == SYSHOST_SET_CHOICE ? SETDESC_ENUM
         : t == SYSHOST_SET_TEXT ? SETDESC_STRING : SETDESC_DYNENUM;
}
// the rows' apply flags (settings.tsv apply words legacy / setup: menu_flags.inc, tools/gen_menu.sh flags)
#include "menu_flags.inc"
static int in_list(const char *const *l, const char *k) { for (; *l; l++) if (!strcmp(*l, k)) return 1; return 0; }
static int legacy(const char *k) { return in_list(k_legacy_keys, k); }      // keys of the v0.2.1 flat ini files
static int setup_row(const char *k) { return in_list(k_setup_keys, k); }    // also on the first-launch setup options page

static int build(void) {
    if (g_n >= 0) return g_n;
    int n = 0;
    for (int i = 0; i < MAXR; i++) g_rows[i].size = sizeof g_rows[i];
    if (syshost_menu_rows_all(SYSHOST_MENU_ALL, g_rows, MAXR, &n) != SYSHOST_OK) return -1;
    for (int i = 0; i < n; i++) {
        const SyshostMenuRow *r = &g_rows[i];
        uint32_t s = r->section;
        SetdescItem *it = &g_items[s][g_count[s]];
        g_row_of[s][g_count[s]++] = i;
        memset(it, 0, sizeof *it);
        it->size = sizeof *it, it->id = (uint32_t)r->setting, it->type = sd_type(r->type);
        it->flags = (legacy(r->name) ? SETDESC_F_LEGACY_FLAT : 0) | (r->live ? 0 : SETDESC_F_RESTART) |
                    (setup_row(r->name) ? SETDESC_F_SETUP : 0) | (r->type == SYSHOST_SET_TEXT ? SETDESC_F_TEXT_EDIT : 0) |
                    SETDESC_F_ENV_NXGLUE;   // (every row: NXGLUE_<X>, one env prefix)
        it->audience = r->audience, it->order = r->order, it->key = r->name, it->env = r->env, it->label = r->label;
        it->page = r->page, it->help = r->help, it->unit = r->unit;
        it->min = r->min, it->max = r->max, it->step = r->step, it->def = r->def, it->scale = 0;
        it->def_text = r->def_text;
        if (it->type == SETDESC_ENUM) {
            uint32_t c = 0;
            for (; c < r->choice_count && c < MAXC; c++) {
                int32_t v = 0;
                const char *lab = NULL, *txt = NULL;
                if (syshost_menu_choice(r, (int)c, &v, &lab, &txt) != SYSHOST_OK) break;
                g_ch[i][c] = (SetdescChoice){v, lab, txt};
            }
            it->choices = g_ch[i], it->choice_count = c;
        }
    }
    g_n = n;
    return n;
}
static const SyshostMenuRow *row_by_id(uint32_t id) {
    for (int i = 0; i < g_n; i++) if ((uint32_t)g_rows[i].setting == id) return &g_rows[i];
    return NULL;
}
static uint32_t origin_in(uint32_t o) { return o > SETDESC_ORIGIN_ENV ? SYSHOST_ORIGIN_ENV : o; }   // (CLI: ENV)
static int32_t err_out(int e) { return e == SYSHOST_OK ? SETDESC_OK : e == SYSHOST_E_LOCKED ? SETDESC_E_LOCKED : SETDESC_E_RANGE; }

static int32_t cb_get(void *ctx, uint32_t id, int32_t *v) {
    const SyshostMenuRow *r = row_by_id(id);
    if (!r || !v || r->type == SYSHOST_SET_TEXT) return SETDESC_E_INVALID;
    return syshost_menu_get((SyshostInstance *)ctx, r->name, v, NULL, 0, NULL) == SYSHOST_OK ? SETDESC_OK : SETDESC_E_INVALID;
}
static int32_t cb_set(void *ctx, uint32_t id, int32_t v, uint32_t origin) {
    const SyshostMenuRow *r = row_by_id(id);
    if (!r) return SETDESC_E_INVALID;
    char t[32];
    if (r->type == SYSHOST_SET_CHOICE) {
        const char *txt = NULL;
        if (syshost_menu_choice(r, v, NULL, NULL, &txt) != SYSHOST_OK) return SETDESC_E_RANGE;
        snprintf(t, sizeof t, "%s", txt);
    } else if (r->type == SYSHOST_SET_DEVICE || r->type == SYSHOST_SET_TEXT) return SETDESC_E_INVALID;   // (set_text)
    else snprintf(t, sizeof t, "%d", (int)v);
    return err_out(syshost_menu_set((SyshostInstance *)ctx, r->name, t, origin_in(origin)));
}
static int32_t cb_get_text(void *ctx, uint32_t id, char *buf, uint32_t n) {
    const SyshostMenuRow *r = row_by_id(id);
    char t[SYSHOST_MENU_TEXT_SIZE];
    if (!r || syshost_menu_get((SyshostInstance *)ctx, r->name, NULL, t, sizeof t, NULL) != SYSHOST_OK) return SETDESC_E_INVALID;
    if (buf && n) snprintf(buf, n, "%s", t);
    return (int32_t)strlen(t);
}
static int32_t cb_set_text(void *ctx, uint32_t id, const char *text, uint32_t origin) {
    const SyshostMenuRow *r = row_by_id(id);
    if (!r || !text) return SETDESC_E_INVALID;
    return err_out(syshost_menu_set((SyshostInstance *)ctx, r->name, text, origin_in(origin)));
}
static int32_t cb_state(void *ctx, uint32_t id, SetdescState *out) {
    const SyshostMenuRow *r = row_by_id(id);
    uint32_t o = 0;
    if (!r || !out || out->size < SETDESC_STATE_V1_SIZE ||
        syshost_menu_get((SyshostInstance *)ctx, r->name, NULL, NULL, 0, &o) != SYSHOST_OK) return SETDESC_E_INVALID;
    SetdescState st = {sizeof st, o, o == SYSHOST_ORIGIN_ENV, 0, 1, 0};
    memcpy(out, &st, out->size < sizeof st ? out->size : sizeof st);
    return SETDESC_OK;
}
static int32_t cb_choices(void *ctx, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)ctx;
    const SyshostMenuRow *r = row_by_id(id);
    if (!n || !r || r->type != SYSHOST_SET_DEVICE) return SETDESC_E_INVALID;
    const char *names[MAXDEV];
    uint32_t m = g_dev_names ? g_dev_names(g_dev_user, names, MAXDEV) : 0, k = 0;
    if (m > MAXDEV) m = MAXDEV;
    // 0 the display's device (the default, owner 12-10: text ""), 1 the OS default (text "system"), then the devices
    for (uint32_t i = 0; i <= m + 1; i++, k++) {
        if (!out || k >= cap) continue;
        out[k].value = (int32_t)k;
        snprintf(out[k].label, sizeof out[k].label, "%s", i > 1 ? names[i - 2] : i ? "System default" : "Display (default)");
        snprintf(out[k].text, sizeof out[k].text, "%s", i > 1 ? names[i - 2] : i ? "system" : "");
    }
    *n = k;
    return SETDESC_OK;
}

static void list_init(SetdescList *l, int s) {
    memset(l, 0, sizeof *l);
    l->size = sizeof *l, l->version = NXGLUE_ABI, l->owner = "syshost", l->section = k_sec[s];
    l->items = g_items[s], l->count = g_count[s], l->item_stride = sizeof(SetdescItem);
}
const SetdescList *syshost_setdesc_static(int section) {
    if (section < 0 || section >= SYSHOST_MENU_SECTIONS || build() < 0) return NULL;
    if (!g_static[section].size) list_init(&g_static[section], section);
    return &g_static[section];
}
const SetdescList *syshost_setdesc_list(SyshostInstance *inst, int section) {
    if (!inst || section < 0 || section >= SYSHOST_MENU_SECTIONS || build() < 0) return NULL;
    SetdescList *l = &g_inst[section];
    list_init(l, section);
    l->ctx = inst, l->get = cb_get, l->set = cb_set, l->get_text = cb_get_text, l->set_text = cb_set_text;
    l->state = cb_state, l->choices = cb_choices;
    return l;
}
void syshost_setdesc_audio_devices(uint32_t (*names)(void *user, const char **out, uint32_t cap), void *user) {
    g_dev_names = names, g_dev_user = user;
}
