// gfx-host: the screen view's pure part (screen_core.h): the page copy, navigation and layout. No Vulkan, no clock.
// SPDX-License-Identifier: MIT
#include "screen_core.h"
#include "ui_font.h"

#include <stdio.h>
#include <string.h>

// ---- colours (ABGR, the HUD's order: the low byte is red)
#define C_TEXT     0xFFEFF4F6u   // paper #F6F4EF (ui-style 11-18)
#define C_DIM      0xFFBDAEA4u   // dim #A4AEBD
#define C_FAINT    0xFF7C7C7Cu
#define C_TITLE    0xFF40C8FFu   // amber
#define C_ERROR    0xFF5A5AFFu   // red
#define C_PATH     0xFFF0D8A0u   // pale blue
#define C_HELP     0xFFE8E0A0u   // pale cyan
#define C_HI_FG    0xFFFFFFFFu   // white on
#define C_HI_BG    0xF0AA6A34u   // the select bar: mid-blue #346AAA
#define C_PANEL_BG 0x73000000u   // over the art's darkened band
#define C_FULL_BG  0xB8000000u
#define C_BAR_BG   0xFF3A3028u
#define C_BAR_FG   0xFF40C0FFu
#define C_BAR_EDGE 0xFF8A7A68u

static const char *const icon_txt[GFXHOST_SCREEN_ICON_COUNT] = {"  ", "/ ", "..", "= ", "U ", "@ ", "ok", ">>", "--", "!!", "XX"};
static const uint32_t icon_col[GFXHOST_SCREEN_ICON_COUNT] = {
    C_TEXT, 0xFF60D8F0u, C_DIM, 0xFFF0D070u, 0xFFF0D070u, 0xFF60E070u, 0xFF60E070u, C_TITLE, C_FAINT, C_TITLE, C_ERROR};

// ---------------------------------------------------------------- the page copy
static const char *sdup(ScrPage *p, const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    if (n > 1023) n = 1023;
    if (p->used + n + 1 > SCR_ARENA) { p->cut = true; return ""; }
    char *d = p->arena + p->used;
    for (size_t i = 0; i < n; i++) d[i] = (s[i] >= 32 && s[i] < 127) ? s[i] : ' ';
    d[n] = 0;
    p->used += (uint32_t)n + 1;
    return d;
}

bool scr_page_copy(ScrPage *p, const GfxhostScreenView *v) {
    if (!v || v->size < GFXHOST_SCREEN_VIEW_SIZE_V22 || v->layout > GFXHOST_SCREEN_FULL) return false;
    const int32_t *images = v->size >= offsetof(GfxhostScreenView, images) + sizeof v->images ? v->images : NULL;   // (HOST_ABI 49)
    p->used = 0, p->cut = false;
    p->layout = v->layout, p->page = v->page, p->flags = v->flags;
    p->title = sdup(p, v->title), p->path = sdup(p, v->path);
    p->footer_set = v->footer != NULL;
    p->footer = sdup(p, v->footer);
    p->n_body = 0;
    for (uint32_t i = 0; v->body && i < v->n_body && i < GFXHOST_SCREEN_MAX_LINES; i++) p->body[p->n_body++] = sdup(p, v->body[i] ? v->body[i] : "");
    p->n_tail = 0;
    for (uint32_t i = 0; v->tail && i < v->n_tail && i < GFXHOST_SCREEN_MAX_LINES; i++) p->tail[p->n_tail++] = sdup(p, v->tail[i] ? v->tail[i] : "");
    p->n_items = 0;
    for (uint32_t i = 0; v->items && i < v->n_items && i < GFXHOST_SCREEN_MAX_ITEMS; i++) {
        const GfxhostScreenItem *s = &v->items[i];
        ScrItem *d = &p->items[p->n_items++];
        d->kind = s->kind <= GFXHOST_SCREEN_ITEM_TEXT ? s->kind : GFXHOST_SCREEN_ITEM_TEXT;
        d->icon = s->icon < GFXHOST_SCREEN_ICON_COUNT ? s->icon : GFXHOST_SCREEN_ICON_NONE;
        d->flags = s->flags, d->id = s->id;
        d->label = sdup(p, s->label ? s->label : ""), d->value = sdup(p, s->value), d->help = sdup(p, s->help);
        d->image = images && images[i] > 0 ? images[i] : 0, d->image_slot = 0;
    }
    p->cursor = v->cursor;
    memset(&p->progress, 0, sizeof p->progress);
    if (v->progress) {
        const GfxhostScreenProgress *g = v->progress;
        p->progress.on = true;
        p->progress.permille = g->permille > 1000 ? 1000 : g->permille;
        p->progress.phase = g->phase, p->progress.n_phases = g->n_phases;
        p->progress.phase_label = sdup(p, g->phase_label), p->progress.count = sdup(p, g->count), p->progress.eta = sdup(p, g->eta);
        p->progress.elapsed_ms = g->elapsed_ms;
    }
    return true;
}

bool scr_selectable(const ScrPage *p, int i) {
    if (i < 0 || (uint32_t)i >= p->n_items) return false;
    return p->items[i].kind != GFXHOST_SCREEN_ITEM_TEXT && !(p->items[i].flags & GFXHOST_SCREEN_IF_DISABLED);
}
static int first_sel(const ScrPage *p) {
    for (uint32_t i = 0; i < p->n_items; i++) if (scr_selectable(p, (int)i)) return (int)i;
    return -1;
}
static int last_sel(const ScrPage *p) {
    for (int i = (int)p->n_items - 1; i >= 0; i--) if (scr_selectable(p, i)) return i;
    return -1;
}
// From i, steps (+ down, - up) selectable rows, stopping at the ends (no wrap)
static int step_sel(const ScrPage *p, int i, int steps) {
    if (i < 0) return first_sel(p);
    int dir = steps < 0 ? -1 : 1, n = steps < 0 ? -steps : steps;
    for (int k = 0; k < n; k++) {
        int j = i + dir;
        while (j >= 0 && (uint32_t)j < p->n_items && !scr_selectable(p, j)) j += dir;
        if (j < 0 || (uint32_t)j >= p->n_items) break;
        i = j;
    }
    return i;
}

// ---------------------------------------------------------------- background placement
void scr_bg_place(const ScrBgGeom *g, int W, int H, ScrBgPlace *o) {
    memset(o, 0, sizeof *o);
    if (!g || !g->w || !g->h || W <= 0 || H <= 0) return;
    int w = (int)g->w, h = (int)g->h;
    int s = (W + w - 1) / w, sy = (H + h - 1) / h;
    if (sy > s) s = sy;
    if (s < 1) s = 1;
    int SW = w * s, SH = h * s;
    GfxhostScreenRect sf = g->safe;
    if (sf.w <= 0 || sf.h <= 0) sf = (GfxhostScreenRect){0, 0, w, h};
    int c0 = g->crop0, c1 = g->crop1;
    if (c1 <= c0) c0 = 0, c1 = w;
    // centred on the crop range (x) and the image (y), in art pixels then whole art pixels only
    int ox = ((c0 + c1) * s - W) / 2, oy = (SH - H) / 2;
    // keep the safe rect in the window (when it fits)
    int sl = sf.x * s, sr = (sf.x + sf.w) * s, st = sf.y * s, sb = (sf.y + sf.h) * s;
    if (sr - sl <= W) { if (sl < ox) ox = sl; if (sr > ox + W) ox = sr - W; }
    if (sb - st <= H) { if (st < oy) oy = st; if (sb > oy + H) oy = sb - H; }
    if (ox > SW - W) ox = SW - W;
    if (oy > SH - H) oy = SH - H;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;
    ox -= ox % s, oy -= oy % s;   // (whole art pixels: every art pixel is s x s in the window)
    o->scale = s;
    o->src_x = ox / s, o->src_y = oy / s;
    o->src_w = (W + s - 1) / s, o->src_h = (H + s - 1) / s;
    if (o->src_x + o->src_w > w) o->src_w = w - o->src_x;
    if (o->src_y + o->src_h > h) o->src_h = h - o->src_y;
    o->dst_w = o->src_w * s, o->dst_h = o->src_h * s;
    int x0 = sl - ox, y0 = st - oy, x1 = sr - ox, y1 = sb - oy;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    o->safe_win = (GfxhostScreenRect){x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
}

// ---------------------------------------------------------------- text helpers
int scr_wrap(const char *s, int width, char out[][SCR_COLS_MAX + 1], int max) {
    if (width > SCR_COLS_MAX) width = SCR_COLS_MAX;
    if (width < 8) width = 8;
    int n = 0;
    if (!s) return 0;
    if (!*s) { if (max > 0) out[0][0] = 0; return max > 0; }
    while (*s && n < max) {
        while (*s == ' ') s++;
        if (!*s) break;
        int len = (int)strlen(s);
        int take = len;
        if (len > width) {
            take = width;
            int cut = -1;
            for (int i = width; i > 0; i--) if (s[i] == ' ') { cut = i; break; }
            if (cut < 0) for (int i = width - 1; i > 0; i--) if (s[i] == '/') { cut = i + 1; break; }
            if (cut > width / 3) take = cut;
        }
        memcpy(out[n], s, (size_t)take);
        out[n][take] = 0;
        while (take > 0 && out[n][take - 1] == ' ') out[n][--take] = 0;
        n++;
        s += take;
    }
    return n;
}

void scr_elapsed(uint64_t ms, char *out, int n) {
    uint64_t s = ms / 1000;
    if (s >= 3600) snprintf(out, (size_t)n, "%llu:%02llu:%02llu", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60));
    else snprintf(out, (size_t)n, "%llu:%02llu", (unsigned long long)(s / 60), (unsigned long long)(s % 60));
}

// s cut to width: the end replaced by "..." (left: the start, for paths)
static void fit(char *dst, const char *s, int width, bool left) {
    int len = s ? (int)strlen(s) : 0;
    if (width < 0) width = 0;
    if (len <= width) { memcpy(dst, s ? s : "", (size_t)len); dst[len] = 0; return; }
    if (width <= 3) { memcpy(dst, s, (size_t)width); dst[width] = 0; return; }
    if (left) { memcpy(dst, "...", 3); memcpy(dst + 3, s + len - (width - 3), (size_t)(width - 3)); }
    else { memcpy(dst, s, (size_t)(width - 3)); memcpy(dst + width - 3, "...", 3); }
    dst[width] = 0;
}

void scr_default_footer(const ScrPage *p, uint32_t flags, char *out, int n) {
    (void)flags;
    bool opt = false, act = false, entry = false;
    for (uint32_t i = 0; i < p->n_items; i++) {
        if (!scr_selectable(p, (int)i)) continue;
        if (p->items[i].kind == GFXHOST_SCREEN_ITEM_OPTION) opt = true;
        else if (p->items[i].kind == GFXHOST_SCREEN_ITEM_ENTRY) entry = true;
        else act = true;
    }
    if (opt) snprintf(out, (size_t)n, "Up/Down move  Left/Right change  B back  L3+R3 details");
    else if (entry) snprintf(out, (size_t)n, "Up/Down move  A open  B back  L3+R3 details");
    else if (act) snprintf(out, (size_t)n, "Up/Down move  A select  B back  L3+R3 details");
    else snprintf(out, (size_t)n, "B back  L3+R3 details");
}

// ---------------------------------------------------------------- navigation
void scr_nav_reset(ScrNav *n, uint32_t flags) {
    memset(n, 0, sizeof *n);
    n->cursor = -1, n->last_click_index = -1, n->prev_mx = n->prev_my = -1;
    n->flags = flags;
}

void scr_nav_page(ScrNav *n, const ScrPage *p) {
    if (!n->have_page || p->page != n->page || (p->flags & GFXHOST_SCREEN_V_CURSOR)) {
        bool same = n->have_page && p->page == n->page;   // (a cursor set to where it already is changes nothing)
        int c = scr_selectable(p, p->cursor) ? p->cursor : first_sel(p);
        n->have_page = true, n->page = p->page;
        if (!same || c != n->cursor) n->scroll = 0, n->last_click_index = -1;
        n->cursor = c;
        return;
    }
    if (n->cursor >= (int)p->n_items) n->cursor = (int)p->n_items - 1;
    if (!scr_selectable(p, n->cursor)) {
        int down = step_sel(p, n->cursor, 1), up = step_sel(p, n->cursor, -1);
        n->cursor = scr_selectable(p, down) ? down : scr_selectable(p, up) ? up : first_sel(p);
    }
}

enum { A_NONE = 0, A_UP, A_DOWN, A_LEFT, A_RIGHT, A_ACCEPT, A_BACK, A_PGUP, A_PGDN, A_HOME, A_END };
enum { SRC_PAD = 1, SRC_KEY = 2 };

typedef struct {
    ScrNav *n;
    const ScrPage *p;
    int page_rows;
    uint64_t now;
    int last_src, last_act;     // (de-duplication)
    bool quit, details, back, x, y, hidden, moved;
    int act_kind;               // 0, EV_ACTIVATE, EV_CHANGE
    int act_index, delta;
} Acc;

// One navigation action from a source; mirrored pad / key presses within 30 ms count once
static void act(Acc *a, int src, int what) {
    ScrNav *n = a->n;
    if (what >= A_UP && what <= A_BACK) {
        if (n->pad_dir_ev && (n->pad_dir_ev >> 4) != src && (n->pad_dir_ev & 15) == what && a->now - n->pad_ev_t <= SCR_DEDUP_NS) {
            n->pad_dir_ev = 0;   // (the mirror of the last press: dropped once)
            return;
        }
        n->pad_dir_ev = (src << 4) | what, n->pad_ev_t = a->now;
    }
    const ScrPage *p = a->p;
    int c = n->cursor;
    switch (what) {
    case A_UP: c = step_sel(p, c, -1); break;
    case A_DOWN: c = step_sel(p, c, 1); break;
    case A_PGUP: c = step_sel(p, c, -a->page_rows); break;
    case A_PGDN: c = step_sel(p, c, a->page_rows); break;
    case A_HOME: c = first_sel(p); break;
    case A_END: c = last_sel(p); break;
    case A_LEFT: case A_RIGHT:
        if (scr_selectable(p, c) && p->items[c].kind == GFXHOST_SCREEN_ITEM_OPTION && !a->act_kind)
            a->act_kind = GFXHOST_SCREEN_EV_CHANGE, a->act_index = c, a->delta = what == A_LEFT ? -1 : 1;
        return;
    case A_ACCEPT:
        if (scr_selectable(p, c) && !a->act_kind) {
            bool opt = p->items[c].kind == GFXHOST_SCREEN_ITEM_OPTION;
            a->act_kind = opt ? GFXHOST_SCREEN_EV_CHANGE : GFXHOST_SCREEN_EV_ACTIVATE, a->act_index = c, a->delta = opt ? 1 : 0;
        }
        return;
    case A_BACK: a->back = true; return;
    default: return;
    }
    if (c != n->cursor) n->cursor = c, a->moved = true;
}

static int hit(const ScrLayout *lay, int x, int y) {
    if (!lay || x < 0 || y < 0) return -1;
    for (int i = 0; i < lay->nhits; i++) {
        const ScrHit *h = &lay->hits[i];
        if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) return h->index;
    }
    return -1;
}

void scr_nav_input(ScrNav *n, const ScrPage *p, const ScrLayout *lay, const GfxhostPadState *pad, uint32_t keys,
                   const GfxhostScreenPointer *mouse, uint64_t now, GfxhostScreenOut *out) {
    uint32_t size = out->size;
    memset(out, 0, sizeof *out);
    out->size = size, out->item = -1, out->index = -1;
    Acc a = {.n = n, .p = p, .now = now, .act_index = -1};
    a.page_rows = lay && lay->list_rows > 1 ? lay->list_rows - 1 : 8;
    // ---- the pad
    uint32_t b = pad ? pad->buttons : 0;
    uint32_t edge = b & ~n->prev_buttons;
    n->prev_buttons = b;
    int32_t lx = pad ? pad->lx : 0, ly = pad ? pad->ly : 0;
    int dir = 0;
    if ((b & GFXHOST_PAD_DPAD_UP) || ly > SCR_STICK) dir = A_UP;
    else if ((b & GFXHOST_PAD_DPAD_DOWN) || ly < -SCR_STICK) dir = A_DOWN;
    else if ((b & GFXHOST_PAD_DPAD_LEFT) || lx < -SCR_STICK) dir = A_LEFT;
    else if ((b & GFXHOST_PAD_DPAD_RIGHT) || lx > SCR_STICK) dir = A_RIGHT;
    else if (b & GFXHOST_PAD_LSHOULDER) dir = A_PGUP;     // (L1 / R1 repeat like the D-pad: a pad has no Home / End)
    else if (b & GFXHOST_PAD_RSHOULDER) dir = A_PGDN;
    int press = 0;
    if (dir != n->rep_dir) {
        n->rep_dir = dir;
        if (dir) press = dir, n->rep_t = now + SCR_REPEAT_FIRST_NS;
    } else if (dir && now >= n->rep_t) {
        press = dir;
        n->rep_t = now - n->rep_t > SCR_REPEAT_NEXT_NS ? now + SCR_REPEAT_NEXT_NS : n->rep_t + SCR_REPEAT_NEXT_NS;
    }
    const uint32_t l3r3 = GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK, bs = GFXHOST_PAD_BACK | GFXHOST_PAD_START;
    bool chord = (b & l3r3) == l3r3 && (edge & l3r3);
    if (chord || (edge & GFXHOST_PAD_GUIDE)) a.details = true;
    if ((b & bs) == bs && (edge & bs) && (n->flags & GFXHOST_SCREEN_F_BACK_START_QUITS)) a.quit = true;
    if (press) act(&a, SRC_PAD, press);
    if (edge & GFXHOST_PAD_EAST) act(&a, SRC_PAD, A_ACCEPT);
    if (edge & GFXHOST_PAD_SOUTH) act(&a, SRC_PAD, A_BACK);
    if (edge & GFXHOST_PAD_NORTH) a.x = true;
    if (edge & GFXHOST_PAD_WEST) a.y = true;
    if ((edge & GFXHOST_PAD_BACK) && !(b & GFXHOST_PAD_START)) a.hidden = true;   // (Select alone; with Start it is the quit chord)
    // ---- the keyboard
    static const struct { uint32_t k; int a; } km[] = {
        {GFXHOST_SCREEN_KEY_UP, A_UP}, {GFXHOST_SCREEN_KEY_DOWN, A_DOWN}, {GFXHOST_SCREEN_KEY_LEFT, A_LEFT},
        {GFXHOST_SCREEN_KEY_RIGHT, A_RIGHT}, {GFXHOST_SCREEN_KEY_PGUP, A_PGUP}, {GFXHOST_SCREEN_KEY_PGDN, A_PGDN},
        {GFXHOST_SCREEN_KEY_HOME, A_HOME}, {GFXHOST_SCREEN_KEY_END, A_END}, {GFXHOST_SCREEN_KEY_ENTER, A_ACCEPT},
        {GFXHOST_SCREEN_KEY_BACK, A_BACK}};
    for (unsigned i = 0; i < sizeof km / sizeof km[0]; i++) if (keys & km[i].k) act(&a, SRC_KEY, km[i].a);
    if (keys & GFXHOST_SCREEN_KEY_DETAILS) a.details = true;
    if (keys & GFXHOST_SCREEN_KEY_X) a.x = true;
    if (keys & GFXHOST_SCREEN_KEY_Y) a.y = true;
    if (keys & GFXHOST_SCREEN_KEY_HIDDEN) a.hidden = true;
    if (keys & GFXHOST_SCREEN_KEY_QUIT) a.quit = true;
    // ---- the mouse
    bool text = false;
    if (mouse && mouse->size >= sizeof *mouse) {
        uint32_t mb = mouse->buttons, medge = mb & ~n->prev_mouse;
        n->prev_mouse = mb;
        int h = hit(lay, mouse->x, mouse->y);
        bool motion = mouse->x != n->prev_mx || mouse->y != n->prev_my;
        n->prev_mx = mouse->x, n->prev_my = mouse->y;
        if (motion && h >= 0 && scr_selectable(p, h) && h != n->cursor) n->cursor = h, a.moved = true;
        if ((medge & 1) && h >= 0 && scr_selectable(p, h) && !a.act_kind) {
            uint32_t k = p->items[h].kind;
            if (h != n->cursor) n->cursor = h, a.moved = true;
            if (k == GFXHOST_SCREEN_ITEM_ACTION) a.act_kind = GFXHOST_SCREEN_EV_ACTIVATE, a.act_index = h;
            else if (k == GFXHOST_SCREEN_ITEM_OPTION) a.act_kind = GFXHOST_SCREEN_EV_CHANGE, a.act_index = h, a.delta = 1;
            else if (n->last_click_index == h && now - n->last_click_t <= SCR_DOUBLE_CLICK_NS) {
                a.act_kind = GFXHOST_SCREEN_EV_ACTIVATE, a.act_index = h;
                n->last_click_index = -1;
            } else n->last_click_index = h, n->last_click_t = now;
        }
        if ((medge & 2) && h >= 0 && scr_selectable(p, h) && p->items[h].kind == GFXHOST_SCREEN_ITEM_OPTION && !a.act_kind)
            a.act_kind = GFXHOST_SCREEN_EV_CHANGE, a.act_index = h, a.delta = -1, n->cursor = h;
        if (mouse->wheel) {
            int c = step_sel(p, n->cursor, -3 * mouse->wheel);
            if (c != n->cursor) n->cursor = c, a.moved = true;
        }
        if (mouse->text && *mouse->text) {
            text = true;
            snprintf(out->text, sizeof out->text, "%s", mouse->text);
        }
    }
    // ---- one event
    out->cursor = n->cursor;
    if (a.quit) out->event = GFXHOST_SCREEN_EV_QUIT;
    else if (a.details) out->event = GFXHOST_SCREEN_EV_DETAILS;
    else if (text) out->event = GFXHOST_SCREEN_EV_TEXT;
    else if (a.back) out->event = GFXHOST_SCREEN_EV_BACK;
    else if (a.x) out->event = GFXHOST_SCREEN_EV_X;
    else if (a.y) out->event = GFXHOST_SCREEN_EV_Y;
    else if (a.hidden) out->event = GFXHOST_SCREEN_EV_HIDDEN;
    else if (a.act_kind) {
        out->event = (uint32_t)a.act_kind, out->index = a.act_index, out->delta = a.delta;
        out->item = p->items[a.act_index].id;
    } else if (a.moved) out->event = GFXHOST_SCREEN_EV_MOVE;
    if (out->event != GFXHOST_SCREEN_EV_ACTIVATE && out->event != GFXHOST_SCREEN_EV_CHANGE && scr_selectable(p, n->cursor))
        out->index = n->cursor, out->item = p->items[n->cursor].id;
}

// ---------------------------------------------------------------- layout
// The page as logical lines; the list is one block of rows that scrolls
enum { L_TITLE = 1, L_PATH, L_BODY, L_BLANK, L_PHASE, L_BAR, L_INFO, L_LIST, L_HELP, L_TAIL, L_FOOTER };
typedef struct { int kind; char text[SCR_COLS_MAX + 1]; int arg; } Line;

typedef struct {
    Line l[SCR_FULL_ROWS * 2 + GFXHOST_SCREEN_MAX_LINES * 4];
    int n;
    int list_at;                 // the L_LIST line (-1: none)
} Lines;

static void add(Lines *ls, int kind, const char *t, int arg) {
    if (ls->n >= (int)(sizeof ls->l / sizeof ls->l[0])) return;
    Line *l = &ls->l[ls->n++];
    l->kind = kind, l->arg = arg;
    snprintf(l->text, sizeof l->text, "%s", t ? t : "");
}

static bool page_has_help(const ScrPage *p) {
    for (uint32_t i = 0; i < p->n_items; i++) if (p->items[i].help && *p->items[i].help) return true;
    return false;
}
static bool page_has_icons(const ScrPage *p) {
    for (uint32_t i = 0; i < p->n_items; i++) if (p->items[i].icon || p->items[i].image) return true;   // (an image id keeps the
    return false;                                                                                       // column, kept or not)
}

// Every line but the list's rows (one L_LIST line stands for them), wrapped to cols. Returns the fixed lines' count.
static int build_lines(const ScrPage *p, int cols, Lines *ls) {
    ls->n = 0, ls->list_at = -1;
    char w[GFXHOST_SCREEN_MAX_LINES * 3][SCR_COLS_MAX + 1];
    if (p->title && *p->title) { char t[SCR_COLS_MAX + 1]; fit(t, p->title, cols, false); add(ls, L_TITLE, t, 0); }
    if (p->path && *p->path) { char t[SCR_COLS_MAX + 1]; fit(t, p->path, cols, true); add(ls, L_PATH, t, 0); }
    if (ls->n) add(ls, L_BLANK, "", 0);
    int nb = 0;
    for (uint32_t i = 0; i < p->n_body; i++) {
        int k = scr_wrap(p->body[i], cols, w, (int)(sizeof w / sizeof w[0]));
        if (!*p->body[i]) { add(ls, L_BLANK, "", 0); continue; }
        for (int j = 0; j < k; j++) add(ls, L_BODY, w[j], 0), nb++;
    }
    if (p->n_body) add(ls, L_BLANK, "", 0);
    if (p->progress.on) {
        const ScrProgress *g = &p->progress;
        char t[160];
        if (g->n_phases) snprintf(t, sizeof t, "Step %u of %u: %s", g->phase, g->n_phases, g->phase_label ? g->phase_label : "");
        else snprintf(t, sizeof t, "%s", g->phase_label ? g->phase_label : "");
        char pc[16] = "";
        if (g->permille >= 0) snprintf(pc, sizeof pc, "%d%%", g->permille / 10);
        char line[SCR_COLS_MAX + 1];
        int room = cols - (int)strlen(pc) - 1;
        fit(line, t, room, false);
        int len = (int)strlen(line);
        memset(line + len, ' ', (size_t)(cols - len));
        memcpy(line + cols - strlen(pc), pc, strlen(pc));
        line[cols] = 0;
        if (t[0] || pc[0]) add(ls, L_PHASE, line, 0);
        if (g->permille >= 0) add(ls, L_BAR, "", g->permille);
        char info[200] = "", el[24];
        if (g->count && *g->count) snprintf(info, sizeof info, "%s", g->count);
        if (g->eta && *g->eta) snprintf(info + strlen(info), sizeof info - strlen(info), "%s%s", info[0] ? "   " : "", g->eta);
        if (g->elapsed_ms) {
            scr_elapsed(g->elapsed_ms, el, sizeof el);
            snprintf(info + strlen(info), sizeof info - strlen(info), "%selapsed %s", info[0] ? "   " : "", el);
        }
        if (info[0]) { fit(line, info, cols, false); add(ls, L_INFO, line, 0); }
        add(ls, L_BLANK, "", 0);
    }
    if (p->n_items) { ls->list_at = ls->n; add(ls, L_LIST, "", 0); }
    if (page_has_help(p)) add(ls, L_HELP, "", 0);
    if (p->n_tail) {
        add(ls, L_BLANK, "", 0);
        for (uint32_t i = 0; i < p->n_tail; i++) { char t[SCR_COLS_MAX + 1]; fit(t, p->tail[i], cols, false); add(ls, L_TAIL, t, 0); }
    }
    // (trailing blanks go: the footer has its own)
    while (ls->n && ls->l[ls->n - 1].kind == L_BLANK) ls->n--;
    add(ls, L_BLANK, "", 0);
    add(ls, L_FOOTER, "", 0);
    (void)nb;
    return ls->n - (ls->list_at >= 0 ? 1 : 0);
}

static void op_rect(ScrLayout *o, int x, int y, int w, int h, uint32_t c) {
    if (o->nops >= SCR_OPS_MAX || w <= 0 || h <= 0) return;
    ScrOp *q = &o->ops[o->nops++];
    memset(q, 0, sizeof *q);
    q->kind = SCR_OP_RECT, q->x = x, q->y = y, q->w = w, q->h = h, q->color = c;
}
static void op_text(ScrLayout *o, int x, int y, const char *t, int ncols, uint32_t fg, uint32_t bg) {
    if (o->nops >= SCR_OPS_MAX) return;
    if (ncols > SCR_COLS_MAX) ncols = SCR_COLS_MAX;
    ScrOp *q = &o->ops[o->nops++];
    memset(q, 0, sizeof *q);
    q->kind = SCR_OP_TEXT, q->x = x, q->y = y, q->w = ncols, q->h = 9 * o->s2 / 2, q->color = fg, q->bg = bg, q->s2 = o->s2;
    snprintf(q->text, sizeof q->text, "%s", t);
}
static void op_image(ScrLayout *o, int x, int y, int sq, int slot1) {
    if (o->nops >= SCR_OPS_MAX || sq <= 0 || slot1 <= 0) return;
    ScrOp *q = &o->ops[o->nops++];
    memset(q, 0, sizeof *q);
    q->kind = SCR_OP_IMAGE, q->x = x, q->y = y, q->w = q->h = sq, q->image = slot1;
}
static void log_row(ScrLayout *o, const char *mark, const char *t) {
    if (o->nlog >= (int)(sizeof o->log / sizeof o->log[0])) return;
    snprintf(o->log[o->nlog++], sizeof o->log[0], "%s%s", mark, t);
}

// One list row's text: gutter mark, icon, label, value right-aligned
static void item_row(const ScrPage *p, int i, int cols, bool icons, bool cur, char *out, char *icon_out) {
    const ScrItem *it = &p->items[i];
    char mark = it->flags & GFXHOST_SCREEN_IF_REBUILD ? '#' : it->flags & GFXHOST_SCREEN_IF_RESTART ? '*' : ' ';
    char val[SCR_COLS_MAX + 1] = "";
    if (it->kind == GFXHOST_SCREEN_ITEM_OPTION) snprintf(val, sizeof val, cur ? "< %s >" : "  %s  ", it->value ? it->value : "");
    else if (it->value && *it->value) snprintf(val, sizeof val, "%s", it->value);
    int vl = (int)strlen(val);
    if (vl > cols / 2) val[cols / 2] = 0, vl = cols / 2;
    int lead = 1 + (icons ? 3 : 0);
    int room = cols - lead - (vl ? vl + 1 : 0);
    char lab[SCR_COLS_MAX + 1];
    fit(lab, it->label, room, false);
    memset(out, ' ', (size_t)cols);
    out[cols] = 0;
    out[0] = mark;
    if (icons) memcpy(out + 1, it->image_slot ? "[]" : icon_txt[it->icon], 2);   // ("[]": the row's image, drawn by an IMAGE op)
    memcpy(out + lead, lab, strlen(lab));
    if (vl) memcpy(out + cols - vl, val, (size_t)vl);
    if (icon_out) memcpy(icon_out, icon_txt[it->icon], 3);
}

// row pitch: PANEL rows get air around the glyphs (the highlight bar is the whole pitch); FULL keeps the dense 9 units
static int row_h(int roomy, int t) { return roomy ? 6 * t : 9 * t / 2; }
void scr_layout(const ScrPage *p, ScrNav *n, const ScrBgGeom *bg, uint32_t scrim_permille, int W, int H, ScrLayout *o) {
    memset(o, 0, sizeof *o);
    o->win_w = W, o->win_h = H;
    if (W <= 0 || H <= 0) return;
    o->have_bg = bg && bg->w && bg->h;
    if (o->have_bg) scr_bg_place(bg, W, H, &o->bg);
    Lines ls;
    // ---- PANEL: the largest text scale whose box fits the safe rect (whole steps first), else FULL
    int layout = (int)p->layout;
    GfxhostScreenRect box = {0};
    int s2 = 0, cols = 0, rows = 0, roomy = 0;
    if (layout == GFXHOST_SCREEN_PANEL) {
        roomy = 1;
        GfxhostScreenRect sr = o->have_bg ? o->bg.safe_win : (GfxhostScreenRect){W / 10, H / 5, W * 8 / 10, H * 6 / 10};
        // the scale from the window alone (every PANEL page of one window has the same text size): the largest whole
        // scale of 2 or more with SCR_PANEL_COLS columns, else 2 with 40; then the page must fit its rows, else FULL
        int best = 0;
        for (int pass = 0; pass < 2 && !best; pass++)
            for (int t = 16; t >= 4 && !best; t -= 2) {
                // (the scale is chosen on the 8 x 9 grid of the text size the pages were written for; the columns
                // then come from the body face's real cell, narrower: more room, never less)
                int cw = 4 * t, rh = row_h(1, t);
                int c = sr.w / cw - 2, r = (sr.h - rh / 2) / rh;
                if (c > SCR_COLS_MAX) c = SCR_COLS_MAX;
                if (c < (pass ? 40 : SCR_PANEL_COLS) || (pass && t != 4)) continue;
                best = t, rows = r, cols = sr.w / gfxhost__ui_cw(UI_FACE_BODY, t) - 2;
                if (cols > SCR_COLS_MAX) cols = SCR_COLS_MAX;
            }
        if (best) {
            // the roomy pitch first; a page that needs more rows than fit keeps the scale at the dense pitch, else FULL
            int fixed = build_lines(p, cols, &ls);
            int need = fixed + (ls.list_at >= 0 ? (int)p->n_items : 0);
            if (need > rows) {
                roomy = 0;
                rows = (sr.h - row_h(0, best) / 2) / row_h(0, best);
                if (need > rows) best = 0;
            }
        }
        if (best) {
            s2 = best;
            int cw = gfxhost__ui_cw(UI_FACE_BODY, s2), rh = row_h(roomy, s2);
            int bw = (cols + 2) * cw, bh = rows * rh + rh / 2;
            box = (GfxhostScreenRect){sr.x + (sr.w - bw) / 2, sr.y + (sr.h - bh) / 2, bw, bh};
        } else layout = GFXHOST_SCREEN_FULL, roomy = 0;
    }
    if (layout == GFXHOST_SCREEN_FULL) {
        // the largest text scale (2x or more) whose 60-column box fits the window; else the columns shrink (down to 40)
        // so a 4:3 or 480p window keeps 2x text; only then 1x
        cols = SCR_COLS_MAX, rows = SCR_FULL_ROWS;
        s2 = 0;
        for (int t = 16; t >= 4 && !s2; t -= 2) {
            int bw = (cols + 2) * 4 * t, bh = rows * 9 * t / 2 + 9 * t / 4;
            if (bw <= W * 96 / 100 && bh <= H * 96 / 100) s2 = t;
        }
        for (int t = 16; t >= 4 && !s2; t -= 2) {
            int c = W * 96 / 100 / (4 * t) - 2;
            int bh = rows * 9 * t / 2 + 9 * t / 4;
            if (c >= 40 && bh <= H) s2 = t, cols = c;   // (the 26 rows may touch the window edge: 854x480 keeps 2x)
        }
        if (!s2) {
            s2 = 2;
            int c1 = W / 8 - 2;
            cols = c1 < SCR_COLS_MAX ? (c1 < 20 ? 20 : c1) : SCR_COLS_MAX;
        }
        int cw = gfxhost__ui_cw(UI_FACE_BODY, s2), rh = 9 * s2 / 2;
        int bw = (cols + 2) * cw, bh = rows * rh + rh / 2;
        box = (GfxhostScreenRect){(W - bw) / 2, (H - bh) / 2, bw, bh};
        if (box.x < 0) box.x = 0;
        if (box.y < 0) box.y = 0;
        o->scrim = true;
        uint32_t sp = scrim_permille ? (scrim_permille > 1000 ? 1000 : scrim_permille) : 700;
        o->scrim_abgr = (uint32_t)(sp * 255 / 1000) << 24;
    }
    o->layout = layout, o->s2 = s2, o->cols = cols, o->rows = rows, o->box = box;
    int cw = gfxhost__ui_cw(UI_FACE_BODY, s2), rh = row_h(roomy, s2), tp = (rh - 9 * s2 / 2) / 2;   // (tp: the text sits centred in its row)
    int fixed = build_lines(p, cols, &ls);
    int list_rows = ls.list_at >= 0 ? rows - fixed : 0;
    if (ls.list_at >= 0 && list_rows < 1) list_rows = 1;
    if (list_rows > (int)p->n_items) list_rows = (int)p->n_items;
    o->list_rows = list_rows;
    // scroll: the cursor stays visible, one row of context where it can
    if (n) {
        int maxs = (int)p->n_items - list_rows;
        if (maxs < 0) maxs = 0;
        if (n->cursor >= 0) {
            if (n->cursor < n->scroll + 1) n->scroll = n->cursor - 1;
            if (n->cursor > n->scroll + list_rows - 2) n->scroll = n->cursor - list_rows + 2;
        }
        if (n->scroll > maxs) n->scroll = maxs;
        if (n->scroll < 0) n->scroll = 0;
    }
    int scroll = n ? n->scroll : 0, cursor = n ? n->cursor : -1;
    // ---- ops: scrim, box, rows
    if (o->scrim) op_rect(o, 0, 0, W, H, o->scrim_abgr);
    op_rect(o, box.x, box.y, box.w, box.h, layout == GFXHOST_SCREEN_FULL ? C_FULL_BG : C_PANEL_BG);
    int x = box.x + cw, y = box.y + rh / 4;
    bool icons = page_has_icons(p);
    char foot[SCR_COLS_MAX + 1];
    for (int li = 0; li < ls.n; li++) {
        Line *l = &ls.l[li];
        switch (l->kind) {
        case L_TITLE: op_text(o, x, y + tp, l->text, cols, (p->flags & GFXHOST_SCREEN_V_ERROR) ? C_ERROR : C_TITLE, 0); log_row(o, " ", l->text); break;
        case L_PATH: op_text(o, x, y + tp, l->text, cols, C_PATH, 0); log_row(o, " ", l->text); break;
        case L_BODY: op_text(o, x, y + tp, l->text, cols, C_TEXT, 0); log_row(o, " ", l->text); break;
        case L_BLANK: log_row(o, " ", ""); break;
        case L_PHASE: op_text(o, x, y + tp, l->text, cols, C_TEXT, 0); log_row(o, " ", l->text); break;
        case L_INFO: op_text(o, x, y + tp, l->text, cols, C_DIM, 0); log_row(o, " ", l->text); break;
        case L_TAIL: op_text(o, x, y + tp, l->text, cols, C_FAINT, 0); log_row(o, " ", l->text); break;
        case L_BAR: {
            int bw = cols * cw, bh = rh * 6 / 10, by = y + (rh - bh) / 2;
            int e = s2 / 2 > 0 ? s2 / 2 : 1;
            op_rect(o, x - e, by - e, bw + 2 * e, bh + 2 * e, C_BAR_EDGE);
            op_rect(o, x, by, bw, bh, C_BAR_BG);
            op_rect(o, x, by, (int)((int64_t)bw * l->arg / 1000), bh, C_BAR_FG);
            char t[SCR_COLS_MAX + 1];
            int k = cols * l->arg / 1000;
            memset(t, '=', (size_t)k), memset(t + k, '.', (size_t)(cols - k)), t[cols] = 0;
            log_row(o, " ", t);
            break;
        }
        case L_LIST:
            for (int r = 0; r < list_rows; r++) {
                int i = scroll + r;
                if (i >= (int)p->n_items) break;
                const ScrItem *it = &p->items[i];
                bool cur = i == cursor;
                char row[SCR_COLS_MAX + 1];
                item_row(p, i, cols, icons, cur, row, NULL);
                // the "more" marks at the right edge of the first / last visible rows
                if (r == 0 && scroll > 0) row[cols - 1] = '^';
                if (r == list_rows - 1 && i < (int)p->n_items - 1) row[cols - 1] = 'v';
                bool sel = scr_selectable(p, i);
                uint32_t fg = !sel ? (it->kind == GFXHOST_SCREEN_ITEM_TEXT ? C_DIM : C_FAINT) : C_TEXT;
                bool img = icons && it->image_slot;
                char drawn[SCR_COLS_MAX + 1];   // (the row as drawn: an image row's icon cells stay empty for the IMAGE op)
                memcpy(drawn, row, sizeof drawn);
                if (img) drawn[1] = drawn[2] = ' ';
                if (cur) {
                    op_rect(o, x - cw / 2, y, (cols + 1) * cw, rh, C_HI_BG);
                    op_text(o, x, y + tp, drawn, cols, C_HI_FG, 0);
                } else {
                    op_text(o, x, y + tp, drawn, cols, fg, 0);
                    if (icons && it->icon && !img) {
                        char ic[3] = {row[1], row[2], 0};
                        op_text(o, x + cw, y + tp, ic, 2, icon_col[it->icon], 0);
                    }
                }
                if (img) {   // (a square of the row's height, at most the icon cells and half the space after them, centred there)
                    int room = 2 * cw + cw / 2, sq = rh < room ? rh : room;
                    op_image(o, x + cw + (room - sq) / 2, y + (rh - sq) / 2, sq, it->image_slot);
                }
                if (sel && o->nhits < (int)(sizeof o->hits / sizeof o->hits[0]))
                    o->hits[o->nhits++] = (ScrHit){i, x - cw / 2, y, (cols + 1) * cw, rh};
                log_row(o, cur ? "*" : " ", row);
                if (r < list_rows - 1) y += rh;
            }
            break;
        case L_HELP: {
            const char *h = scr_selectable(p, cursor) && p->items[cursor].help ? p->items[cursor].help : "";
            char t[SCR_COLS_MAX + 1];
            fit(t, h, cols, false);
            op_text(o, x, y + tp, t, cols, C_HELP, 0);
            log_row(o, " ", t);
            break;
        }
        case L_FOOTER: {
            char t[200];
            if (p->footer_set) snprintf(t, sizeof t, "%s", p->footer ? p->footer : "");
            else scr_default_footer(p, n ? n->flags : 0, t, sizeof t);
            fit(foot, t, cols, false);
            // (the footer sits on the box's last row)
            y = box.y + rh / 4 + (rows - 1) * rh;
            op_text(o, x, y + tp, foot, cols, C_DIM, 0);
            log_row(o, " ", foot);
            break;
        }
        }
        y += rh;
    }
}
