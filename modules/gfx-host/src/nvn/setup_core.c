// gfx-host: the setup screen's pure part (setup_core.h): state, input, text, test script. No Vulkan, no clock.
// SPDX-License-Identifier: MIT
#include "setup_core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy(char *dst, size_t n, const char *s) {  // printable ASCII only, cut to n - 1
    size_t i = 0;
    for (; s && s[i] && i + 1 < n; i++) dst[i] = (s[i] >= 32 && s[i] < 127) ? s[i] : '?';
    dst[i] = 0;
}

void setup_core_init(SetupCore *c, const GfxhostSetupPort *p) {
    memset(c, 0, sizeof *c);
    copy(c->game, sizeof c->game, p->game && *p->game ? p->game : "The game");
    copy(c->title_id, sizeof c->title_id, p->title_id);
    copy(c->version, sizeof c->version, p->version);
    copy(c->data_dir, sizeof c->data_dir, p->data_dir);
    copy(c->log_path, sizeof c->log_path, p->log_path);
    for (int i = 0; i < GFXHOST_SETUP_LAYOUT_LINES && p->layout[i]; i++)
        copy(c->layout[c->nlayout++], SETUP_COLS - 1, p->layout[i]);
    c->romfs_bytes = p->romfs_bytes;
    c->has_build = p->build != NULL;
    c->state = GFXHOST_SETUP_READY;
}

uint32_t setup_core_classify(bool has_build, const GfxhostSetupCheck *k) {
    if (k->dump) return GFXHOST_SETUP_MISSING;
    if (k->code != GFXHOST_SETUP_CODE_OK) return has_build ? GFXHOST_SETUP_NEED_BUILD : GFXHOST_SETUP_NO_BUILDER;
    return GFXHOST_SETUP_READY;
}

const char *setup_core_state_name(uint32_t s) {
    static const char *const n[] = {"ready", "missing", "need-build", "building", "failed", "no-builder", "quit"};
    return s < sizeof n / sizeof n[0] ? n[s] : "?";
}

// ---- the actions each screen offers, in order
enum { A_RETRY, A_PATHS, A_QUIT, A_BACK, A_BUILD_AGAIN };
static int actions(const SetupCore *c, int out[4]) {
    int n = 0;
    if (c->paths) { out[n++] = A_BACK; return n; }
    switch (c->state) {
    case GFXHOST_SETUP_MISSING: case GFXHOST_SETUP_NO_BUILDER: out[n++] = A_RETRY, out[n++] = A_PATHS, out[n++] = A_QUIT; break;
    case GFXHOST_SETUP_FAILED: out[n++] = A_BUILD_AGAIN, out[n++] = A_PATHS, out[n++] = A_QUIT; break;
    default: break;   // (need-build, building: nothing to select; Back + Start or Esc quits)
    }
    return n;
}
static const char *action_label(int a) {
    switch (a) {
    case A_RETRY: return "Check again";
    case A_PATHS: return "Show the full folder paths";
    case A_QUIT: return "Quit";
    case A_BACK: return "Back";
    case A_BUILD_AGAIN: return "Try the build again";
    }
    return "?";
}

void setup_core_enter(SetupCore *c, uint32_t state) {
    c->state = state;
    c->cursor = 0;
    if (state == GFXHOST_SETUP_BUILDING) c->done = c->total = 0, c->permille = -1, c->step[0] = c->tail[0] = c->why[0] = 0, c->build_ms = 0;
}

static int toggle_paths(SetupCore *c) {
    c->paths = !c->paths;
    c->cursor = 0;
    return SETUP_ACT_PATHS;
}

int setup_core_input(SetupCore *c, uint32_t b, int32_t ly, uint32_t keys) {
    uint32_t down = b & ~c->prev_buttons;
    c->prev_buttons = b;
    int dir = ly > 16000 ? -1 : ly < -16000 ? 1 : 0;   // (y up: pushed up = the row above)
    int stick = dir != c->prev_dir ? dir : 0;
    c->prev_dir = dir;
    int acts[4], n = actions(c, acts);
    if (keys & GFXHOST_SETUP_KEY_QUIT) return SETUP_ACT_QUIT;
    if ((b & (GFXHOST_PAD_BACK | GFXHOST_PAD_START)) == (GFXHOST_PAD_BACK | GFXHOST_PAD_START) &&
        (down & (GFXHOST_PAD_BACK | GFXHOST_PAD_START)))
        return SETUP_ACT_QUIT;
    bool chord = (b & (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK)) == (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK) &&
                 (down & (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK));
    if (chord || (down & GFXHOST_PAD_GUIDE) || (keys & GFXHOST_SETUP_KEY_PATH)) return toggle_paths(c);
    if (c->paths && ((down & GFXHOST_PAD_SOUTH) || (keys & GFXHOST_SETUP_KEY_BACK))) return toggle_paths(c);
    if (keys & GFXHOST_SETUP_KEY_RETRY) {
        if (c->state == GFXHOST_SETUP_MISSING || c->state == GFXHOST_SETUP_NO_BUILDER || c->state == GFXHOST_SETUP_FAILED) {
            c->paths = false;
            return SETUP_ACT_RETRY;
        }
        return SETUP_ACT_NONE;
    }
    if ((down & GFXHOST_PAD_DPAD_UP) || (keys & GFXHOST_SETUP_KEY_UP) || stick < 0) c->cursor = c->cursor > 0 ? c->cursor - 1 : 0;
    if (n && ((down & GFXHOST_PAD_DPAD_DOWN) || (keys & GFXHOST_SETUP_KEY_DOWN) || stick > 0)) c->cursor = c->cursor + 1 < n ? c->cursor + 1 : n - 1;
    if (n && ((down & GFXHOST_PAD_EAST) || (keys & GFXHOST_SETUP_KEY_SELECT))) {
        switch (acts[c->cursor < n ? c->cursor : 0]) {
        case A_RETRY: case A_BUILD_AGAIN: return SETUP_ACT_RETRY;
        case A_PATHS: case A_BACK: return toggle_paths(c);
        case A_QUIT: return SETUP_ACT_QUIT;
        }
    }
    return SETUP_ACT_NONE;
}

void setup_core_gb(uint64_t bytes, char *out, int n) {
    if (bytes && bytes < 950000000ull) {   // (under a GB: in MB, at least 1)
        unsigned long long m = (bytes + 500000ull) / 1000000ull;
        snprintf(out, (size_t)n, "%llu MB", m ? m : 1);
        return;
    }
    unsigned long long t = (bytes + 50000000ull) / 100000000ull;   // tenths of a GB, rounded
    snprintf(out, (size_t)n, "%llu.%llu GB", t / 10, t % 10);
}

int setup_core_wrap(const char *s, int width, char out[][SETUP_COLS + 1], int max) {
    if (width > SETUP_COLS) width = SETUP_COLS;
    int n = 0;
    size_t len = s ? strlen(s) : 0, i = 0;
    while (i < len && n < max) {
        size_t take = len - i;
        if ((int)take > width) {
            take = (size_t)width;
            size_t cut = 0;   // the last '/' or ' ' that still fits (the break goes after it)
            for (size_t k = take; k > (size_t)width / 3; k--)
                if (s[i + k - 1] == '/' || s[i + k - 1] == ' ') { cut = k; break; }
            if (cut) take = cut;
        }
        memcpy(out[n], s + i, take);
        out[n][take] = 0;
        n++;
        i += take;
        while (i < len && s[i] == ' ') i++;
    }
    return n;
}

// ---- text
typedef struct { SetupText *t; } W;
static void line(W *w, const char *fmt, ...) {
    if (w->t->nrows >= SETUP_ROWS) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    copy(w->t->rows[w->t->nrows], SETUP_COLS + 1, buf);
    w->t->nrows++;
}
static void wrapped(W *w, const char *indent, const char *s, int max) {
    char l[8][SETUP_COLS + 1];
    int ind = (int)strlen(indent);
    int n = setup_core_wrap(s, SETUP_COLS - ind, l, max > 8 ? 8 : max);
    for (int i = 0; i < n; i++) line(w, "%s%s", indent, l[i]);
}
static void menu_rows(W *w, const SetupCore *c) {
    int acts[4], n = actions(c, acts);
    line(w, "");
    for (int i = 0; i < n; i++) {
        if (i == c->cursor) w->t->highlight = w->t->nrows;
        line(w, "%s%s", i == c->cursor ? "> " : "  ", action_label(acts[i]));
    }
    if (n) line(w, "");
    if (c->paths) line(w, "A or B: back   Keys: Enter or Backspace back");
    else if (!n) line(w, "Back+Start or Esc: quit");
    else {
        line(w, "Up/Down: move   A: select   L3+R3: folder paths");
        line(w, c->state == GFXHOST_SETUP_FAILED ? "Keys: arrows, Enter, R try again, P paths, Esc quit" :
                                                   "Keys: arrows, Enter, R check again, P paths, Esc quit");
    }
}
static void expected(W *w, const SetupCore *c) {
    char gb[32];
    if (c->title_id[0] || c->version[0])
        line(w, "Expected: title %s, version %s", c->title_id[0] ? c->title_id : "?", c->version[0] ? c->version : "?");
    if (c->romfs_bytes) setup_core_gb(c->romfs_bytes, gb, sizeof gb), line(w, "          romfs about %s", gb);
}

int setup_core_text(const SetupCore *c, SetupText *out) {
    memset(out, 0, sizeof *out);
    out->highlight = -1;
    W w = {out};
    const GfxhostSetupCheck *k = &c->check;
    char gb[32];
    if (c->paths) {
        line(&w, "%s: folder paths", c->game);
        line(&w, "");
        line(&w, "Game files go in:");
        wrapped(&w, "  ", c->data_dir[0] ? c->data_dir : "(not known)", 8);
        if (c->log_path[0]) line(&w, "Log:"), wrapped(&w, "  ", c->log_path, 6);
        menu_rows(&w, c);
    } else if (c->state == GFXHOST_SETUP_MISSING) {
        line(&w, "%s: setup", c->game);
        line(&w, "");
        bool none = (k->dump & GFXHOST_SETUP_DUMP_NO_DIR) ||
                    ((k->dump & GFXHOST_SETUP_DUMP_NO_EXEFS) && (k->dump & GFXHOST_SETUP_DUMP_NO_ROMFS));
        line(&w, none ? "No game files were found." : "The game files are incomplete or not the right ones.");
        line(&w, "Missing or wrong:");
        if (k->dump & GFXHOST_SETUP_DUMP_NO_DIR) line(&w, "  - the folder below does not exist yet");
        else {
            if (k->dump & GFXHOST_SETUP_DUMP_NO_EXEFS) line(&w, "  - the exefs/ folder");
            if (k->dump & GFXHOST_SETUP_DUMP_NO_MAIN) line(&w, "  - exefs/main (missing, or not a game executable)");
            if (k->dump & GFXHOST_SETUP_DUMP_EXEFS_PART) line(&w, "  - a part of exefs/");
            if (k->dump & GFXHOST_SETUP_DUMP_NO_ROMFS) line(&w, "  - the romfs/ folder");
        }
        if (k->dump & GFXHOST_SETUP_DUMP_ROMFS_SMALL)
            setup_core_gb(k->romfs_bytes, gb, sizeof gb), line(&w, "  - romfs is only %s: half copied, or an update only", gb);
        if (k->dump & GFXHOST_SETUP_DUMP_TITLE) line(&w, "  - another game: title %s", k->title_id[0] ? k->title_id : "unknown");
        if (k->dump & GFXHOST_SETUP_DUMP_VERSION) line(&w, "  - another version of the game: %s", k->version[0] ? k->version : "unknown");
        if (k->note[0]) wrapped(&w, "    ", k->note, 2);
        line(&w, "");
        line(&w, "Put your own dump of the game in:");
        wrapped(&w, "  ", c->data_dir[0] ? c->data_dir : "(not known)", 3);
        if (c->nlayout) line(&w, "with:");
        for (int i = 0; i < c->nlayout; i++) line(&w, "  %s", c->layout[i]);
        expected(&w, c);
        menu_rows(&w, c);
    } else if (c->state == GFXHOST_SETUP_NEED_BUILD || c->state == GFXHOST_SETUP_BUILDING) {
        line(&w, "%s: first start", c->game);
        line(&w, "");
        if (c->total) line(&w, "Building game code... %u/%u", c->done, c->total);
        else line(&w, "Building game code...");
        int pm = c->permille >= 0 ? c->permille : c->total ? (int)((uint64_t)c->done * 1000 / c->total) : -1;
        if (pm >= 0) {
            if (pm > 1000) pm = 1000;
            char bar[41];
            for (int i = 0; i < 40; i++) bar[i] = i < pm * 40 / 1000 ? '#' : '-';
            bar[40] = 0;
            line(&w, "[%s] %3d%%", bar, pm / 10);
        }
        line(&w, "%s", c->step[0] ? c->step : "Starting...");
        unsigned s = (unsigned)(c->build_ms / 1000);
        line(&w, "Elapsed %u:%02u", s / 60, s % 60);
        if (c->tail[0]) line(&w, "Log: %.*s", SETUP_COLS - 5, c->tail);
        line(&w, "");
        line(&w, "This runs once for each new version of the app,");
        line(&w, "from your own game files. It can take several minutes.");
        menu_rows(&w, c);
    } else if (c->state == GFXHOST_SETUP_FAILED) {
        line(&w, "%s: setup", c->game);
        line(&w, "");
        line(&w, "Building the game code failed:");
        wrapped(&w, "  ", c->why[0] ? c->why : "(no reason given)", 4);
        if (c->log_path[0]) line(&w, "Details are in the log:"), wrapped(&w, "  ", c->log_path, 3);
        if (c->tail[0]) line(&w, "Last log line:"), wrapped(&w, "  ", c->tail, 2);
        menu_rows(&w, c);
    } else if (c->state == GFXHOST_SETUP_NO_BUILDER) {
        line(&w, "%s: setup", c->game);
        line(&w, "");
        line(&w, "The game files are there, but the game code for this");
        line(&w, k->code == GFXHOST_SETUP_CODE_STALE ? "version of the app was built for another version," :
                                                         "version of the app is not built yet,");
        line(&w, "and this build of the app cannot build it.");
        if (k->note[0]) wrapped(&w, "  ", k->note, 3);
        line(&w, "See the README, then check again.");
        line(&w, "");
        line(&w, "Game folder:");
        wrapped(&w, "  ", c->data_dir[0] ? c->data_dir : "(not known)", 3);
        menu_rows(&w, c);
    } else {
        line(&w, "%s: %s", c->game, c->state == GFXHOST_SETUP_QUIT ? "quitting" : "starting");
    }
    int cols = 0;
    for (int r = 0; r < out->nrows; r++) { int l = (int)strlen(out->rows[r]); if (l > cols) cols = l; }
    out->ncols = cols + 2 > SETUP_COLS ? SETUP_COLS : cols + 2;
    return out->nrows;
}

// ---- the test script
int setup_script_parse(const char *s, SetupScriptStep *out, int max) {
    static const struct { const char *name; uint32_t keys, buttons; } names[] = {
        {"up", GFXHOST_SETUP_KEY_UP, 0}, {"down", GFXHOST_SETUP_KEY_DOWN, 0}, {"select", GFXHOST_SETUP_KEY_SELECT, 0},
        {"retry", GFXHOST_SETUP_KEY_RETRY, 0}, {"paths", GFXHOST_SETUP_KEY_PATH, 0}, {"back", GFXHOST_SETUP_KEY_BACK, 0},
        {"quit", GFXHOST_SETUP_KEY_QUIT, 0}, {"a", 0, GFXHOST_PAD_EAST}, {"b", 0, GFXHOST_PAD_SOUTH},
        {"l3r3", 0, GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK},
    };
    if (!s) return 0;
    int n = 0;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        char *e;
        unsigned long ms = strtoul(p, &e, 10);
        if (e == p || *e != ':') return -1;
        p = e + 1;
        size_t len = strcspn(p, ", ");
        int hit = -1;
        for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
            if (strlen(names[i].name) == len && !strncmp(p, names[i].name, len)) hit = (int)i;
        if (hit < 0 || n >= max) return -1;
        if (n && ms < out[n - 1].ms) return -1;   // (in time order)
        out[n++] = (SetupScriptStep){(uint32_t)ms, names[hit].keys, names[hit].buttons};
        p += len;
    }
    return n;
}
