// The quick picker (include/gfxhost_picker.h, CONTRACTS §1.44): the port's items, the favourites and recent lists, the
// sorts and filters, the ring and list navigation, and the view vulkan/picker_draw.c draws. No Vulkan and no window;
// menu.c hands the pad here (gfxhost__picker_pad). tests/core/t_core_picker.c drives it with made-up pads and times.
//
// Pad (positions, as the menu: EAST is the Switch's A). The hotkey held: the ring; a stick (the one pushed further)
// points at a slot, the d-pad's left / right step round; releasing the hotkey picks the pointed slot (none pointed:
// closes; released within 250 ms with none pointed: the list instead). In the ring A picks, B closes, Y (WEST) the list.
// The list: d-pad / left stick up and down (held: 400 ms, then every 110 ms), left / right a page, A picks, X (NORTH)
// adds or removes a favourite, L / R the sort (Game, Favourites, Recent, Name, Cost), ZL / ZR the first-letter filter,
// Y the ring, B clears the search, then the letter, then closes. Typed text (gfxhost_picker_search) searches labels.
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "host.h"
#include "gfxhost_menu.h"
#include "gfxhost_picker.h"
#include "picker.h"

#define OK_ 0u
#define E_INVALID_ 0x100u
#define E_BUSY_ 0x10Bu
#define E_NOT_FOUND_ 0x108u

#define MS_ 1000000ull
#define TAP_NS (250 * MS_)
#define REPEAT_FIRST_NS (400 * MS_)
#define REPEAT_NS (110 * MS_)
#define NOTE_NS (2000 * MS_)
#define STICK_NAV 16000
#define STICK_POINT 16384             // a stick pushed past half way points at a slot
#define LIST_VIS 11                   // list rows shown
#define SEARCH_MAX 24

_Atomic int gfxhost__picker_visible;

enum { SORT_GAME, SORT_FAV, SORT_RECENT, SORT_NAME, SORT_COST, SORT_N };
static const char *const sort_name[SORT_N] = {"Game", "Favourites", "Recent", "Name", "Cost"};

static pthread_mutex_t pmu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool reg;
    GfxhostPickerSpec spec;            // (title / lists pointers not used after register: copied below)
    char title[32];
    int32_t favs[GFXHOST_PICKER_MAX_SLOTS];
    uint32_t nfav;
    int32_t recent[GFXHOST_PICKER_MAX_RECENT];
    uint32_t nrecent;
    uint32_t slots;
} R;
static struct {
    int up;                            // 0 closed, else 1 + face
    int pending;                       // gfxhost_picker_open: 1 + face, opened at the next pad feed
    bool hold;                         // opened by the hotkey, still held (the ring picks at its release)
    uint64_t t_open;
    bool mask_after;                   // closed, the game gets nothing until every button is up
    uint32_t prev;                     // buttons at the last feed
    bool hot_prev;                     // the chord was complete at the last feed
    GfxhostPickerItem it[GFXHOST_PICKER_MAX_ITEMS];
    int n;
    int ring[GFXHOST_PICKER_MAX_SLOTS], nring;   // item indexes
    int point;                         // ring slot pointed, -1 none
    int vis[GFXHOST_PICKER_MAX_ITEMS], nvis;     // list: item indexes in the shown order
    int cur, top;
    int sort, letter;                  // letter: 0 all, else 'A'..'Z'
    char search[SEARCH_MAX + 1];
    char note[64];
    uint64_t note_until;
    uint32_t run_dir;                  // a held direction's repeat
    uint64_t run_next;
    bool have_cost;
    bool pick_pending;                 // typed Enter (gfxhost_picker_search): the cursor's item at the next feed
    uint64_t now;
} P;
static PickView view;                  // (under pmu)

static bool is_fav(int32_t id) {
    for (uint32_t i = 0; i < R.nfav; i++) if (R.favs[i] == id) return true;
    return false;
}
static int recent_rank(int32_t id) {
    for (uint32_t i = 0; i < R.nrecent; i++) if (R.recent[i] == id) return (int)i;
    return -1;
}
static int find_item(int32_t id) {
    for (int i = 0; i < P.n; i++) if (P.it[i].id == id) return i;
    return -1;
}
static void put_label(char *dst, const char *src, size_t n) {   // printable ASCII, others '?'
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = c >= 32 && c < 127 ? (char)c : '?';
    }
    dst[i] = 0;
}
static void note(const char *s) {
    snprintf(P.note, sizeof P.note, "%s", s);
    P.note_until = P.now + NOTE_NS;
}

// ---- the ring: favourites in their order, then recent, then the game order, `slots` at most, items present only
static int cmp_game_idx(const void *a, const void *b) {
    const GfxhostPickerItem *x = &P.it[*(const int *)a], *y = &P.it[*(const int *)b];
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    return *(const int *)a - *(const int *)b;
}
static void ring_build(void) {
    P.nring = 0;
    bool used[GFXHOST_PICKER_MAX_ITEMS] = {false};
    for (uint32_t i = 0; i < R.nfav && P.nring < (int)R.slots; i++) {
        int k = find_item(R.favs[i]);
        if (k >= 0 && !used[k]) used[k] = true, P.ring[P.nring++] = k;
    }
    for (uint32_t i = 0; i < R.nrecent && P.nring < (int)R.slots; i++) {
        int k = find_item(R.recent[i]);
        if (k >= 0 && !used[k]) used[k] = true, P.ring[P.nring++] = k;
    }
    int ord[GFXHOST_PICKER_MAX_ITEMS];
    for (int i = 0; i < P.n; i++) ord[i] = i;
    qsort(ord, (size_t)P.n, sizeof ord[0], cmp_game_idx);
    for (int i = 0; i < P.n && P.nring < (int)R.slots; i++)
        if (!used[ord[i]]) used[ord[i]] = true, P.ring[P.nring++] = ord[i];
    if (P.point >= P.nring) P.point = -1;
}
// the slot a stick direction points at (x right, y up): slot 0 at the top, clockwise
static int ring_slot(int x, int y, int n) {
    double a = atan2((double)x, (double)y);   // 0 up, + clockwise
    if (a < 0) a += 2 * M_PI;
    int k = (int)floor(a / (2 * M_PI / n) + 0.5);
    return k % n;
}

// ---- the list
static int sort_key_cmp(int a, int b) {
    const GfxhostPickerItem *x = &P.it[a], *y = &P.it[b];
    switch (P.sort) {
    case SORT_FAV: {
        bool fx = is_fav(x->id), fy = is_fav(y->id);
        if (fx != fy) return fx ? -1 : 1;
        break;
    }
    case SORT_RECENT: {
        int rx = recent_rank(x->id), ry = recent_rank(y->id);
        if (rx < 0) rx = 1 << 20;
        if (ry < 0) ry = 1 << 20;
        if (rx != ry) return rx < ry ? -1 : 1;
        break;
    }
    case SORT_NAME: {
        int c = strcasecmp(x->label, y->label);
        if (c) return c;
        break;
    }
    case SORT_COST:
        if (x->cost != y->cost) return x->cost < y->cost ? -1 : 1;
        break;
    }
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    return a - b;
}
static int sort_cmp(const void *a, const void *b) { return sort_key_cmp(*(const int *)a, *(const int *)b); }
static bool has_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    if (!n) return true;
    for (const char *h = hay; *h; h++)
        if (!strncasecmp(h, needle, n)) return true;
    return false;
}
static void list_build(void) {
    int32_t keep = P.nvis > 0 && P.cur < P.nvis ? P.it[P.vis[P.cur]].id : INT32_MIN;
    P.nvis = 0;
    for (int i = 0; i < P.n; i++) {
        const char *l = P.it[i].label;
        if (P.letter && toupper((unsigned char)l[0]) != P.letter) continue;
        if (!has_ci(l, P.search)) continue;
        P.vis[P.nvis++] = i;
    }
    qsort(P.vis, (size_t)P.nvis, sizeof P.vis[0], sort_cmp);
    P.cur = 0;
    for (int i = 0; i < P.nvis; i++) if (P.it[P.vis[i]].id == keep) P.cur = i;
    if (P.cur < P.top) P.top = P.cur;
    if (P.cur >= P.top + LIST_VIS) P.top = P.cur - LIST_VIS + 1;
    if (P.top > P.nvis - LIST_VIS) P.top = P.nvis - LIST_VIS;
    if (P.top < 0) P.top = 0;
}
static void list_move(int d) {
    if (!P.nvis) return;
    P.cur += d;
    if (P.cur < 0) P.cur = d < -1 ? 0 : P.nvis - 1;          // (a single step wraps; a page stops at the end)
    if (P.cur >= P.nvis) P.cur = d > 1 ? P.nvis - 1 : 0;
    if (P.cur < P.top) P.top = P.cur;
    if (P.cur >= P.top + LIST_VIS) P.top = P.cur - LIST_VIS + 1;
}
// the next letter (dir +1 / -1) that some item starts with; 0 = all
static void letter_step(int dir) {
    bool have[27] = {false};
    for (int i = 0; i < P.n; i++) {
        int c = toupper((unsigned char)P.it[i].label[0]);
        if (c >= 'A' && c <= 'Z') have[c - 'A' + 1] = true;
    }
    have[0] = true;
    int k = P.letter ? P.letter - 'A' + 1 : 0;
    for (int s = 0; s < 27; s++) {
        k = (k + dir + 27) % 27;
        if (have[k]) break;
    }
    P.letter = k ? 'A' + k - 1 : 0;
    list_build();
}

// ---- open / close / pick
static void saved_cb(void) {
    if (R.spec.saved) R.spec.saved(R.spec.ctx, R.favs, R.nfav, R.recent, R.nrecent);
}
static void build_view(void);
static bool do_open(int face, bool hold) {
    GfxhostPickerItem *buf = P.it;
    memset(buf, 0, sizeof P.it);
    for (uint32_t i = 0; i < GFXHOST_PICKER_MAX_ITEMS; i++) buf[i].size = sizeof buf[i];
    uint32_t n = R.spec.items(R.spec.ctx, buf, GFXHOST_PICKER_MAX_ITEMS);
    if (n > GFXHOST_PICKER_MAX_ITEMS) n = GFXHOST_PICKER_MAX_ITEMS;
    if (!n) { LOG("[picker] no items: not opened\n"); return false; }
    P.n = (int)n;
    P.have_cost = false;
    for (int i = 0; i < P.n; i++) {
        P.it[i].label[GFXHOST_PICKER_LABEL - 1] = 0;
        put_label(P.it[i].label, P.it[i].label, sizeof P.it[i].label);
        if (P.it[i].cost >= 0) P.have_cost = true;
    }
    P.up = 1 + face, P.hold = hold, P.t_open = P.now, P.point = -1;
    P.search[0] = 0, P.letter = 0, P.note[0] = 0, P.run_dir = 0, P.top = 0, P.cur = 0, P.nvis = 0, P.pick_pending = false;
    if (P.sort == SORT_COST && !P.have_cost) P.sort = SORT_GAME;
    ring_build();
    list_build();
    gfxhost__picker_visible = 1;
    LOG("[picker] open %s (%d items, %d ring slots%s)\n", face == GFXHOST_PICKER_RING ? "ring" : "list", P.n, P.nring,
        hold ? ", hotkey held" : "");
    return true;
}
static void do_close(const char *why) {
    P.up = 0, P.hold = false, P.mask_after = true;
    gfxhost__picker_visible = 0;
    LOG("[picker] closed (%s)\n", why);
}
static bool do_pick(int k, uint32_t *events) {
    if (k < 0 || k >= P.n) return false;
    if (P.it[k].flags & GFXHOST_PICKER_ITEM_OFF) { note("Not available now"); return false; }
    int32_t id = P.it[k].id;
    // recent: newest first, no repeats
    uint32_t j = 0;
    int32_t nr[GFXHOST_PICKER_MAX_RECENT];
    nr[j++] = id;
    for (uint32_t i = 0; i < R.nrecent && j < GFXHOST_PICKER_MAX_RECENT; i++) if (R.recent[i] != id) nr[j++] = R.recent[i];
    memcpy(R.recent, nr, j * sizeof nr[0]), R.nrecent = j;
    do_close("picked");
    LOG("[picker] pick id %d \"%s\"\n", id, P.it[k].label);
    saved_cb();
    R.spec.select(R.spec.ctx, id);
    *events |= GFXHOST_MENU_EV_PICKED;
    return true;
}
static void fav_toggle(int k) {
    int32_t id = P.it[k].id;
    for (uint32_t i = 0; i < R.nfav; i++)
        if (R.favs[i] == id) {
            memmove(&R.favs[i], &R.favs[i + 1], (R.nfav - i - 1) * sizeof R.favs[0]);
            R.nfav--;
            note("Removed from favourites");
            goto done;
        }
    if (R.nfav >= R.slots) {
        char b[64];
        snprintf(b, sizeof b, "Favourites full (%u): remove one first", R.slots);
        note(b);
        return;
    }
    R.favs[R.nfav++] = id;
    note("Added to favourites");
done:
    ring_build();
    if (P.sort == SORT_FAV) list_build();
    saved_cb();
}

// ---- input
static uint32_t dirs_of(const GfxhostPadState *s) {
    uint32_t d = s->buttons & (GFXHOST_PAD_DPAD_UP | GFXHOST_PAD_DPAD_DOWN | GFXHOST_PAD_DPAD_LEFT | GFXHOST_PAD_DPAD_RIGHT);
    if (s->ly > STICK_NAV) d |= GFXHOST_PAD_DPAD_UP;
    if (s->ly < -STICK_NAV) d |= GFXHOST_PAD_DPAD_DOWN;
    if (s->lx < -STICK_NAV) d |= GFXHOST_PAD_DPAD_LEFT;
    if (s->lx > STICK_NAV) d |= GFXHOST_PAD_DPAD_RIGHT;
    return d;
}
// directions with their repeats: the first feed of a direction, then after 400 ms every 110 ms
static uint32_t fire_of(uint32_t d) {
    if (!d) { P.run_dir = 0; return 0; }
    if (d != P.run_dir) { P.run_dir = d, P.run_next = P.now + REPEAT_FIRST_NS; return d; }
    if (P.now >= P.run_next) { P.run_next = P.now + REPEAT_NS; return d; }
    return 0;
}
static void ring_input(const GfxhostPadState *s, uint32_t press, uint32_t fire, uint32_t *events) {
    int64_t l2 = (int64_t)s->lx * s->lx + (int64_t)s->ly * s->ly, r2 = (int64_t)s->rx * s->rx + (int64_t)s->ry * s->ry;
    int x = r2 >= l2 ? s->rx : s->lx, y = r2 >= l2 ? s->ry : s->ly;
    int64_t m2 = r2 >= l2 ? r2 : l2;
    if (P.nring && m2 > (int64_t)STICK_POINT * STICK_POINT) P.point = ring_slot(x, y, P.nring);
    if (P.nring && (fire & (GFXHOST_PAD_DPAD_RIGHT | GFXHOST_PAD_DPAD_DOWN)))
        P.point = P.point < 0 ? 0 : (P.point + 1) % P.nring;
    if (P.nring && (fire & (GFXHOST_PAD_DPAD_LEFT | GFXHOST_PAD_DPAD_UP)))
        P.point = P.point < 0 ? P.nring - 1 : (P.point + P.nring - 1) % P.nring;
    if (P.hold && R.spec.hotkey && (s->buttons & R.spec.hotkey) != R.spec.hotkey) {   // the hotkey let go
        P.hold = false;
        if (P.point >= 0) { do_pick(P.ring[P.point], events); return; }
        if (P.now - P.t_open < TAP_NS) {
            P.up = 1 + GFXHOST_PICKER_LIST;
            P.mask_after = false;
            LOG("[picker] tap: the list\n");
            return;
        }
        do_close("hotkey let go, nothing pointed");
        return;
    }
    if (press & GFXHOST_PAD_EAST) { if (P.point >= 0) do_pick(P.ring[P.point], events); return; }
    if (press & GFXHOST_PAD_SOUTH) { do_close("B"); return; }
    if (press & GFXHOST_PAD_WEST) { P.up = 1 + GFXHOST_PICKER_LIST, P.hold = false; return; }
}
static void list_input(uint32_t press, uint32_t fire, uint32_t *events) {
    if (fire & GFXHOST_PAD_DPAD_UP) list_move(-1);
    if (fire & GFXHOST_PAD_DPAD_DOWN) list_move(1);
    if (fire & GFXHOST_PAD_DPAD_LEFT) list_move(-LIST_VIS);
    if (fire & GFXHOST_PAD_DPAD_RIGHT) list_move(LIST_VIS);
    if (press & (GFXHOST_PAD_LSHOULDER | GFXHOST_PAD_RSHOULDER)) {
        int d = press & GFXHOST_PAD_RSHOULDER ? 1 : -1;
        do P.sort = (P.sort + d + SORT_N) % SORT_N; while (P.sort == SORT_COST && !P.have_cost);
        list_build();
    }
    if (press & GFXHOST_PAD_RTRIGGER) letter_step(1);
    if (press & GFXHOST_PAD_LTRIGGER) letter_step(-1);
    if ((press & GFXHOST_PAD_NORTH) && P.nvis) fav_toggle(P.vis[P.cur]);
    if (press & GFXHOST_PAD_WEST) { P.up = 1 + GFXHOST_PICKER_RING, P.point = -1; return; }
    if ((press & GFXHOST_PAD_EAST) && P.nvis) { do_pick(P.vis[P.cur], events); return; }
    if (press & GFXHOST_PAD_SOUTH) {
        if (P.search[0]) P.search[0] = 0, list_build();
        else if (P.letter) P.letter = 0, list_build();
        else do_close("B");
    }
}

// ---- the view (a text grid, as the on-screen keyboard's)
static void vput(int r, int c, const char *s, int maxw) {
    if (r < 0 || r >= PICK_ROWS || c >= PICK_COLS) return;
    if (c < 0) { int k = -c; if ((int)strlen(s) <= k) return; s += k, maxw -= k, c = 0; }
    for (int i = 0; s[i] && i < maxw && c + i < PICK_COLS; i++) view.rows[r][c + i] = s[i];
}
static void vcentre(int r, int cx, const char *s, int maxw) {
    int w = (int)strlen(s);
    if (w > maxw) w = maxw;
    vput(r, cx - w / 2, s, w);
}
static void build_view(void) {
    memset(&view, 0, sizeof view);
    view.ncols = PICK_COLS, view.nrows = PICK_ROWS, view.title_row = 0, view.hl_w = 0;
    view.face = P.up ? P.up - 1 : 0;
    for (int r = 0; r < PICK_ROWS; r++) memset(view.rows[r], ' ', PICK_COLS), view.rows[r][PICK_COLS] = 0;
    bool note_on = P.note[0] && P.now < P.note_until;
    if (view.face == GFXHOST_PICKER_RING) {
        vcentre(0, PICK_COLS / 2, R.title, 30);
        int cy = 8, cx = PICK_COLS / 2;
        for (int k = 0; k < P.nring; k++) {
            double a = 2 * M_PI * k / P.nring;
            int r = cy - (int)lround(6.0 * cos(a)), c = cx + (int)lround(21.0 * sin(a));
            const GfxhostPickerItem *it = &P.it[P.ring[k]];
            char b[20];
            snprintf(b, sizeof b, "%s%.14s", it->flags & GFXHOST_PICKER_ITEM_OFF ? "-" : is_fav(it->id) ? "*" : "", it->label);
            int w = (int)strlen(b);
            vcentre(r, c, b, 16);
            if (k == P.point) view.hl_row = r, view.hl_col = c - w / 2, view.hl_w = w;
        }
        if (P.point >= 0) {
            const GfxhostPickerItem *it = &P.it[P.ring[P.point]];
            vcentre(cy, cx, it->label, 30);
            if (it->cost >= 0) { char b[16]; snprintf(b, sizeof b, "(%d)", it->cost); vcentre(cy + 1, cx, b, 10); }
        } else vcentre(cy, cx, "point a stick", 30);
        if (note_on) vcentre(PICK_ROWS - 2, cx, P.note, PICK_COLS);
        vcentre(PICK_ROWS - 1, cx, P.hold ? "let go: pick   B: back   Y: list" : "A: pick   B: back   Y: list", PICK_COLS);
        return;
    }
    char b[PICK_COLS + 1];
    snprintf(b, sizeof b, "%s", R.title);
    vput(0, 1, b, 24);
    char f[3] = {(char)(P.letter ? P.letter : '*'), 0};
    snprintf(b, sizeof b, "Sort: %s   Letter: %s", sort_name[P.sort], P.letter ? f : "all");
    vput(0, PICK_COLS - 1 - (int)strlen(b), b, PICK_COLS);
    if (P.search[0]) snprintf(b, sizeof b, "Search: %s_", P.search);
    else snprintf(b, sizeof b, "%d of %d   (type to search)", P.nvis, P.n);
    vput(1, 1, b, PICK_COLS - 2);
    for (int i = 0; i < LIST_VIS; i++) {
        int v = P.top + i;
        if (v >= P.nvis) break;
        const GfxhostPickerItem *it = &P.it[P.vis[v]];
        int r = 3 + i;
        vput(r, 1, it->flags & GFXHOST_PICKER_ITEM_OFF ? "-" : is_fav(it->id) ? "*" : " ", 1);
        vput(r, 3, it->label, 44);
        if (it->cost >= 0) { snprintf(b, sizeof b, "%4d", it->cost); vput(r, PICK_COLS - 6, b, 5); }
        if (v == P.cur) view.hl_row = r, view.hl_col = 0, view.hl_w = PICK_COLS;
    }
    if (!P.nvis) vput(3, 3, "(nothing matches)", 40);
    if (P.top > 0) vput(2, PICK_COLS - 4, "^", 1);
    if (P.top + LIST_VIS < P.nvis) vput(3 + LIST_VIS, PICK_COLS - 4, "v", 1);
    if (note_on) vcentre(PICK_ROWS - 2, PICK_COLS / 2, P.note, PICK_COLS);
    vcentre(PICK_ROWS - 1, PICK_COLS / 2, "A pick  B back  X fav  Y ring  L/R sort  ZL/ZR letter", PICK_COLS);
}

bool gfxhost__picker_pad(const GfxhostPadState *s, bool menu_open, uint32_t *events) {
    pthread_mutex_lock(&pmu);
    P.now = s->t_ns;
    uint32_t b = s->buttons, press = b & ~P.prev;
    P.prev = b;
    bool hot = R.reg && R.spec.hotkey && (b & R.spec.hotkey) == R.spec.hotkey;
    bool hot_new = hot && !P.hot_prev && (press & R.spec.hotkey);
    P.hot_prev = hot;
    bool taken = false;
    if (!P.up) {
        if (P.mask_after) {
            if (!b) P.mask_after = false;
            else taken = true;
        }
        if (R.reg && !menu_open) {
            int face = -1;
            bool hold = false;
            if (P.pending) face = P.pending - 1;
            else if (hot_new) face = (int)R.spec.face, hold = true;
            P.pending = 0;
            if (face >= 0 && do_open(face, hold && face == GFXHOST_PICKER_RING)) press = 0, taken = true;
        } else if (menu_open) P.pending = 0;
    } else {
        if (menu_open) do_close("the menu opened");
        else {
            uint32_t fire = fire_of(dirs_of(s));
            if (P.up - 1 == GFXHOST_PICKER_RING) ring_input(s, press, fire, events);
            else if (P.pick_pending && P.nvis) do_pick(P.vis[P.cur], events);
            else list_input(press, fire, events);
            P.pick_pending = false;
        }
        taken = true;
    }
    if (P.up) build_view();
    pthread_mutex_unlock(&pmu);
    return taken;
}

bool gfxhost__picker_view(PickView *out) {
    pthread_mutex_lock(&pmu);
    bool up = P.up != 0;
    if (up) *out = view;
    pthread_mutex_unlock(&pmu);
    return up;
}

uint32_t gfxhost_picker_register(struct GfxhostInstance *inst, const GfxhostPickerSpec *spec) {
    (void)inst;
    if (!spec || spec->size < sizeof *spec || !spec->items || !spec->select || spec->face > GFXHOST_PICKER_LIST ||
        (spec->slots && (spec->slots < 4 || spec->slots > GFXHOST_PICKER_MAX_SLOTS)))
        return E_INVALID_;
    pthread_mutex_lock(&pmu);
    if (P.up) do_close("replaced");
    R.spec = *spec;
    R.spec.title = NULL, R.spec.favs = NULL, R.spec.recent = NULL;
    snprintf(R.title, sizeof R.title, "%s", spec->title ? spec->title : "Pick");
    put_label(R.title, R.title, sizeof R.title);
    R.slots = spec->slots ? spec->slots : GFXHOST_PICKER_MAX_SLOTS;
    R.nfav = 0;
    for (uint32_t i = 0; spec->favs && i < spec->nfav && R.nfav < R.slots; i++) {
        bool dup = false;
        for (uint32_t j = 0; j < R.nfav; j++) dup |= R.favs[j] == spec->favs[i];
        if (!dup) R.favs[R.nfav++] = spec->favs[i];
    }
    R.nrecent = 0;
    for (uint32_t i = 0; spec->recent && i < spec->nrecent && R.nrecent < GFXHOST_PICKER_MAX_RECENT; i++) {
        bool dup = false;
        for (uint32_t j = 0; j < R.nrecent; j++) dup |= R.recent[j] == spec->recent[i];
        if (!dup) R.recent[R.nrecent++] = spec->recent[i];
    }
    R.reg = true;
    P.pending = 0;
    LOG("[picker] registered \"%s\" (hotkey 0x%x, %s, %u slots, %u favourites, %u recent)\n", R.title, spec->hotkey,
        spec->face == GFXHOST_PICKER_RING ? "ring" : "list", R.slots, R.nfav, R.nrecent);
    pthread_mutex_unlock(&pmu);
    return OK_;
}

uint32_t gfxhost_picker_unregister(struct GfxhostInstance *inst) {
    (void)inst;
    pthread_mutex_lock(&pmu);
    uint32_t r = R.reg ? OK_ : E_NOT_FOUND_;
    if (P.up) do_close("unregistered");
    R.reg = false, P.pending = 0;
    pthread_mutex_unlock(&pmu);
    return r;
}

uint32_t gfxhost_picker_open(struct GfxhostInstance *inst, uint32_t face) {
    (void)inst;
    if (face > GFXHOST_PICKER_LIST) return E_INVALID_;
    pthread_mutex_lock(&pmu);
    uint32_t r = !R.reg ? E_NOT_FOUND_ : P.up || P.pending ? E_BUSY_ : OK_;
    if (r == OK_) P.pending = 1 + (int)face;
    pthread_mutex_unlock(&pmu);
    return r;
}

uint32_t gfxhost_picker_search(struct GfxhostInstance *inst, const char *utf8) {
    (void)inst;
    if (!utf8) return E_INVALID_;
    pthread_mutex_lock(&pmu);
    if (P.up - 1 != GFXHOST_PICKER_LIST) { pthread_mutex_unlock(&pmu); return E_NOT_FOUND_; }
    for (const unsigned char *c = (const unsigned char *)utf8; *c; c++) {
        size_t n = strlen(P.search);
        if (*c == '\b') { if (n) P.search[n - 1] = 0; }
        else if (*c == 0x1b) P.search[0] = 0;
        else if (*c == '\r' || *c == '\n') P.pick_pending = true;   // (picked at the next pad feed: on the menu's thread)
        else if (*c >= 32 && *c < 127 && n < SEARCH_MAX) P.search[n] = (char)*c, P.search[n + 1] = 0;
        // (other bytes: labels are ASCII, a non-ASCII character can match nothing; dropped)
    }
    list_build(), build_view();
    pthread_mutex_unlock(&pmu);
    return OK_;
}

void gfxhost__picker_test_reset(void) {
    pthread_mutex_lock(&pmu);
    memset(&R, 0, sizeof R);
    memset(&P, 0, sizeof P);
    memset(&view, 0, sizeof view);
    gfxhost__picker_visible = 0;
    pthread_mutex_unlock(&pmu);
}
