// The in-game menu's layout (menu v2 P0/P1, CONTRACTS §1.17 r67; menu redesign stage 1: the full-screen layout): the
// size rule and the rectangles of the header, the tab strip, the rows, the description panel and the footer, in cells
// of a logical canvas drawn at a whole multiple k. Pure CPU (no Vulkan): vulkan/hud.c draws from these rectangles,
// menu.c scrolls by gfxhost__menu_vis_rows, the tests read them. Pixel theme text is measured in the pixel faces at 1x
// (one cell is one font pixel, text stays crisp); AAA theme text in Barlow at the drawn size, rounded up to cells.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "menu.h"
#include "ui_font.h"

_Atomic int gfxhost__menu_win_w, gfxhost__menu_win_h;

static bool fits(int w, int h, int k) { return k >= 1 && w / k >= MENU_CANVAS_MIN_W && h / k >= MENU_CANVAS_MIN_H; }

MenuScale gfxhost__menu_scale(int w, int h, int pref) {
    if (w <= 0 || h <= 0) w = 1280, h = 720;   // (nothing drawn yet)
    int k = h / 360;
    if (k < 1) k = 1;
    while (k > 1 && !fits(w, h, k)) k--;
    if (pref == MENU_SIZE_LARGE || pref == MENU_SIZE_XLARGE || (pref == MENU_SIZE_AUTO && h <= 480)) {   // (q4: 480-line handhelds get Large under Default)
        if (fits(w, h, k + 1)) k++;
        if (pref == MENU_SIZE_XLARGE && fits(w, h, k + 1)) k++;
    } else if (pref == MENU_SIZE_SMALL && k > 1) k--;
    return (MenuScale){k, w / k, h / k};
}

// ---- faces and widths
int gfxhost__menu_s2(int face, int k) {
    if (k < 1) k = 1;
    return face == UI_FACE_BARLOW_MED || face == UI_FACE_TITLE ? (26 * k + 4) / 9 : 2;   // (Barlow: a 13-cell row at k)
}
int gfxhost__menu_face(int theme, int small, int k) {
    if (theme == MENU_THEME_AAA) return MENU_FACE(UI_FACE_BARLOW_MED, k) | (small ? 1 << 16 : 0);
    return small ? UI_FACE_OVL_M5X7 : UI_FACE_OVL_PO16;
}
int gfxhost__menu_face_s2(int mface) {
    int face = mface & 0xFF, k = (mface >> 8) & 0xFF, s2;
    if (gfxhost__ui_pixel(face)) return 2;
    s2 = gfxhost__menu_s2(face, k);
    if ((mface >> 16) & 1) s2 = s2 * 11 / 13 < 2 ? 2 : s2 * 11 / 13;   // (the small text: m5x7's 11-cell row against 13)
    return s2;
}
int gfxhost__menu_tw(int mface, const char *s) {
    int face = mface & 0xFF, k = (mface >> 8) & 0xFF;
    if (k < 1) k = 1;
    if (gfxhost__ui_pixel(face)) return gfxhost__ui_text_w(face, 2, s);
    return (gfxhost__ui_text_w(face, gfxhost__menu_face_s2(mface), s) + k - 1) / k;
}

#define HEAD_TITLE 20  // the title line (game name, "Settings")
#define TAB_H 18       // the tab strip; a 2-cell rule under it
#define FOOT_H 16
#define SMALL_ROW 11   // m5x7's row at 1x
#define CHIP_W 16
#define MORE_W 6
#define TAB_PAD 16     // a tab's text plus 8 cells each side

static void base_layout(int win_w, int win_h, int pref, MenuLayout *L) {
    memset(L, 0, sizeof *L);
    L->s = gfxhost__menu_scale(win_w, win_h, pref);
    if (win_w <= 0 || win_h <= 0) win_w = 1280, win_h = 720;
    int k = L->s.k, cw = L->s.cw, ch = L->s.ch;
    L->ox = (win_w - cw * k) / 2, L->oy = (win_h - ch * k) / 2;
    int wide = ch * 16 / 9 < cw ? ch * 16 / 9 : cw;   // (ultrawide: the content capped at 16:9, centred)
    int m = wide * 5 / 100, x0 = (cw - wide) / 2 + m, iw = wide - 2 * m;
    L->panel = (MenuRect){(cw - wide) / 2, 0, wide, ch};
    L->strip = ch <= 240 || cw * 3 < ch * 4 || pref == MENU_SIZE_LARGE || pref == MENU_SIZE_XLARGE;
    int title = ch > 240 ? HEAD_TITLE : 0;   // (a small canvas: the tab strip is the header)
    L->head = (MenuRect){x0, 4, iw, title + TAB_H + 2};
    L->tabs = (MenuRect){x0, 4 + title, iw, TAB_H};
    L->footer = (MenuRect){x0, ch - FOOT_H - 2, iw, FOOT_H};
    int ly = L->head.y + L->head.h + 6, lb = L->footer.y - 4;
    if (L->strip) {   // the panel as a strip under the list: the title and two lines of help
        L->help_lines = 2;
        int hh = 14 + 2 * SMALL_ROW + 4;
        L->help = (MenuRect){x0, lb - hh, iw, hh};
        L->list = (MenuRect){x0, ly, iw - 5, L->help.y - 4 - ly};   // (5: the scrollbar and its gap)
    } else {          // the panel at the right (design 2: list 96..1196, panel 1244..1824 of 1920)
        int lw = iw * 1100 / 1728, gap = iw * 48 / 1728;
        L->list = (MenuRect){x0, ly, lw - 5, lb - ly};
        L->help = (MenuRect){x0 + lw + gap, ly, iw - lw - gap, lb - ly};
        L->help_lines = (L->help.h - 16 - 8) / SMALL_ROW;
        if (L->help_lines > 12) L->help_lines = 12;
    }
    L->vis = L->list.h / MENU_ROW_H;
    if (L->vis < 1) L->vis = 1;
    L->label_x = 12;   // (the marks sit at 2..9)
    L->value_x = L->list.w * 52 / 100;
    L->value_w = L->list.w - L->value_x - 4;
    int pw2 = iw - 40 < 360 ? iw - 40 : 360;
    L->prompt = (MenuRect){x0 + (iw - pw2) / 2, (ch - 64) / 2, pw2, 64};
}

int gfxhost__menu_vis_rows(int win_w, int win_h, int pref) {
    MenuLayout L;
    base_layout(win_w, win_h, pref, &L);
    return L.vis;
}

void gfxhost__menu_layout(const MenuView *v, int win_w, int win_h, int pref, MenuLayout *L) {
    base_layout(win_w, win_h, pref, L);
    const MenuRect *t = &L->tabs;
    int face = gfxhost__menu_face(v ? v->theme : MENU_THEME_PIXEL, 0, L->s.k);
    L->lchip = (MenuRect){t->x, t->y + 2, CHIP_W, t->h - 4};
    L->rchip = (MenuRect){t->x + t->w - CHIP_W, t->y + 2, CHIP_W, t->h - 4};
    if (!v || v->ntabs <= 0) { L->tab_first = 0, L->tab_last = -1; return; }
    int x0 = t->x + CHIP_W + 4, x1 = t->x + t->w - CHIP_W - 4;   // the tabs' room
    int act = v->tab < 0 ? 0 : v->tab >= v->ntabs ? v->ntabs - 1 : v->tab;
    // the first tab shown: 0, moved right until the active tab fits (with the "more" marks it needs)
    int first = 0, last = -1;
    for (;; first++) {
        int x = x0 + (first > 0 ? MORE_W : 0), i = first;
        for (; i < v->ntabs; i++) {
            int w = gfxhost__menu_tw(face, v->tabs[i]) + TAB_PAD;
            int room = x1 - (i + 1 < v->ntabs ? MORE_W : 0);
            if (x + w > room && i > first) break;
            x += w;
        }
        last = i - 1;
        if (act <= last || first >= act) break;
    }
    if (last < first) last = first;
    L->tab_first = first, L->tab_last = last;
    L->more_left = first > 0, L->more_right = last + 1 < v->ntabs;
    int x = x0 + (first > 0 ? MORE_W : 0);
    for (int i = first; i <= last; i++) {
        int w = gfxhost__menu_tw(face, v->tabs[i]) + TAB_PAD;
        if (x + w > x1) w = x1 - x;   // (one tab wider than the room: cut)
        L->tab[i] = (MenuRect){x, t->y, w, t->h};
        x += w;
    }
}

void gfxhost__menu_fit(int face, const char *s, int max_w, char *out, size_t n) {
    if (!n) return;
    snprintf(out, n, "%s", s ? s : "");
    if (gfxhost__menu_tw(face, out) <= max_w) return;
    for (int cps = gfxhost__utf8_len(out); cps > 0;) {   // (drop whole codepoints from the end, never a part of one)
        out[gfxhost__utf8_prefix(out, --cps)] = 0;
        char t[256];
        snprintf(t, sizeof t, "%s..", out);
        if (gfxhost__menu_tw(face, t) <= max_w) { snprintf(out, n, "%s", t); return; }
    }
    out[0] = 0;
}

int gfxhost__menu_wrap(int face, const char *s, int max_w, char (*out)[128], int nl) {
    int n = 0;
    if (!s) return 0;
    while (*s && n < nl) {
        while (*s == ' ') s++;
        if (!*s) break;
        char line[128] = "";
        size_t len = 0, cut = 0;   // cut: the length up to the last space that fit
        const char *p = s, *after_cut = s;
        while (*p) {   // (a codepoint at a time: a line never ends inside one)
            size_t cl = (size_t)gfxhost__utf8_prefix(p, 1);
            if (len + cl + 1 > sizeof line) break;
            memcpy(line + len, p, cl), line[len + cl] = 0;
            if (gfxhost__menu_tw(face, line) > max_w) { line[len] = 0; break; }
            len += cl, p += cl;
            if (*p == ' ' || !*p) cut = len, after_cut = p;
        }
        if (*p && cut) line[cut] = 0, p = after_cut;   // (break at the last word that fit)
        if (n == nl - 1 && *p) {   // (the last line: mark what is cut off)
            char t[128];
            gfxhost__menu_fit(face, line, max_w - gfxhost__menu_tw(face, ".."), t, sizeof t);
            snprintf(line, sizeof line, "%s..", t);
        }
        snprintf(out[n++], 128, "%s", line);
        if (p == s) break;   // (nothing fit: stop)
        s = p;
    }
    return n;
}

// ---- the value overflow ladder (UI i18n M1 step 8, plan 4): see menu.h
int gfxhost__menu_marquee(int over, uint32_t ms) {
    if (over <= 0) return 0;
    uint32_t run = (uint32_t)over * MENU_MARQUEE_CELL_MS, cycle = 2u * MENU_MARQUEE_PAUSE_MS + run, t = ms % cycle;
    if (t < MENU_MARQUEE_PAUSE_MS) return 0;   // (still at the start)
    t -= MENU_MARQUEE_PAUSE_MS;
    return t >= run ? over : (int)(t / MENU_MARQUEE_CELL_MS);   // (then 1 cell a step; still at the end)
}

static int grow_for(const MenuLayout *L, int spare, int need, int *x, int *w) {   // the column grown to hold need cells of text
    int room = L->value_w - MENU_VALUE_ARROWS, more = need - room;
    if (more <= 0) return *x = L->value_x, *w = L->value_w, 1;
    int g = more < spare ? more : spare;
    if (g < 0) g = 0;
    *x = L->value_x - g, *w = L->value_w + g;
    return g == more;
}

void gfxhost__menu_value_fit(int face, const MenuLayout *L, int label_w, int mark_room, const char *value, const char *value_short, bool selected, uint32_t ms, MenuValueFit *o) {
    memset(o, 0, sizeof *o);
    if (!value) value = "";
    int spare = L->value_x - (L->label_x + label_w) - MENU_VALUE_GAP - mark_room;   // (what the label column can give)
    if (spare < 0) spare = 0;
    int need = gfxhost__menu_tw(face, value);
    snprintf(o->text, sizeof o->text, "%s", value);
    bool fits = grow_for(L, spare, need, &o->x, &o->w);
    o->tx = o->x + MENU_VALUE_ARROWS / 2, o->tw = o->w - MENU_VALUE_ARROWS;
    if (fits) { o->mode = o->x == L->value_x ? MENU_FIT_FULL : MENU_FIT_GROWN; return; }
    if (selected) {   // 2. the whole text scrolls through the grown room
        o->mode = MENU_FIT_MARQUEE, o->scroll = gfxhost__menu_marquee(need - o->tw, ms);
        return;
    }
    if (value_short && *value_short) {   // 3. the short form, in a column grown for it (it may need less)
        int sx, sw, sn = gfxhost__menu_tw(face, value_short);
        if (grow_for(L, spare, sn, &sx, &sw)) {
            o->mode = MENU_FIT_SHORT, o->x = sx, o->w = sw, o->tx = sx + MENU_VALUE_ARROWS / 2, o->tw = sw - MENU_VALUE_ARROWS;
            snprintf(o->text, sizeof o->text, "%s", value_short);
            return;
        }
    }
    o->mode = MENU_FIT_CUT;   // the last resort: the full text cut with ".." in the grown room
    gfxhost__menu_fit(face, value, o->tw, o->text, sizeof o->text);
}
