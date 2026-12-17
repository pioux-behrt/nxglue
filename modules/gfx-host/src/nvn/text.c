// Text entry, the on-screen keyboard (include/gfxhost_text.h, CONTRACTS §1.36): the state, the layouts, the
// navigation, typed text and the blocking run. No Vulkan and no window: vulkan/osk_draw.c draws the view this file
// builds (gfxhost__text_view); menu.c hands the pad here (gfxhost__text_pad) while the keyboard is up.
// tests/core/t_core_text.c drives it with made-up pads, typed text and times.
//
// Pad (positions, as the menu: EAST is the Switch's A): d-pad or left stick moves over the keys (held: 400 ms, then
// every 110 ms), A types the key, B deletes before the cursor (B on an empty text cancels), X (NORTH) shift (twice:
// caps lock), Y (WEST) space, L / R move the text cursor, Start (Plus) is OK. Pages: lower, upper (shift), symbols
// (the #+= key), and a number pad for GFXHOST_TEXT_DIGITS. The font is printable ASCII: other code points the player
// types on a keyboard are kept in the text and shown as '?'.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host.h"
#include "gfxhost_menu.h"
#include "gfxhost_text.h"
#include "text.h"

#define OK_ 0u
#define E_INVALID_ 0x100u
#define E_BUSY_ 0x10Bu
#define E_NOT_FOUND_ 0x108u
#define E_WRONG_LANE_ 0x10Du

#define MS_ 1000000ull
#define REPEAT_FIRST_NS (400 * MS_)
#define REPEAT_NS (110 * MS_)
#define STICK_NAV 16000
#define IDLE_NS (100 * MS_)      // no game frame for this long: the run presents the last image again
#define TURN_MS 16
#define NOTE_NS (2000 * MS_)
#define TEXT_BYTES 255
#define DEFAULT_MAX 64
#define TITLE_MAX 40
#define FIELD_W 38               // text cells shown in the field

_Atomic int gfxhost__text_visible;
_Atomic uint64_t gfxhost__text_last_present_ns;
void (*gfxhost__text_represent)(void);
bool (*gfxhost__text_on_render_thread)(void);

enum { PG_LOWER, PG_UPPER, PG_SYM, PG_DIGITS };
enum { K_CHAR, K_SHIFT, K_PAGE, K_SPACE, K_DEL, K_OK };
typedef struct {
    int kind;
    char ch;              // K_CHAR
    const char *label;    // the special keys
    int col, w;           // cells in the key row (set by layout())
} Key;
#define MAX_KROWS 6
#define MAX_KEYS 10
typedef struct {
    int nrows;
    int n[MAX_KROWS];
    Key k[MAX_KROWS][MAX_KEYS];
} Layout;

static const char *const k_rows[3][4] = {
    {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-"},
    {"1234567890", "QWERTYUIOP", "ASDFGHJKL\"", "ZXCVBNM;:_"},
    {"1234567890", "!@#$%^&*()", "~`+=[]{}\\|", "<>/?;:\"_',"},
};
static const char *const k_digits[2] = {"12345", "67890"};

static pthread_mutex_t tmu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool ever, open, latch;
    uint32_t state, flags, min, max, done_ev;
    char title[TITLE_MAX + 1];
    char initial[TEXT_BYTES + 1];
    char text[TEXT_BYTES + 1];
    int ncp, cur;                    // code points in text; the cursor (a code point index, 0..ncp)
    int page, shift;                 // shift: 0 off, 1 the next letter, 2 caps lock
    int krow, kkey;                  // the key cursor
    uint32_t prev_b, prev_held, rep_bit;
    uint64_t rep_t;
    char note[48];
    uint64_t note_until, opened_ns;
    int auto_stage;                  // NXGLUE_DEBUG_SCRIPT=text_auto: 0 waiting, 1 typed, 2 done
    bool shot_done;
} K;
static bool g_quitting;   // (gfxhost__text_quit: every keyboard from then on closes at once)

// ---------------------------------------------------------------- UTF-8
// One code point from s (at most n bytes): its length, or 0 for an invalid sequence (overlong, a surrogate, past
// U+10FFFF, cut short); *cp gets it.
static int u8_decode(const unsigned char *s, size_t n, uint32_t *cp) {
    if (!n) return 0;
    unsigned c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    int len = c >= 0xF0 && c <= 0xF4 ? 4 : c >= 0xE0 ? (c < 0xF0 ? 3 : 0) : c >= 0xC2 ? 2 : 0;
    if (!len || (size_t)len > n) return 0;
    uint32_t v = c & (0x3Fu >> (len - 1));
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        v = v << 6 | (s[i] & 0x3Fu);
    }
    static const uint32_t lo[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (v < lo[len] || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
    *cp = v;
    return len;
}
static int u8_encode(uint32_t cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6), o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) { o[0] = (char)(0xE0 | cp >> 12), o[1] = (char)(0x80 | (cp >> 6 & 0x3F)), o[2] = (char)(0x80 | (cp & 0x3F)); return 3; }
    o[0] = (char)(0xF0 | cp >> 18), o[1] = (char)(0x80 | (cp >> 12 & 0x3F)), o[2] = (char)(0x80 | (cp >> 6 & 0x3F)), o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}
static size_t cp_off(int idx) {   // the byte offset of code point idx in K.text (text is valid UTF-8)
    size_t o = 0, n = strlen(K.text);
    uint32_t cp;
    for (int i = 0; i < idx && o < n; i++) { int l = u8_decode((const unsigned char *)K.text + o, n - o, &cp); o += l ? (size_t)l : 1; }
    return o;
}

// ---------------------------------------------------------------- editing (tmu held)
static void note(const char *s) {
    snprintf(K.note, sizeof K.note, "%s", s);
    K.note_until = gfxhost__now_ns() + NOTE_NS;
}
static bool accepts(uint32_t cp) {
    if (cp < 32 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) return false;
    if ((K.flags & GFXHOST_TEXT_DIGITS) && (cp < '0' || cp > '9')) return false;
    if ((K.flags & GFXHOST_TEXT_ASCII) && cp > 126) return false;
    return true;
}
static void insert_cp(uint32_t cp) {
    if (!accepts(cp)) return;
    char e[4];
    int l = u8_encode(cp, e);
    size_t n = strlen(K.text);
    if ((uint32_t)K.ncp >= K.max || n + (size_t)l > TEXT_BYTES) {
        char m[48];
        if ((uint32_t)K.ncp >= K.max) snprintf(m, sizeof m, "At most %u characters", K.max);
        else snprintf(m, sizeof m, "Text is full");   // (the 255-byte answer: long UTF-8 code points)
        note(m);
        return;
    }
    size_t o = cp_off(K.cur);
    memmove(K.text + o + l, K.text + o, n - o + 1);
    memcpy(K.text + o, e, (size_t)l);
    K.ncp++, K.cur++;
    if (K.shift == 1 && ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z'))) K.shift = 0;   // (one letter, then lower)
}
static void delete_at(int idx) {   // the code point at idx
    if (idx < 0 || idx >= K.ncp) return;
    size_t a = cp_off(idx), b = cp_off(idx + 1), n = strlen(K.text);
    memmove(K.text + a, K.text + b, n - b + 1);
    K.ncp--;
    if (K.cur > idx) K.cur--;
}
static void close_as(uint32_t state) {
    if (!K.open) return;
    K.open = false, K.state = state, K.latch = true, K.done_ev |= GFXHOST_MENU_EV_TEXT_DONE;
    if (state != GFXHOST_TEXT_OK) snprintf(K.text, sizeof K.text, "%s", K.initial);
    gfxhost__text_visible = 0;
    LOG("[text] keyboard closed: %s (%d characters)\n", state == GFXHOST_TEXT_OK ? "OK" : "cancelled", state == GFXHOST_TEXT_OK ? K.ncp : 0);
}
static void ok(void) {
    if ((uint32_t)K.ncp < K.min) {
        char m[48];
        snprintf(m, sizeof m, "At least %u character%s", K.min, K.min == 1 ? "" : "s");
        note(m);
        return;
    }
    close_as(GFXHOST_TEXT_OK);
}
static void backspace(void) {
    if (K.ncp == 0) { close_as(GFXHOST_TEXT_CANCELLED); return; }
    delete_at(K.cur - 1);
}
static void osk_type_locked(const char *s) {
    size_t n = strlen(s);
    for (size_t i = 0; i < n && K.open;) {
        uint32_t cp;
        int l = u8_decode((const unsigned char *)s + i, n - i, &cp);
        if (!l) { i++; continue; }   // (an invalid byte: dropped)
        i += (size_t)l;
        if (cp == '\b') { if (K.ncp) delete_at(K.cur - 1); }   // (Backspace on a keyboard never cancels)
        else if (cp == '\r' || cp == '\n') ok();
        else if (cp == 0x1B) close_as(GFXHOST_TEXT_CANCELLED);
        else if (cp == 0x7F) delete_at(K.cur);
        else insert_cp(cp);
    }
}

// ---------------------------------------------------------------- layouts
static void layout(int page, Layout *L) {
    memset(L, 0, sizeof *L);
    if (page == PG_DIGITS) {
        for (int r = 0; r < 2; r++) {
            L->n[r] = 5;
            for (int i = 0; i < 5; i++) L->k[r][i] = (Key){K_CHAR, k_digits[r][i], NULL, 0, 0};
        }
        L->n[2] = 2;
        L->k[2][0] = (Key){K_DEL, 0, "Del", 0, 0};
        L->k[2][1] = (Key){K_OK, 0, "OK", 0, 0};
        L->nrows = 3;
    } else {
        int p = page == PG_SYM ? 2 : page == PG_UPPER ? 1 : 0;
        for (int r = 0; r < 4; r++) {
            L->n[r] = 10;
            for (int i = 0; i < 10; i++) L->k[r][i] = (Key){K_CHAR, k_rows[p][r][i], NULL, 0, 0};
        }
        L->n[4] = 5;
        L->k[4][0] = (Key){K_SHIFT, 0, K.shift == 2 ? "CAPS" : "Shift", 0, 0};
        L->k[4][1] = (Key){K_PAGE, 0, page == PG_SYM ? "abc" : "#+=", 0, 0};
        L->k[4][2] = (Key){K_SPACE, 0, "Space", 0, 0};
        L->k[4][3] = (Key){K_DEL, 0, "Del", 0, 0};
        L->k[4][4] = (Key){K_OK, 0, "OK", 0, 0};
        L->nrows = 5;
    }
    // cells: a character key is 3 wide (" x "); a special key its label + 2; rows centred on the widest (10 x 3 = 30)
    for (int r = 0; r < L->nrows; r++) {
        int w = 0;
        for (int i = 0; i < L->n[r]; i++) {
            Key *k = &L->k[r][i];
            k->w = k->kind == K_CHAR ? 3 : (int)strlen(k->label) + 2;
            w += k->w + (k->kind == K_CHAR || i == 0 ? 0 : 1);
        }
        int x = (30 - w) / 2;
        for (int i = 0; i < L->n[r]; i++) {
            Key *k = &L->k[r][i];
            if (k->kind != K_CHAR && i) x++;
            k->col = x, x += k->w;
        }
    }
}
static int page_now(void) {
    if (K.flags & GFXHOST_TEXT_DIGITS) return PG_DIGITS;
    if (K.page == PG_SYM) return PG_SYM;
    return K.shift ? PG_UPPER : PG_LOWER;
}

// ---------------------------------------------------------------- the pad (tmu held)
static void press_key(const Key *k) {
    switch (k->kind) {
    case K_CHAR: insert_cp((unsigned char)k->ch); break;
    case K_SHIFT: K.shift = K.shift ? (K.shift == 1 ? 2 : 0) : 1, K.page = PG_LOWER; break;
    case K_PAGE: K.page = K.page == PG_SYM ? PG_LOWER : PG_SYM, K.shift = 0; break;
    case K_SPACE: insert_cp(' '); break;
    case K_DEL: if (K.ncp) delete_at(K.cur - 1); break;
    case K_OK: ok(); break;
    }
}
static void move(int dx, int dy) {
    Layout L;
    layout(page_now(), &L);
    if (K.krow >= L.nrows) K.krow = L.nrows - 1;
    if (K.kkey >= L.n[K.krow]) K.kkey = L.n[K.krow] - 1;
    if (dx) K.kkey = (K.kkey + dx + L.n[K.krow]) % L.n[K.krow];
    if (dy) {
        const Key *k = &L.k[K.krow][K.kkey];
        int cx = 2 * k->col + k->w;   // (twice the centre)
        K.krow = (K.krow + dy + L.nrows) % L.nrows;
        int best = 0, bd = 1 << 30;
        for (int i = 0; i < L.n[K.krow]; i++) {
            const Key *t = &L.k[K.krow][i];
            int d = abs(2 * t->col + t->w - cx);
            if (d < bd) bd = d, best = i;
        }
        K.kkey = best;
    }
}
static void auto_check(uint64_t now);
bool gfxhost__text_pad(const GfxhostPadState *s, uint32_t *events) {
    pthread_mutex_lock(&tmu);
    auto_check(gfxhost__now_ns());   // (the knobs run on the host clock, not the pad's times)
    bool took = K.open || K.latch;
    if (K.open) {
        const uint32_t dirs = GFXHOST_PAD_DPAD_UP | GFXHOST_PAD_DPAD_DOWN | GFXHOST_PAD_DPAD_LEFT | GFXHOST_PAD_DPAD_RIGHT;
        uint32_t b = s->buttons, held = b & (dirs | GFXHOST_PAD_SOUTH | GFXHOST_PAD_LSHOULDER | GFXHOST_PAD_RSHOULDER);
        if (s->ly > STICK_NAV) held |= GFXHOST_PAD_DPAD_UP;
        if (s->ly < -STICK_NAV) held |= GFXHOST_PAD_DPAD_DOWN;
        if (s->lx < -STICK_NAV) held |= GFXHOST_PAD_DPAD_LEFT;
        if (s->lx > STICK_NAV) held |= GFXHOST_PAD_DPAD_RIGHT;
        uint32_t press = b & ~K.prev_b, edge = held & ~K.prev_held, fire = edge;
        K.prev_b = b, K.prev_held = held;
        uint64_t t = s->t_ns ? s->t_ns : gfxhost__now_ns();
        if (edge) K.rep_bit = edge & (0u - edge), K.rep_t = t + REPEAT_FIRST_NS;   // (the lowest new one repeats)
        else if (K.rep_bit && (held & K.rep_bit) && t >= K.rep_t) fire |= K.rep_bit, K.rep_t = t + REPEAT_NS;
        if (!(held & K.rep_bit)) K.rep_bit = 0;
        if (fire & GFXHOST_PAD_DPAD_UP) move(0, -1);
        if (fire & GFXHOST_PAD_DPAD_DOWN) move(0, 1);
        if (fire & GFXHOST_PAD_DPAD_LEFT) move(-1, 0);
        if (fire & GFXHOST_PAD_DPAD_RIGHT) move(1, 0);
        if ((fire & GFXHOST_PAD_LSHOULDER) && K.cur > 0) K.cur--;
        if ((fire & GFXHOST_PAD_RSHOULDER) && K.cur < K.ncp) K.cur++;
        if (press & GFXHOST_PAD_EAST) {
            Layout L;
            layout(page_now(), &L);
            press_key(&L.k[K.krow][K.kkey]);
        }
        if (K.open && (press & GFXHOST_PAD_NORTH) && !(K.flags & GFXHOST_TEXT_DIGITS)) {
            K.shift = K.shift ? (K.shift == 1 ? 2 : 0) : 1;
            if (K.page == PG_SYM) K.page = PG_LOWER;
        }
        if (K.open && (press & GFXHOST_PAD_WEST)) insert_cp(' ');
        if (K.open && (fire & GFXHOST_PAD_SOUTH)) {
            if (K.ncp == 0 && (press & GFXHOST_PAD_SOUTH)) close_as(GFXHOST_TEXT_CANCELLED);   // (a held B stops at empty)
            else if (K.ncp) delete_at(K.cur - 1);
        }
        if (K.open && (press & GFXHOST_PAD_START)) ok();
    } else if (K.latch && s->buttons == 0) {
        K.latch = false;   // (every button that closed it is up: the game gets the pad from the next call)
    }
    if (events) *events = K.done_ev;
    K.done_ev = 0;
    pthread_mutex_unlock(&tmu);
    return took;
}

// ---------------------------------------------------------------- the view (tmu held)
static void put(OskView *v, int r, int c, const char *s) {
    for (int i = 0; s[i] && c + i < v->ncols; i++) if (c + i >= 0) v->rows[r][c + i] = s[i];
}
static void build_view(OskView *v) {
    memset(v, 0, sizeof *v);
    v->ncols = 46, v->nrows = 0;
    for (int r = 0; r < OSK_ROWS; r++) memset(v->rows[r], ' ', (size_t)v->ncols), v->rows[r][v->ncols] = 0;
    v->title_row = 1;
    char t[TITLE_MAX + 3];
    snprintf(t, sizeof t, " %s", K.title);
    put(v, 1, 1, t);
    // the field: the text (one cell a code point, '?' outside ASCII, '*' secret), scrolled to keep the cursor in view
    v->field_row = 3, v->field_col = 4, v->field_w = FIELD_W;
    int first = K.cur > FIELD_W - 1 ? K.cur - (FIELD_W - 1) : 0;
    size_t o = 0, n = strlen(K.text);
    for (int i = 0, x = 0; o < n; i++) {
        uint32_t cp;
        int l = u8_decode((const unsigned char *)K.text + o, n - o, &cp);
        o += l ? (size_t)l : 1;
        if (i < first) continue;
        if (x >= FIELD_W) break;
        char ch = (K.flags & GFXHOST_TEXT_SECRET) ? '*' : (cp >= 32 && cp <= 126) ? (char)cp : '?';
        v->rows[3][v->field_col + x++] = ch;
    }
    v->cur_row = 3, v->cur_col = v->field_col + (K.cur - first);
    // the count, or a note
    char c[48];
    if (K.note[0] && gfxhost__now_ns() < K.note_until) snprintf(c, sizeof c, "%s", K.note);
    else snprintf(c, sizeof c, "%d / %u", K.ncp, K.max);
    put(v, 4, v->field_col + FIELD_W - (int)strlen(c), c);
    // the keys
    Layout L;
    int pg = page_now();
    layout(pg, &L);
    if (K.krow >= L.nrows) K.krow = L.nrows - 1;
    if (K.kkey >= L.n[K.krow]) K.kkey = L.n[K.krow] - 1;
    int x0 = (v->ncols - 30) / 2, y0 = 6;
    for (int r = 0; r < L.nrows; r++) {
        for (int i = 0; i < L.n[r]; i++) {
            const Key *k = &L.k[r][i];
            char cell[12];
            if (k->kind == K_CHAR) snprintf(cell, sizeof cell, " %c ", k->ch);
            else snprintf(cell, sizeof cell, " %s ", k->label);
            put(v, y0 + r, x0 + k->col, cell);
            if (r == K.krow && i == K.kkey) v->key_row = y0 + r, v->key_col = x0 + k->col, v->key_w = k->w;
        }
    }
    int help = y0 + L.nrows + 1;
    put(v, help, 2, (K.flags & GFXHOST_TEXT_DIGITS) ? "A type  B delete  L/R move  + OK"
                                                     : "A type B del X shift Y space L/R move + OK");
    v->nrows = help + 2;
}
bool gfxhost__text_view(OskView *out) {
    pthread_mutex_lock(&tmu);
    bool up = K.open;
    if (up) build_view(out);
    pthread_mutex_unlock(&tmu);
    return up;
}

// ---------------------------------------------------------------- the test knobs (tmu held)
// NXGLUE_DEBUG_SCRIPT=text_auto=<text>: every keyboard gets that text (replacing the initial one) NXGLUE_DEBUG_SCRIPT=text_auto_ms after it
// opened (default 500), and OK at twice that. NXGLUE_DEBUG_SHOT=text_shot=<ms>: once, the window image that many ms after a
// keyboard opened is saved (build/window_text.png).
static void auto_check(uint64_t now) {
    if (!K.open || K.auto_stage >= 2) return;
    const char *a = gfxhost__getenv("NXGLUE_DEBUG_SCRIPT:text_auto");
    if (!a) { K.auto_stage = 2; return; }
    const char *m = gfxhost__getenv("NXGLUE_DEBUG_SCRIPT:text_auto_ms");
    uint64_t ms = m && atol(m) >= 0 ? (uint64_t)atol(m) : 500;
    if (K.auto_stage == 0 && now >= K.opened_ns + ms * MS_) {
        K.text[0] = 0, K.ncp = K.cur = 0;
        osk_type_locked(a);
        K.auto_stage = 1;
        LOG("[text] NXGLUE_DEBUG_SCRIPT=text_auto: %d characters typed\n", K.ncp);
    }
    if (K.auto_stage == 1 && now >= K.opened_ns + 2 * ms * MS_) {
        K.auto_stage = 2;
        osk_type_locked("\r");
    }
}
const char *gfxhost__text_shot_path(void) {
    pthread_mutex_lock(&tmu);
    const char *r = NULL;
    if (K.open && !K.shot_done) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:text_shot");
        if (!e) K.shot_done = true;
        else if (gfxhost__now_ns() >= K.opened_ns + (uint64_t)(atol(e) > 0 ? atol(e) : 0) * MS_) {
            K.shot_done = true, r = "build/window_text.png";
            LOG("[text] NXGLUE_DEBUG_SHOT=text_shot: %s\n", r);
        }
    }
    pthread_mutex_unlock(&tmu);
    return r;
}

// ---------------------------------------------------------------- the calls
static void copy_ascii(char *o, size_t cap, const char *s) {
    size_t j = 0;
    for (size_t i = 0; s && s[i] && j + 1 < cap; i++) o[j++] = (unsigned char)s[i] >= 32 && (unsigned char)s[i] <= 126 ? s[i] : '?';
    o[j] = 0;
}
uint32_t gfxhost_text_open(struct GfxhostInstance *inst, const GfxhostTextEntry *e) {
    (void)inst;   // (one keyboard per process, like the menu)
    if (!e || e->size < offsetof(GfxhostTextEntry, pump)) return E_INVALID_;
    uint32_t max = e->max_chars ? e->max_chars : DEFAULT_MAX;
    if (max > TEXT_BYTES || e->min_chars > max) return E_INVALID_;
    pthread_mutex_lock(&tmu);
    if (K.open) { pthread_mutex_unlock(&tmu); return E_BUSY_; }
    bool shot_done = K.shot_done;
    uint32_t done_ev = K.done_ev;
    memset(&K, 0, sizeof K);
    K.shot_done = shot_done, K.done_ev = done_ev;
    K.ever = true, K.flags = e->flags, K.min = e->min_chars, K.max = max;
    copy_ascii(K.title, sizeof K.title, e->title ? e->title : "Text");
    K.open = true, K.state = GFXHOST_TEXT_OPEN;
    // the initial text through the typing rules (flags, max_chars, valid UTF-8; control characters dropped)
    const char *in = e->initial ? e->initial : "";
    for (size_t i = 0, n = strlen(in); i < n;) {
        uint32_t cp;
        int l = u8_decode((const unsigned char *)in + i, n - i, &cp);
        if (!l) { i++; continue; }
        i += (size_t)l;
        insert_cp(cp);
    }
    snprintf(K.initial, sizeof K.initial, "%s", K.text);
    K.note[0] = 0;
    K.shift = (e->flags & GFXHOST_TEXT_UPPER_FIRST) && K.ncp == 0 ? 1 : 0;
    K.krow = (e->flags & GFXHOST_TEXT_DIGITS) ? 0 : 1, K.kkey = 0;
    K.prev_b = K.prev_held = 0xFFFFFFFFu;   // (buttons held as it opens, the A that asked for it, are not presses)
    K.opened_ns = gfxhost__now_ns();
    gfxhost__text_visible = 1;
    LOG("[text] keyboard open: \"%s\" (%u..%u characters, flags 0x%x)\n", K.title, K.min, K.max, K.flags);
    if (g_quitting) close_as(GFXHOST_TEXT_CANCELLED);   // (the quit sequence started: closed at once)
    pthread_mutex_unlock(&tmu);
    return OK_;
}

uint32_t gfxhost_text_poll(struct GfxhostInstance *inst, GfxhostTextResult *out) {
    (void)inst;
    if (out && out->size < sizeof *out) return E_INVALID_;
    pthread_mutex_lock(&tmu);
    auto_check(gfxhost__now_ns());
    uint32_t st = K.ever ? K.state : E_NOT_FOUND_;
    if (out) {
        memset(out->text, 0, sizeof out->text);
        out->state = K.ever ? K.state : GFXHOST_TEXT_CANCELLED;
        snprintf(out->text, sizeof out->text, "%s", K.text);
    }
    pthread_mutex_unlock(&tmu);
    return st;
}

uint32_t gfxhost_text_feed(struct GfxhostInstance *inst, const char *utf8) {
    (void)inst;
    if (!utf8) return E_INVALID_;
    pthread_mutex_lock(&tmu);
    uint32_t r = K.open ? OK_ : E_NOT_FOUND_;
    if (K.open) osk_type_locked(utf8);
    pthread_mutex_unlock(&tmu);
    return r;
}

uint32_t gfxhost_text_cancel(struct GfxhostInstance *inst) {
    (void)inst;
    pthread_mutex_lock(&tmu);
    uint32_t r = K.open ? OK_ : E_NOT_FOUND_;
    close_as(GFXHOST_TEXT_CANCELLED);
    pthread_mutex_unlock(&tmu);
    return r;
}

uint32_t gfxhost_text_run(struct GfxhostInstance *inst, const GfxhostTextEntry *e, GfxhostTextResult *out) {
    if (!out || out->size < sizeof *out) return E_INVALID_;
    if (gfxhost__menu_pad_depth > 0 || (gfxhost__text_on_render_thread && gfxhost__text_on_render_thread())) return E_WRONG_LANE_;
    uint32_t r = gfxhost_text_open(inst, e);
    if (r != OK_) return r;
    void (*pump)(void *) = e->size >= offsetof(GfxhostTextEntry, pump_ctx) + sizeof e->pump_ctx ? e->pump : NULL;
    void *pctx = pump ? e->pump_ctx : NULL;
    uint64_t represented = 0;
    for (;;) {
        uint64_t t0 = gfxhost__now_ns();
        if (pump) pump(pctx);
        uint32_t st = gfxhost_text_poll(inst, NULL);
        if (st != GFXHOST_TEXT_OPEN) break;
        uint64_t last = gfxhost__text_last_present_ns;
        if (gfxhost__text_represent && t0 > last + IDLE_NS) {
            if (!represented++) LOG("[text] the game presents no frames: the last image is presented again while the keyboard is up\n");
            gfxhost__text_represent();
        }
        uint64_t dt = gfxhost__now_ns() - t0;
        if (dt < TURN_MS * MS_) gfxhost__sleep_ms((uint32_t)((TURN_MS * MS_ - dt) / MS_) + 1);
    }
    return gfxhost_text_poll(inst, out);
}

void gfxhost__text_quit(void) {
    pthread_mutex_lock(&tmu);
    g_quitting = true;
    close_as(GFXHOST_TEXT_CANCELLED);
    pthread_mutex_unlock(&tmu);
}

void gfxhost__text_test_reset(void) {
    pthread_mutex_lock(&tmu);
    memset(&K, 0, sizeof K);
    g_quitting = false;
    gfxhost__text_visible = 0;
    pthread_mutex_unlock(&tmu);
}
