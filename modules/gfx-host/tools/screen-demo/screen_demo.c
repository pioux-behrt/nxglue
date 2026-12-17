// tools/screen-demo: the screen view's demo driver (include/gfxhost_screen.h). A fake setup engine (the pages and
// states: welcome, found, roots, the folder picker, problem pages,
// options, review, building with phases / ETA / cancel, cancel?, resume, failed, details, starting) drawn by the
// library over a background read from PNG frames. Input is scripted (the default: every page and state, a PNG of each,
// every event checked) or real (--interactive: any SDL gamepad ORed, the keyboard, the mouse). No game data: the
// names, folders and numbers are made up.
//   screen_demo [--size WxH] [--art <prefix>] [--safe x,y,w,h] [--crop x0,x1] [--frame-ms N] [--out DIR] [--interactive]
//   <prefix>-f0.png, -f1.png, ... are the art's frames (as art/setup-bg/frames/); no --art: no background.
// Exit 0: the script ran and every event was the one expected (DEMO OK); 1: a mismatch (DEMO FAIL lines).
// SPDX-License-Identifier: MIT
#include "../../src/nvn/nxglue_envbool.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <limits.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include "gfxhost.h"
#include "gfxhost_entry.h"
#include "gfxhost_screen.h"
#include "../../src/nvn/nxglue_debug.h"

// ---------------------------------------------------------------- the window (as tools/replay/null_port.c)
static SDL_Window *win;
static const char *const *w_inst_ext(uint32_t *n) { Uint32 k = 0; const char *const *e = SDL_Vulkan_GetInstanceExtensions(&k); *n = k; return e; }
static bool w_surface(void *inst, uint64_t *surface, const char **why) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    bool ok = SDL_Vulkan_CreateSurface(win, (VkInstance)inst, NULL, &s);
    *surface = (uint64_t)(uintptr_t)s, *why = ok ? "" : SDL_GetError();
    return ok;
}
static void w_pixel_size(int *w, int *h) { SDL_GetWindowSizeInPixels(win, w, h); }
static double w_refresh(uint32_t *display) { *display = 0; return 60; }
static void w_overlay(void *cmd, uint32_t w, uint32_t h, int64_t frame) { (void)cmd, (void)w, (void)h, (void)frame; }
static void w_presented(uint64_t frames) { (void)frames; }
static bool w_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
    bool ok = s && SDL_SavePNG(s, path);
    *why = ok ? "" : SDL_GetError();
    SDL_DestroySurface(s);
    return ok;
}
static const GfxhostWindow w_window = {
    .size = sizeof w_window, .instance_extensions = w_inst_ext, .create_surface = w_surface, .pixel_size = w_pixel_size,
    .refresh_hz = w_refresh, .overlay = w_overlay, .presented = w_presented, .save_png = w_save_png,
};
void gfxhost__core_window_open(const GfxhostWindow *w);
void gfxhost__core_window_ready(void);

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return 16ull << 20; }
static void logm(void *hc, int level, const char *m) { (void)hc; if (level <= 3) fputs(m, stderr); }
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

// ---------------------------------------------------------------- the fake engine
enum { P_WELCOME = 1, P_FOUND, P_ROOTS, P_PICK, P_PROBLEM, P_OPTIONS, P_REVIEW, P_BUILDING, P_CANCEL, P_RESUME, P_FAILED,
       P_DETAILS, P_STARTING, P_QUIT };
static const char *const page_name[] = {"", "welcome", "found", "roots", "pick", "problem", "options", "review", "building",
                                        "cancel", "resume", "failed", "details", "starting", "quit"};
#define GAME "Example Game"
#define NPHASE 3
static const char *const phase_label[NPHASE] = {"Building the game data", "Recompiling the game code", "Preparing shaders"};
static const int phase_weight[NPHASE] = {80, 850, 70};   // (permille of the whole)

typedef struct {
    int page, back_page, details_from;
    uint32_t serial;              // the view's page id: bumped on every page change (and on a new folder)
    char path[512];
    int depth;
    int problem;                  // which problem page
    int opt[4];                   // option values
    int permille;                 // the build, 0..1000
    int resumed_from;
    bool fail_build, cancelled_once;
    uint64_t build_ms;
    int start_frames;
    int pick_cursor;              // the picker's cursor at the top level (kept across problem pages)
    bool hidden;                  // the picker lists dot folders (Select)
} Eng;
static Eng E;
// a fake HOME with a Steam install the way a Deck has it: ~/.steam/steam is a symlink to ~/.local/share/Steam. The demo shows the
// resolved folder as the "Steam" root (the real engine does this in sys-host setup_fs.c; tested there).
static char fake_home[256], steam_real[512];
static void make_fake_home(void) {
    snprintf(fake_home, sizeof fake_home, "/tmp/screen-demo-home-XXXXXX");
    if (!mkdtemp(fake_home)) { fake_home[0] = 0; return; }
    char a[600], b[600];
    snprintf(a, sizeof a, "%s/.local/share/Steam/steamapps/common", fake_home);
    snprintf(b, sizeof b, "mkdir -p '%s' '%s/.steam'", a, fake_home);
    if (system(b) != 0) return;
    snprintf(a, sizeof a, "%s/.local/share/Steam", fake_home);
    snprintf(b, sizeof b, "%s/.steam/steam", fake_home);
    if (symlink(a, b) != 0) return;
    char *r = realpath(b, NULL);
    if (r) { snprintf(steam_real, sizeof steam_real, "%s", r); free(r); }
}

static void go(int page) {
    if (page == P_DETAILS) E.details_from = E.page;
    E.page = page, E.serial++;
    fprintf(stderr, "[demo] page %s\n", page_name[page]);
}

static const char *const opt_label[4] = {"Build speed", "Prepare shaders now", "Adaptive performance", "Language"};
static const char *const opt_vals[4][4] = {{"Auto", "Quiet (half the cores)", "Fastest", NULL}, {"On", "Off", NULL, NULL},
                                           {"Off", "Favor resolution", "Favor frame rate", NULL}, {"Auto", "English", "Francais", "Deutsch"}};
static const char *const opt_help[4] = {"Changes the build time, heat and fan noise. Auto keeps it cool.",
                                        "A few minutes now instead of stutter the first time you see things.",
                                        "Lowers the resolution or the frame rate when the device is busy.",
                                        "Needs a restart later, so it is cheaper to set it now."};
static int opt_n(int i) { int n = 0; while (n < 4 && opt_vals[i][n]) n++; return n; }

// problem pages: title, two lines, the expected layout
typedef struct { const char *title, *cause, *todo; } Problem;
static const Problem problems[] = {
    {"No game files here", "There is no exefs folder in this folder or below it (4 levels).",
     "Pick the folder that holds exefs/ and romfs/ (or romfs.bin)."},
    {"This is a packaged copy", "The folder holds .nsp / .xci files. They need to be extracted first.",
     "Extract it with your own tools and keys, then pick the extracted folder."},
    {"This is another game", "Found title id 0100ABCD00001000, this port needs 0100ABCD00003000.",
     "Pick the folder with " GAME "."},
    {"This is another version", "Found 1.3.0, this build needs 1.4.0.",
     "Update the game on your console, dump it again, and pick that folder."},
    {"Looks like the update without the base game", "The romfs is 2 MB; the base game has about 1.6 GB.",
     "Dump the base game with the update applied, then pick that folder."},
    {"Some files are missing", "exefs/sdk is not there.", "Copy the whole exefs folder again."},
    {"Not enough space", "Needs 1.9 GB on /userdata, 0.6 GB free.", "Free some space, or pick a dump on another drive."},
};
#define NPROBLEM (int)(sizeof problems / sizeof problems[0])

// the picker's folders (made up)
static const char *const top_folders[] = {"Example Game 1.4.0", "example-1.3.0", "other-game", "packaged (nsp)", "update-only",
                                          "half-copied", "not-enough-space"};
#define NTOP 7
#define NFILL 33

static GfxhostScreenItem it[300];
static char lab[300][64], val[300][64];
static const char *body[8], *tail[8];
static char bodybuf[8][256];
static int32_t img_ids[300];   // (HOST_ABI 49: the game folder's row shows DEMO_IMAGE_ID, the demo's own badge)
#define DEMO_IMAGE_ID 1

static void eng_view(GfxhostScreenView *v, GfxhostScreenProgress *g) {
    memset(v, 0, sizeof *v);
    memset(img_ids, 0, sizeof img_ids);
    v->size = sizeof *v, v->page = E.serial, v->cursor = -1, v->images = img_ids;
    int n = 0, nb = 0, nt = 0;
#define ITEM(k, ic, id_, l, vv) (snprintf(lab[n], 64, "%s", l), snprintf(val[n], 64, "%s", vv ? vv : ""), \
    it[n] = (GfxhostScreenItem){k, ic, 0, id_, lab[n], vv ? val[n] : NULL, NULL}, n++)
#define BODY(...) (snprintf(bodybuf[nb], 256, __VA_ARGS__), body[nb] = bodybuf[nb], nb++)
    switch (E.page) {
    case P_WELCOME:
        v->layout = GFXHOST_SCREEN_PANEL, v->title = GAME ": first start";
        BODY("This needs your own copy of the game files. Nothing is uploaded.");
        BODY("Looked in 6 places: no game files yet.");
        ITEM(0, 0, 1, "Find my game files", NULL);
        ITEM(0, 0, 2, "Choose a folder", NULL);
        ITEM(0, 0, 3, "Options", NULL);
        ITEM(0, 0, 4, "Details", NULL);
        ITEM(0, 0, 5, "Quit", NULL);
        break;
    case P_FOUND:
        v->layout = GFXHOST_SCREEN_PANEL, v->title = "Found your game files";
        BODY("%s 1.4.0 in %s.", GAME, E.path[0] ? E.path : "/userdata/roms/switch/Example Game 1.4.0");
        BODY("The files are used where they are. Use them?");
        ITEM(0, 0, 1, "Use these files", NULL);
        ITEM(0, 0, 2, "Choose another folder", NULL);
        ITEM(0, 0, 3, "Back", NULL);
        break;
    case P_ROOTS:
        v->layout = GFXHOST_SCREEN_FULL, v->title = "Where are your game files?";
        BODY("Pick a place to look in. A USB stick plugged in now shows up here.");
        ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 1, "Last used: /userdata/roms/switch", NULL);
        ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 2, "This port's folder", NULL);
        ITEM(2, GFXHOST_SCREEN_ICON_DRIVE, 3, "/userdata/roms", "SHARE");
        ITEM(2, GFXHOST_SCREEN_ICON_USB, 4, "SANDISK", "USB, 58 GB free");
        ITEM(2, GFXHOST_SCREEN_ICON_DRIVE, 5, "/media/BACKUP", "exfat");
        ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 6, "Home", NULL);
        ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 7, "Downloads", NULL);
        if (steam_real[0]) ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 8, "Steam", NULL), it[n - 1].help = steam_real;
        v->footer = "A open  B back  L3+R3 details";
        break;
    case P_PICK:
        v->layout = GFXHOST_SCREEN_FULL, v->title = "Choose the folder with the game files", v->path = E.path;
        v->cursor = E.depth == 0 ? E.pick_cursor : -1;
        ITEM(2, GFXHOST_SCREEN_ICON_UP, 0, "..", NULL);
        if (E.depth == 0) {
            for (int i = 0; i < NTOP; i++) {
                ITEM(2, i == 0 ? GFXHOST_SCREEN_ICON_GAME : GFXHOST_SCREEN_ICON_FOLDER, 10 + i, top_folders[i], i == 0 ? "the game" : NULL);
                if (i == 0) it[n - 1].help = "Found " GAME " 1.4.0 here: X uses this folder.", img_ids[n - 1] = DEMO_IMAGE_ID;
            }
            if (E.hidden) ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 150, ".local", "hidden"), ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 151, ".steam", "hidden");
            for (int i = 0; i < NFILL; i++) { char t[32]; snprintf(t, sizeof t, "roms-folder-%02d", i); ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 100 + i, t, NULL); }
        } else {
            ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 200, "exefs", NULL);
            ITEM(2, GFXHOST_SCREEN_ICON_FOLDER, 201, "romfs", NULL);
            ITEM(3, 0, 202, "(2 folders, 1 file)", NULL);
        }
        v->footer = "A open  X use  Y places  B up  Select hidden";
        break;
    case P_PROBLEM: {
        const Problem *p = &problems[E.problem % NPROBLEM];
        v->layout = GFXHOST_SCREEN_FULL, v->flags = GFXHOST_SCREEN_V_ERROR, v->title = p->title, v->path = E.path;
        BODY("%s", p->cause);
        BODY("%s", p->todo);
        BODY("%s", "");
        BODY("Expected layout:");
        tail[nt++] = "  <folder>/exefs/main, main.npdm, sdk, subsdk*";
        tail[nt++] = "  <folder>/romfs/...   or   <folder>/romfs.bin";
        ITEM(0, 0, 1, "Choose another folder", NULL);
        ITEM(0, 0, 2, "Check again", NULL);
        ITEM(0, 0, 3, "Back", NULL);
        break;
    }
    case P_OPTIONS:
        v->layout = GFXHOST_SCREEN_FULL, v->title = "Options (change later in the menu: L3+R3)";
        BODY("Rows marked # change what gets built: changing them later rebuilds that part.");
        for (int i = 0; i < 4; i++) {
            ITEM(1, 0, 10 + i, opt_label[i], opt_vals[i][E.opt[i]]);
            it[n - 1].help = opt_help[i];
            if (i < 2) it[n - 1].flags = GFXHOST_SCREEN_IF_REBUILD;
        }
        ITEM(3, 0, 0, "", NULL);
        ITEM(0, 0, 1, "Done", NULL);
        break;
    case P_REVIEW: {
        v->layout = GFXHOST_SCREEN_PANEL, v->title = "Ready to set up";
        int left = 1000 - E.permille;
        if (E.permille > 0) BODY("%d%% already done. The rest takes about %d min.", E.permille / 10, 17 * left / 1000 + 1);
        else BODY("This takes about 17 min on this device (first build here: a rough estimate).");
        BODY("Steps: game data, game code, shaders. Disk needed: 1.9 GB.");
        BODY("Build speed: %s (4 jobs).", opt_vals[0][E.opt[0]]);
        ITEM(0, 0, 1, E.permille > 0 ? "Continue" : "Start", NULL);
        ITEM(0, 0, 2, "Options", NULL);
        ITEM(0, 0, 3, "Back", NULL);
        break;
    }
    case P_BUILDING: case P_CANCEL: {
        v->layout = GFXHOST_SCREEN_PANEL;
        int ph = 0, acc = 0;
        while (ph < NPHASE - 1 && E.permille >= acc + phase_weight[ph]) acc += phase_weight[ph], ph++;
        int in = (E.permille - acc) * 1000 / phase_weight[ph];
        static char cnt[64], eta[64];
        if (ph == 1) snprintf(cnt, sizeof cnt, "%d of 312 parts", 312 * (in > 1000 ? 1000 : in) / 1000);
        else if (ph == 0) snprintf(cnt, sizeof cnt, "%d of 1569 MB", 1569 * in / 1000);
        else snprintf(cnt, sizeof cnt, "%d of 2210 shaders", 2210 * in / 1000);
        int left_min = 17 * (1000 - E.permille) / 1000 + 1;
        if (E.permille < 40) snprintf(eta, sizeof eta, "estimating time left");
        else if (left_min <= 1) snprintf(eta, sizeof eta, "less than a minute left");
        else snprintf(eta, sizeof eta, "about %d min left", left_min);
        *g = (GfxhostScreenProgress){.permille = E.permille, .phase = (uint32_t)ph + 1, .n_phases = NPHASE, .phase_label = phase_label[ph],
                                     .count = cnt, .eta = eta, .elapsed_ms = E.build_ms};
        v->progress = g;
        if (E.page == P_CANCEL) {
            v->title = "Stop now?";
            BODY("Finished work is kept: the next start continues from here.");
            ITEM(0, 0, 1, "Yes, stop", NULL);
            ITEM(0, 0, 2, "No, keep going", NULL);
            v->cursor = 1;
        } else {
            v->title = "Setting up " GAME;
            ITEM(0, 0, 1, "Cancel", NULL);
            v->footer = "A cancel  L3+R3 details";
        }
        break;
    }
    case P_RESUME:
        v->layout = GFXHOST_SCREEN_PANEL, v->title = "Setup was interrupted";
        BODY("It stopped at %d%% (step 2 of 3). Continue from there?", E.permille / 10);
        BODY("Continuing on its own in 10 s.");
        ITEM(0, 0, 1, "Continue", NULL);
        ITEM(0, 0, 2, "Start over", NULL);
        ITEM(0, 0, 3, "Quit", NULL);
        break;
    case P_FAILED:
        v->layout = GFXHOST_SCREEN_FULL, v->flags = GFXHOST_SCREEN_V_ERROR, v->title = "Setup failed at step 2 of 3";
        BODY("Recompiling the game code: part main_017 did not compile.");
        BODY("Log: /userdata/roms/ports/example/setup/build.log");
        BODY("Try again, or change the build speed (less memory).");
        tail[nt++] = "main_017.c:88213: error: out of memory";
        tail[nt++] = "zig cc: process killed (signal 9)";
        tail[nt++] = "gamebuild: compile failed (exit 5)";
        ITEM(0, 0, 1, "Try again", NULL);
        ITEM(0, 0, 2, "Change options", NULL);
        ITEM(0, 0, 3, "Details", NULL);
        ITEM(0, 0, 4, "Quit", NULL);
        break;
    case P_DETAILS:
        v->layout = GFXHOST_SCREEN_FULL, v->title = "Details";
        BODY("Game: %s 1.4.0, app 0.2.3 (demo).", GAME);
        BODY("Data folder: /userdata/roms/ports/example");
        BODY("Dump: %s", E.path[0] ? E.path : "(none yet)");
        BODY("Jobs: 4, temperature 61 C, memory free 5.2 GB.");
        tail[nt++] = "[gamebuild] compile main_016.c (2.1 MB) ok 41 s";
        tail[nt++] = "[gamebuild] compile main_017.c (8.4 MB) ...";
        tail[nt++] = "[gamebuild] compile main_018.c (1.9 MB) ok 37 s";
        ITEM(0, 0, 1, "Back", NULL);
        break;
    case P_STARTING:
        v->layout = GFXHOST_SCREEN_PANEL, v->title = "Starting " GAME "...";
        v->footer = "";
        break;
    }
    v->items = it, v->n_items = (uint32_t)n, v->body = body, v->n_body = (uint32_t)nb, v->tail = tail, v->n_tail = (uint32_t)nt;
#undef ITEM
#undef BODY
}

// One event -> the next page. Returns false to quit.
static bool eng_event(const GfxhostScreenOut *o) {
    uint32_t ev = o->event;
    if (ev == GFXHOST_SCREEN_EV_QUIT) { go(P_QUIT); return false; }
    if (ev == GFXHOST_SCREEN_EV_DETAILS && E.page != P_DETAILS) { go(P_DETAILS); return true; }
    switch (E.page) {
    case P_WELCOME:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 1) snprintf(E.path, sizeof E.path, "/userdata/roms/switch/Example Game 1.4.0"), go(P_FOUND);
            else if (o->item == 2) go(P_ROOTS);
            else if (o->item == 3) E.back_page = P_WELCOME, go(P_OPTIONS);
            else if (o->item == 4) go(P_DETAILS);
            else { go(P_QUIT); return false; }
        }
        break;
    case P_FOUND:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 1) E.back_page = P_FOUND, go(P_OPTIONS);
            else if (o->item == 2) go(P_ROOTS);
            else go(P_WELCOME);
        } else if (ev == GFXHOST_SCREEN_EV_BACK) go(P_WELCOME);
        break;
    case P_ROOTS:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            snprintf(E.path, sizeof E.path, "%s", o->item == 8 && steam_real[0] ? steam_real : "/userdata/roms/switch"), E.depth = 0, go(P_PICK);
        }
        else if (ev == GFXHOST_SCREEN_EV_BACK) go(P_WELCOME);
        break;
    case P_PICK: {
        if (E.depth == 0 && ev != GFXHOST_SCREEN_EV_HIDDEN) E.pick_cursor = o->cursor;
        const char *name = o->index > 0 && E.depth == 0 && o->item >= 10 && o->item < 10 + NTOP ? top_folders[o->item - 10]
                      : o->index > 0 && E.depth == 0 && o->item == 150 ? ".local" : o->index > 0 && E.depth == 0 && o->item == 151 ? ".steam" : NULL;
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 0) {
                if (E.depth == 0) go(P_ROOTS);
                else { char *s = strrchr(E.path, '/'); if (s) *s = 0; E.depth--, E.serial++; }
            } else if (E.depth == 0) {
                snprintf(E.path + strlen(E.path), sizeof E.path - strlen(E.path), "/%s", name ? name : "roms-folder");
                E.depth = 1, E.serial++;
            }
        } else if (ev == GFXHOST_SCREEN_EV_X) {
            // the folder under the cursor (or the one shown): a problem page per name, the badge = found
            static const int kind_of[NTOP] = {-1, 3, 2, 1, 4, 5, 6};   // (folder -> problem page; 0: no game files)
            int k = name ? (int)(o->item - 10) : -1;
            if (k == 0) { snprintf(E.path + strlen(E.path), sizeof E.path - strlen(E.path), "/%s", name); go(P_FOUND); }
            else { E.problem = k > 0 ? kind_of[k] : 0; go(P_PROBLEM); }
        } else if (ev == GFXHOST_SCREEN_EV_HIDDEN) E.hidden = !E.hidden, E.pick_cursor = 0, E.serial++;
        else if (ev == GFXHOST_SCREEN_EV_Y) go(P_ROOTS);
        else if (ev == GFXHOST_SCREEN_EV_BACK) {
            if (E.depth == 0) go(P_ROOTS);
            else { char *s = strrchr(E.path, '/'); if (s) *s = 0; E.depth--, E.serial++; }
        }
        break;
    }
    case P_PROBLEM:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 1) go(P_ROOTS);
            else if (o->item == 2) E.serial++;
            else go(P_PICK);
        } else if (ev == GFXHOST_SCREEN_EV_BACK) go(P_PICK);
        break;
    case P_OPTIONS:
        if (ev == GFXHOST_SCREEN_EV_CHANGE && o->item >= 10 && o->item < 14) {
            int i = o->item - 10, k = opt_n(i);
            E.opt[i] = (E.opt[i] + o->delta + k) % k;
        } else if (ev == GFXHOST_SCREEN_EV_ACTIVATE) go(P_REVIEW);
        else if (ev == GFXHOST_SCREEN_EV_BACK) go(E.back_page ? E.back_page : P_WELCOME);
        break;
    case P_REVIEW:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 1) go(P_BUILDING);
            else if (o->item == 2) E.back_page = P_REVIEW, go(P_OPTIONS);
            else go(P_WELCOME);
        } else if (ev == GFXHOST_SCREEN_EV_BACK) go(P_WELCOME);
        break;
    case P_BUILDING:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE || ev == GFXHOST_SCREEN_EV_BACK) go(P_CANCEL);
        break;
    case P_CANCEL:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE && o->item == 1) go(P_REVIEW);
        else if (ev == GFXHOST_SCREEN_EV_ACTIVATE || ev == GFXHOST_SCREEN_EV_BACK) go(P_BUILDING);
        break;
    case P_RESUME:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 1) go(P_BUILDING);
            else if (o->item == 2) E.permille = 0, go(P_REVIEW);
            else { go(P_QUIT); return false; }
        }
        break;
    case P_FAILED:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (o->item == 1) E.fail_build = false, go(P_BUILDING);
            else if (o->item == 2) E.back_page = P_FAILED, go(P_OPTIONS);
            else if (o->item == 3) go(P_DETAILS);
            else { go(P_QUIT); return false; }
        }
        break;
    case P_DETAILS:
        if (ev == GFXHOST_SCREEN_EV_ACTIVATE || ev == GFXHOST_SCREEN_EV_BACK || ev == GFXHOST_SCREEN_EV_DETAILS) go(E.details_from ? E.details_from : P_WELCOME);
        break;
    }
    return true;
}

// the fake build: advances while BUILDING (and under CANCEL? / DETAILS opened from it)
static void eng_tick(int dt_ms, int speed) {
    bool running = E.page == P_BUILDING || E.page == P_CANCEL || (E.page == P_DETAILS && E.details_from == P_BUILDING);
    if (!running) return;
    E.build_ms += (uint64_t)dt_ms * 60;   // (demo time: a minute a second)
    E.permille += speed;
    if (E.fail_build && E.permille >= 520 && E.page == P_BUILDING) { go(P_FAILED); return; }
    if (E.permille >= 1000) { E.permille = 1000; if (E.page == P_BUILDING) go(P_STARTING); }
}

// ---------------------------------------------------------------- the script
// A step: wait `frames` frames, then one input (pad buttons held for one poll, keys, a mouse sweep to a row), and check
// the event it gave; `shot`: a PNG of the page after the step's input settled (6 frames later). `hold`: the pad held
// that many frames (repeat). `jump`: set a page directly (a relaunch, or the build's speed / failure for the demo).
typedef struct {
    int frames;
    uint32_t pad, keys;
    int hold;                  // frames the pad stays held (0: one poll)
    int mouse;                 // 1: sweep to the row with item id `mrow` and click once; 2: twice (double-click); 3: hover only; 4: wheel -1
    int mrow;
    uint32_t expect;           // the event expected from the input (EV_NONE: not checked); 99: the page `expect_page`
    int expect_page;
    const char *shot;
    int jump, speed, fail;
} Step;

#define A GFXHOST_PAD_EAST
#define B GFXHOST_PAD_SOUTH
#define X GFXHOST_PAD_NORTH
#define Y GFXHOST_PAD_WEST
#define DN GFXHOST_PAD_DPAD_DOWN
#define UP GFXHOST_PAD_DPAD_UP
#define RT GFXHOST_PAD_DPAD_RIGHT
#define LT GFXHOST_PAD_DPAD_LEFT
#define L3R3 (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK)
#define EV(e) GFXHOST_SCREEN_EV_##e
static const Step script[] = {
    {.frames = 10, .shot = "welcome", .expect_page = P_WELCOME},
    {.pad = L3R3, .expect = EV(DETAILS), .expect_page = P_DETAILS, .shot = "details"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_WELCOME},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_FOUND, .shot = "found"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_ROOTS, .shot = "roots"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE), .shot = "roots-usb"},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_PICK, .shot = "pick"},
    {.pad = DN, .hold = 30, .expect = EV(MOVE), .shot = "pick-repeat"},          // (held 1 s: repeat, the list scrolls)
    {.pad = GFXHOST_PAD_RSHOULDER, .expect = EV(MOVE), .shot = "pick-pagedown"},
    {.keys = GFXHOST_SCREEN_KEY_HOME, .expect = EV(MOVE)},
    {.mouse = 4, .expect = EV(MOVE)},                                            // (wheel down)
    {.keys = GFXHOST_SCREEN_KEY_HOME, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE), .shot = "pick-badge"},                        // (the game's folder: badge + help line)
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = X, .expect = EV(X), .expect_page = P_PROBLEM, .shot = "problem-version"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_PICK},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = X, .expect = EV(X), .expect_page = P_PROBLEM, .shot = "problem-packaged"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_PICK},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = X, .expect = EV(X), .expect_page = P_PROBLEM, .shot = "problem-space"},
    {.keys = GFXHOST_SCREEN_KEY_BACK, .expect = EV(BACK), .expect_page = P_PICK},
    {.mouse = 1, .mrow = 15, .expect = EV(MOVE), .frames = 15},                  // (one click on a folder: the cursor only)
    {.mouse = 2, .mrow = 15, .expect = EV(ACTIVATE), .shot = "pick-inside"},     // (double-click: open it)
    {.keys = GFXHOST_SCREEN_KEY_BACK, .expect = EV(BACK)},
    {.keys = GFXHOST_SCREEN_KEY_HOME, .expect = EV(MOVE)},                        // (the list back at the top: the game folder shows)
    {.mouse = 3, .mrow = 10, .expect = EV(MOVE)},                                 // (hover the game's folder)
    {.keys = GFXHOST_SCREEN_KEY_X, .expect = EV(X), .expect_page = P_FOUND},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_OPTIONS, .shot = "options"},
    {.pad = RT, .expect = EV(CHANGE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = RT, .expect = EV(CHANGE), .shot = "options-changed"},
    {.mouse = 2, .mrow = 13, .expect = EV(CHANGE)},                               // (clicks on an option row: +1)
    {.keys = GFXHOST_SCREEN_KEY_END, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_REVIEW, .shot = "review"},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_BUILDING, .speed = 4, .shot = "building-start"},
    {.frames = 100, .shot = "building-phase2"},
    {.frames = 11, .shot = "building-idle-frame-b"},                              // (11 frames = 363 ms later: the art's next frame)
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_CANCEL, .shot = "cancel"},
    {.pad = UP, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_REVIEW, .shot = "review-partial"},
    {.jump = P_RESUME, .shot = "resume"},                                         // (as on the next launch)
    {.pad = A, .expect = EV(ACTIVATE), .fail = 1, .speed = 8},
    {.frames = 60, .expect_page = P_FAILED, .shot = "failed"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_DETAILS},
    {.pad = B, .expect = EV(BACK), .expect_page = P_FAILED},
    {.keys = GFXHOST_SCREEN_KEY_HOME, .expect = EV(NONE)},
    {.mouse = 1, .mrow = 1, .expect = EV(ACTIVATE), .expect_page = P_BUILDING, .speed = 12},   // (one click: Try again)
    {.frames = 70, .expect_page = P_STARTING, .shot = "starting"},
    {.pad = GFXHOST_PAD_BACK | GFXHOST_PAD_START, .expect = EV(NONE)},           // (boards: the OS's chord, not ours)
    {.keys = GFXHOST_SCREEN_KEY_QUIT, .expect = EV(QUIT)},
};

// The pad-only script (--pad-only): D-pad, A, B, X, Y, L1/R1, L3+R3, Back+Start. No key, no pointer: every step is checked
// at start-up to have neither. Same pages and states as the full script.
static const Step script_pad[] = {
    {.frames = 10, .shot = "welcome", .expect_page = P_WELCOME},
    {.pad = L3R3, .expect = EV(DETAILS), .expect_page = P_DETAILS, .shot = "details"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_WELCOME},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_FOUND, .shot = "found"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_ROOTS, .shot = "roots"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE), .shot = "roots-usb"},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_PICK, .shot = "pick"},
    {.pad = DN, .hold = 30, .expect = EV(MOVE), .shot = "pick-repeat"},
    {.pad = GFXHOST_PAD_RSHOULDER, .expect = EV(MOVE), .shot = "pick-pagedown"},
    {.pad = GFXHOST_PAD_LSHOULDER, .hold = 60, .expect = EV(MOVE)},               // (L1 held: pages up with repeat, to the top)
    {.pad = GFXHOST_PAD_LSHOULDER, .expect = EV(NONE)},                           // (already at the top: nothing)
    {.pad = DN, .expect = EV(MOVE), .shot = "pick-badge"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = X, .expect = EV(X), .expect_page = P_PROBLEM, .shot = "problem-version"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_PICK},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = X, .expect = EV(X), .expect_page = P_PROBLEM, .shot = "problem-packaged"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_PICK},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = X, .expect = EV(X), .expect_page = P_PROBLEM, .shot = "problem-space"},
    {.pad = B, .expect = EV(BACK), .expect_page = P_PICK},
    {.pad = GFXHOST_PAD_LSHOULDER, .hold = 60, .expect = EV(MOVE)},               // (to the top again)
    {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)},   // (six down: the row with item id 15, a plain folder)
    {.pad = A, .expect = EV(ACTIVATE), .shot = "pick-inside"},                    // (A opens it)
    {.pad = B, .expect = EV(BACK)},                                               // (B goes up)
    {.pad = GFXHOST_PAD_LSHOULDER, .hold = 60, .expect = EV(MOVE)},
    {.pad = GFXHOST_PAD_BACK, .expect = EV(HIDDEN), .expect_page = P_PICK, .shot = "pick-hidden-on"},   // (Select: dot folders listed, cursor to the top)
    {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)},   // (eight down: ".local")
    {.pad = A, .expect = EV(ACTIVATE), .shot = "pick-dotfolder"},                  // (A enters the dot folder)
    {.pad = B, .expect = EV(BACK)},
    {.pad = GFXHOST_PAD_BACK, .expect = EV(HIDDEN), .shot = "pick-hidden-off"},    // (Select again: hidden again)
    {.pad = Y, .expect = EV(Y), .expect_page = P_ROOTS},
    {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE)}, {.pad = DN, .expect = EV(MOVE), .shot = "roots-steam"},   // (seven down: "Steam", the symlink resolved)
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_PICK, .shot = "pick-steam"},
    {.pad = Y, .expect = EV(Y), .expect_page = P_ROOTS, .shot = "roots-from-pick"},   // (Y = places)
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_PICK},
    {.pad = DN, .expect = EV(MOVE)},                                              // (the game's folder)
    {.pad = X, .expect = EV(X), .expect_page = P_FOUND},                          // (X = use this folder)
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_OPTIONS, .shot = "options"},
    {.pad = RT, .expect = EV(CHANGE)},
    {.pad = LT, .expect = EV(CHANGE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = RT, .expect = EV(CHANGE), .shot = "options-changed"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(CHANGE)},                                             // (A on an option row: +1)
    {.pad = GFXHOST_PAD_RSHOULDER, .hold = 20, .expect = EV(MOVE)},               // (R1 held: down to the last row)
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_REVIEW, .shot = "review"},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_BUILDING, .speed = 4, .shot = "building-start"},
    {.frames = 100, .shot = "building-phase2"},
    {.frames = 11, .shot = "building-idle-frame-b"},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_CANCEL, .shot = "cancel"},
    {.pad = UP, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_REVIEW, .shot = "review-partial"},
    {.jump = P_RESUME, .shot = "resume"},
    {.pad = A, .expect = EV(ACTIVATE), .fail = 1, .speed = 8},
    {.frames = 60, .expect_page = P_FAILED, .shot = "failed"},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = DN, .expect = EV(MOVE)},
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_DETAILS},
    {.pad = B, .expect = EV(BACK), .expect_page = P_FAILED},
    {.pad = GFXHOST_PAD_LSHOULDER, .expect = EV(NONE)},                           // (the cursor is on the first row: nothing)
    {.pad = A, .expect = EV(ACTIVATE), .expect_page = P_BUILDING, .speed = 12},   // (Try again)
    {.frames = 70, .expect_page = P_STARTING, .shot = "starting"},
    {.pad = GFXHOST_PAD_BACK | GFXHOST_PAD_START, .expect = EV(QUIT)},            // (desktop: Back+Start quits; boards: the OS's chord)
};
#define NSTEP_FULL (int)(sizeof script / sizeof script[0])
static bool pad_only;
#define NSTEP (pad_only ? (int)(sizeof script_pad / sizeof script_pad[0]) : NSTEP_FULL)

static int fails;
static void check(int step, const char *what, long got, long want) {
    if (got == want) return;
    fprintf(stderr, "DEMO FAIL step %d: %s %ld, want %ld\n", step, what, got, want);
    fails++;
}


// ---------------------------------------------------------------- frames, input, the two loops
static GfxhostInstance *g_inst;
static uint64_t g_last;
static int g_speed = 3, g_nshot;
static GfxhostScreenView g_v;
static GfxhostScreenProgress g_g;
static void show(void) { eng_view(&g_v, &g_g); gfxhost_screen_show(g_inst, &g_v); }
// One frame: the fake build's time, the page, the frame (a PNG when shot), paced to about 30 Hz
static void frame(const char *shot) {
    uint64_t t = now_ns();
    eng_tick((int)((t - g_last) / 1000000ull), g_speed);
    g_last = t;
    show();
    gfxhost_screen_frame(g_inst, shot);
    SDL_Event e;
    while (SDL_PollEvent(&e)) {}
    uint64_t spent = now_ns() - t;
    if (spent < 33000000ull) SDL_Delay((uint32_t)((33000000ull - spent) / 1000000ull));
}
// One poll of input; the event goes to the engine. Returns the event.
static uint32_t input(uint32_t buttons, uint32_t keys, const GfxhostScreenPointer *m) {
    show();
    GfxhostPadState pad = {.size = sizeof pad, .buttons = buttons};
    GfxhostScreenOut o = {.size = sizeof o};
    gfxhost_screen_input(g_inst, &pad, keys, m, &o);
    if (o.event) eng_event(&o);
    return o.event;
}
static void frames(int n, const char *shot, const char *out) {
    for (int i = 0; i < n; i++) {
        char p[1200];
        bool last = i == n - 1 && shot;
        if (last) snprintf(p, sizeof p, "%s/%02d-%s.png", out, g_nshot++, shot);
        input(0, 0, NULL);   // (released)
        frame(last ? p : NULL);
        if (last) fprintf(stderr, "[demo] shot %s\n", p);
    }
}
// Sweep down the window's centre column until the cursor lands on the row with this id; its y (-1: none)
static int find_row(int id) {
    int ww, wh;
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    {   // (park the cursor on the last row first: a cursor already on this row would match with the pointer off the list)
        GfxhostScreenOut ko = {.size = sizeof ko};
        gfxhost_screen_input(g_inst, NULL, GFXHOST_SCREEN_KEY_END, NULL, &ko);
    }
    for (int y = 0; y < wh; y += 3) {
        GfxhostScreenPointer mp = {.size = sizeof mp, .x = ww / 2, .y = y};
        GfxhostScreenOut mo = {.size = sizeof mo};
        gfxhost_screen_input(g_inst, NULL, 0, &mp, &mo);
        if (mo.cursor >= 0 && mo.item == id) return y;
    }
    return -1;
}

static void run_script(GfxhostInstance *inst, const char *out) {
    g_inst = inst, g_last = now_ns();
    frames(10, NULL, out);
    for (int i = 0; i < NSTEP; i++) {
        const Step *s = pad_only ? &script_pad[i] : &script[i];
        if (pad_only && (s->keys || s->mouse)) { fprintf(stderr, "DEMO FAIL step %d: key or pointer step in the pad-only script\n", i); fails++; continue; }
        if (s->jump) { if (s->jump == P_RESUME && !E.permille) E.permille = 430; go(s->jump); }
        if (s->speed) g_speed = s->speed;
        if (s->fail) E.fail_build = true;
        bool has_input = s->pad || s->keys || s->mouse;
        if (has_input) {
            uint32_t got = 0;
            if (s->mouse == 4) {
                GfxhostScreenPointer mw = {.size = sizeof mw, .x = -1, .y = -1, .wheel = -1};
                got = input(0, 0, &mw);
            } else if (s->mouse) {
                int y = find_row(s->mrow);
                if (y < 0) { fprintf(stderr, "DEMO FAIL step %d: no row with id %d under the pointer\n", i, s->mrow); fails++; }
                int ww, wh;
                SDL_GetWindowSizeInPixels(win, &ww, &wh);
                got = GFXHOST_SCREEN_EV_MOVE;
                if (s->mouse == 2) usleep(450000);   // (the earlier click is past the double-click window: two fresh clicks)
                for (int c = 0; c < (s->mouse == 3 ? 0 : s->mouse) && y >= 0; c++) {
                    GfxhostScreenPointer mp = {.size = sizeof mp, .x = ww / 2, .y = y, .buttons = 1};
                    uint64_t tc = now_ns();
                    uint32_t g1 = input(0, 0, &mp);
                    if (nxglue_env_bool(nxglue_getenv("NXGLUE_DEBUG_TEST:demo_clickdbg"), 0)) fprintf(stderr, "[demo] click %d y %d ev %u took %llu us\n", c, y, g1, (unsigned long long)((now_ns() - tc) / 1000));
                    if (g1 && (got == GFXHOST_SCREEN_EV_MOVE || g1 != GFXHOST_SCREEN_EV_MOVE)) got = g1;
                    mp.buttons = 0;
                    input(0, 0, &mp);
                }
            } else {
                got = input(s->pad, s->keys, NULL);
                for (int k = 1; k < s->hold; k++) { input(s->pad, 0, NULL); frame(NULL); }   // (held: the library repeats)
            }
            check(i, "event", (long)got, (long)s->expect);
            if (E.page == P_QUIT) break;
        }
        frames(s->frames ? s->frames : 6, s->shot, out);
        if (s->expect_page) check(i, "page", E.page, s->expect_page);
    }
}

static void interactive_loop(GfxhostInstance *inst) {
    g_inst = inst, g_last = now_ns();
    SDL_Gamepad *pads[8] = {0};
    for (;;) {
        if (E.page == P_STARTING && ++E.start_frames > 45) break;
        uint32_t keys = 0;
        GfxhostPadState pad = {.size = sizeof pad};
        GfxhostScreenPointer m = {.size = sizeof m, .x = -1, .y = -1};
        char *drop = NULL;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) keys |= GFXHOST_SCREEN_KEY_QUIT;
            else if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                for (int i = 0; i < 8; i++) if (!pads[i]) { pads[i] = SDL_OpenGamepad(e.gdevice.which); break; }
            } else if (e.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode k = e.key.key;
                keys |= k == SDLK_UP ? GFXHOST_SCREEN_KEY_UP : k == SDLK_DOWN ? GFXHOST_SCREEN_KEY_DOWN : k == SDLK_LEFT ? GFXHOST_SCREEN_KEY_LEFT
                      : k == SDLK_RIGHT ? GFXHOST_SCREEN_KEY_RIGHT : (k == SDLK_RETURN || k == SDLK_SPACE || k == SDLK_KP_ENTER) ? GFXHOST_SCREEN_KEY_ENTER
                      : (k == SDLK_BACKSPACE || k == SDLK_ESCAPE) ? GFXHOST_SCREEN_KEY_BACK : k == SDLK_HOME ? GFXHOST_SCREEN_KEY_HOME
                      : k == SDLK_END ? GFXHOST_SCREEN_KEY_END : k == SDLK_PAGEUP ? GFXHOST_SCREEN_KEY_PGUP : k == SDLK_PAGEDOWN ? GFXHOST_SCREEN_KEY_PGDN
                      : (k == SDLK_TAB || k == SDLK_F1) ? GFXHOST_SCREEN_KEY_DETAILS : (k == SDLK_INSERT || k == SDLK_F2) ? GFXHOST_SCREEN_KEY_X
                      : k == SDLK_F3 ? GFXHOST_SCREEN_KEY_Y : (k == SDLK_Q && (e.key.mod & SDL_KMOD_CTRL)) ? GFXHOST_SCREEN_KEY_QUIT : 0;
            } else if (e.type == SDL_EVENT_MOUSE_WHEEL) m.wheel += (int)e.wheel.y;
            else if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && !drop) drop = SDL_strdup(e.drop.data);
        }
        // every pad ORed (no binding: any connected pad works, hotplug at once), the keyboard always live
        static const struct { SDL_GamepadButton b; uint32_t bit; } bm[] = {
            {SDL_GAMEPAD_BUTTON_SOUTH, GFXHOST_PAD_SOUTH}, {SDL_GAMEPAD_BUTTON_EAST, GFXHOST_PAD_EAST}, {SDL_GAMEPAD_BUTTON_WEST, GFXHOST_PAD_WEST},
            {SDL_GAMEPAD_BUTTON_NORTH, GFXHOST_PAD_NORTH}, {SDL_GAMEPAD_BUTTON_BACK, GFXHOST_PAD_BACK}, {SDL_GAMEPAD_BUTTON_GUIDE, GFXHOST_PAD_GUIDE},
            {SDL_GAMEPAD_BUTTON_START, GFXHOST_PAD_START}, {SDL_GAMEPAD_BUTTON_LEFT_STICK, GFXHOST_PAD_LSTICK},
            {SDL_GAMEPAD_BUTTON_RIGHT_STICK, GFXHOST_PAD_RSTICK}, {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, GFXHOST_PAD_LSHOULDER},
            {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, GFXHOST_PAD_RSHOULDER}, {SDL_GAMEPAD_BUTTON_DPAD_UP, GFXHOST_PAD_DPAD_UP},
            {SDL_GAMEPAD_BUTTON_DPAD_DOWN, GFXHOST_PAD_DPAD_DOWN}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, GFXHOST_PAD_DPAD_LEFT},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, GFXHOST_PAD_DPAD_RIGHT}};
        for (int i = 0; i < 8; i++) {
            if (!pads[i]) continue;
            if (!SDL_GamepadConnected(pads[i])) { SDL_CloseGamepad(pads[i]); pads[i] = NULL; continue; }
            for (unsigned k = 0; k < sizeof bm / sizeof bm[0]; k++) if (SDL_GetGamepadButton(pads[i], bm[k].b)) pad.buttons |= bm[k].bit;
            int lx = SDL_GetGamepadAxis(pads[i], SDL_GAMEPAD_AXIS_LEFTX), ly = -SDL_GetGamepadAxis(pads[i], SDL_GAMEPAD_AXIS_LEFTY);
            if (abs(lx) > abs(pad.lx)) pad.lx = lx;
            if (abs(ly) > abs(pad.ly)) pad.ly = ly;
        }
        float mx, my;
        SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
        float dens = SDL_GetWindowPixelDensity(win);
        m.x = (int)(mx * dens), m.y = (int)(my * dens);
        m.buttons = (mb & SDL_BUTTON_LMASK ? 1u : 0u) | (mb & SDL_BUTTON_RMASK ? 2u : 0u);
        m.text = drop;
        show();
        GfxhostScreenOut o = {.size = sizeof o};
        gfxhost_screen_input(g_inst, &pad, keys, &m, &o);
        if (drop) SDL_free(drop);
        if (o.event && !eng_event(&o)) break;
        frame(NULL);
    }
}

// ---------------------------------------------------------------- main
static uint8_t *load_png(const char *path, int *w, int *h) {
    SDL_Surface *s = SDL_LoadPNG(path);
    if (!s) return NULL;
    SDL_Surface *c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888);   // (bytes R, G, B, A on little-endian)
    SDL_DestroySurface(s);
    if (!c) return NULL;
    *w = c->w, *h = c->h;
    uint8_t *px = malloc((size_t)c->w * c->h * 4);
    for (int y = 0; y < c->h; y++) memcpy(px + (size_t)y * c->w * 4, (uint8_t *)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
    SDL_DestroySurface(c);
    return px;
}

int main(int argc, char **argv) {
    int W = 1280, H = 720, frame_ms = 350;
    const char *art = NULL, *out = ".";
    GfxhostScreenRect safe = {72, 162, 336, 102};
    int crop0 = 60, crop1 = 420;
    bool interactive = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &W, &H);
        else if (!strcmp(argv[i], "--art") && i + 1 < argc) art = argv[++i];
        else if (!strcmp(argv[i], "--safe") && i + 1 < argc) sscanf(argv[++i], "%d,%d,%d,%d", &safe.x, &safe.y, &safe.w, &safe.h);
        else if (!strcmp(argv[i], "--crop") && i + 1 < argc) sscanf(argv[++i], "%d,%d", &crop0, &crop1);
        else if (!strcmp(argv[i], "--frame-ms") && i + 1 < argc) frame_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--interactive")) interactive = true;
        else if (!strcmp(argv[i], "--pad-only")) pad_only = true;
        else { fprintf(stderr, "usage: see tools/screen-demo/screen_demo.c\n"); return 2; }
    }
    void *heap = mmap(NULL, 16u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = 0x2000000000ull,
                            .reserved_len = 16u << 20, .committed_len = 16u << 20, .host_base = heap};
    GfxhostInstance *inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    if (!SDL_Init(SDL_INIT_VIDEO | (interactive ? SDL_INIT_GAMEPAD : 0))) { fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
    win = SDL_CreateWindow("gfx-host screen demo", W, H, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!win) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    gfxhost__core_window_open(&w_window);
    gfxhost__core_window_ready();

    // the art: <prefix>-f0.png, -f1.png, ...
    uint8_t *frames[GFXHOST_SCREEN_BG_MAX_FRAMES];
    int nf = 0, aw = 0, ah = 0;
    for (; art && nf < (int)GFXHOST_SCREEN_BG_MAX_FRAMES; nf++) {
        char p[1024];
        snprintf(p, sizeof p, "%s-f%d.png", art, nf);
        int fw, fh;
        uint8_t *px = load_png(p, &fw, &fh);
        if (!px) break;
        if (nf && (fw != aw || fh != ah)) { free(px); break; }
        aw = fw, ah = fh, frames[nf] = px;
    }
    if (art && !nf) { fprintf(stderr, "screen demo: no %s-f0.png\n", art); return 1; }
    GfxhostScreenBg bg = {.size = sizeof bg, .w = (uint32_t)aw, .h = (uint32_t)ah, .n_frames = (uint32_t)nf, .frame_ms = (uint32_t)frame_ms,
                          .frames = (const uint8_t *const *)frames, .safe = safe, .crop43_x0 = crop0, .crop43_x1 = crop1};
    GfxhostScreenCfg cfg = {.size = sizeof cfg, .flags = (interactive || pad_only) ? GFXHOST_SCREEN_F_BACK_START_QUITS : 0, .bg = nf ? &bg : NULL};
    if (gfxhost_screen_begin(inst, &cfg) != 0) { fprintf(stderr, "screen demo: begin failed\n"); return 1; }
    for (int i = 0; i < nf; i++) free(frames[i]);   // (copied)
    {   // a row image (HOST_ABI 49): a 64x64 badge drawn here (a ring on a gradient), as a game list's icon would be
        static uint8_t ic[64 * 64 * 4];
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) {
                uint8_t *p = ic + (y * 64 + x) * 4;
                int dx = x - 32, dy = y - 32, d2 = dx * dx + dy * dy;
                bool ring = d2 >= 18 * 18 && d2 < 26 * 26;
                p[0] = ring ? 250 : (uint8_t)(40 + x * 2), p[1] = ring ? 200 : (uint8_t)(60 + y), p[2] = ring ? 60 : 160, p[3] = 255;
            }
        if (gfxhost_screen_image(inst, DEMO_IMAGE_ID, ic, 64, 64, 64 * 4) != 0) { fprintf(stderr, "screen demo: image failed\n"); return 1; }
    }

    make_fake_home();
    go(P_WELCOME);
    if (interactive) interactive_loop(inst);
    else run_script(inst, out);
    gfxhost_screen_end(inst);
    if (!interactive) {
        if (fails) fprintf(stderr, "DEMO FAIL (%d)\n", fails);
        else fprintf(stderr, "DEMO OK (%d steps, %d shots)\n", NSTEP, g_nshot);
    }
    fflush(stderr);
    _exit(fails ? 1 : 0);
}
