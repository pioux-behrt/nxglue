// The setup screen (include/gfxhost_setup.h, src/nvn/setup_core.c + setup.c): states from checks, input to actions,
// the text (fits 720p), the test script, and the run loop against a fake port (no window: the frame is a stub here).
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include "gfxhost_setup.h"
#include "setup_core.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)   // (stdout: the run loop's log lines go to stderr, quiet unless SETUP_TEST_LOG=1)

// ---- the frame stub (device.c's in the library): keeps the last screen's text
static char g_screen[SETUP_ROWS * (SETUP_COLS + 2)];
// per-run scratch dir (mkdtemp under $TMPDIR, removed at exit): two runs on one box never share a path
static char g_dir[512], g_log[560];
static void rm_dir(void) { if (g_log[0]) remove(g_log); if (g_dir[0]) rmdir(g_dir); }
static void make_dir(void) {
    const char *t = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/t_core_setup.XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(g_dir)) { perror("mkdtemp"); exit(2); }
    snprintf(g_log, sizeof g_log, "%s/nonexistent-setup-test.log", g_dir);
    atexit(rm_dir);
}
static int g_frames;
bool gfxhost__setup_frame(const char *const *rows, int nrows, int ncols, int highlight, const char *shot) {
    (void)ncols, (void)highlight, (void)shot;
    g_screen[0] = 0;
    for (int r = 0; r < nrows; r++) strcat(g_screen, rows[r]), strcat(g_screen, "\n");
    g_frames++;
    return true;
}

static bool has(const SetupText *t, const char *s) {
    for (int r = 0; r < t->nrows; r++) if (strstr(t->rows[r], s)) return true;
    return false;
}
static void fits_720p(const SetupText *t) {
    CHECK(t->nrows > 0 && t->nrows <= SETUP_ROWS);
    for (int r = 0; r < t->nrows; r++) CHECK((int)strlen(t->rows[r]) <= SETUP_COLS);
    CHECK(t->ncols <= SETUP_COLS);
    CHECK(t->nrows * 9 * 2 <= 720 && t->ncols * 8 * 2 <= 1280);   // (the menu's scale at 720p: 2)
}

// ---- a fake port
typedef struct {
    int checks, opens, polls, builds;
    GfxhostSetupCheck seq[8];   // what the n-th check finds (the last one repeats)
    int nseq;
    uint32_t keys_at[64];       // poll n: these keys
    uint32_t pad_at[64];
    int close_at;               // poll n: the window closes (0: never)
    uint32_t build_rc[4];       // the n-th build's result
    uint32_t states[32];
    int nstates;
} Fake;
static void f_check(void *ctx, GfxhostSetupCheck *out) {
    Fake *f = ctx;
    CHECK(out->size == sizeof *out);
    int i = f->checks < f->nseq ? f->checks : f->nseq - 1;
    *out = f->seq[i];
    out->size = sizeof *out;
    f->checks++;
}
static uint32_t f_build(void *ctx, const GfxhostSetupBuildIo *io, char *why, size_t n) {
    Fake *f = ctx;
    int i = f->builds++;
    io->progress(io, 3, 10, -1, "Recompiling the game code...");
    struct timespec ts = {0, 150 * 1000000};
    nanosleep(&ts, NULL);   // (the screen draws the progress meanwhile)
    if (f->build_rc[i]) snprintf(why, n, "the compiler stopped: out of memory");
    return f->build_rc[i];
}
static void f_open(void *ctx) { ((Fake *)ctx)->opens++; }
static void f_poll(void *ctx, GfxhostSetupInput *in) {
    Fake *f = ctx;
    CHECK(in->size == sizeof *in);
    int p = f->polls++;
    if (p < 64) in->keys = f->keys_at[p], in->pad.buttons = f->pad_at[p];
    if (f->close_at && p >= f->close_at) in->closed = 1;
}
static void f_state(void *ctx, uint32_t st) { Fake *f = ctx; if (f->nstates < 32) f->states[f->nstates++] = st; }

static GfxhostSetupPort port_of(Fake *f, bool build) {
    static const char *layout[] = {"exefs/   main, main.npdm, sdk, subsdk*", "romfs/   the game's files (or romfs.bin)", NULL};
    GfxhostSetupPort p = {.size = sizeof p, .game = "Test Game", .title_id = "0100000000ABC000", .version = "1.2.0",
                          .romfs_bytes = 3075188409ull, .data_dir = "/userdata/roms/ports/testgame/extracted",
                          .log_path = g_log, .ctx = f, .check = f_check,
                          .build = build ? f_build : NULL, .open_window = f_open, .poll = f_poll, .on_state = f_state,
                          .flags = GFXHOST_SETUP_F_NO_RESCAN};
    memcpy(p.layout, layout, sizeof layout);
    return p;
}
static const GfxhostSetupCheck OK = {0};
static const GfxhostSetupCheck EMPTY = {.dump = GFXHOST_SETUP_DUMP_NO_EXEFS | GFXHOST_SETUP_DUMP_NO_ROMFS};
static const GfxhostSetupCheck NOCODE = {.code = GFXHOST_SETUP_CODE_MISSING};
static const GfxhostSetupCheck STALE = {.code = GFXHOST_SETUP_CODE_STALE};

static void t_classify(void) {
    GfxhostSetupCheck k = {0};
    CHECK(setup_core_classify(true, &k) == GFXHOST_SETUP_READY);
    k.code = GFXHOST_SETUP_CODE_STALE;
    CHECK(setup_core_classify(true, &k) == GFXHOST_SETUP_NEED_BUILD);
    CHECK(setup_core_classify(false, &k) == GFXHOST_SETUP_NO_BUILDER);
    k.dump = GFXHOST_SETUP_DUMP_ROMFS_SMALL;   // (a dump problem first: no build from a half dump)
    CHECK(setup_core_classify(true, &k) == GFXHOST_SETUP_MISSING);
    CHECK(!strcmp(setup_core_state_name(GFXHOST_SETUP_NEED_BUILD), "need-build"));
    CHECK(!strcmp(setup_core_state_name(99), "?"));
}

static void t_text(void) {
    Fake f = {0};
    GfxhostSetupPort p = port_of(&f, true);
    SetupCore c;
    setup_core_init(&c, &p);
    SetupText t;
    // (a) empty
    c.check = EMPTY;
    setup_core_enter(&c, GFXHOST_SETUP_MISSING);
    setup_core_text(&c, &t);
    fits_720p(&t);
    CHECK(has(&t, "Test Game: setup"));
    CHECK(has(&t, "No game files were found."));
    CHECK(has(&t, "the exefs/ folder") && has(&t, "romfs/ folder"));
    CHECK(has(&t, "/userdata/roms/ports/testgame/extracted"));
    CHECK(has(&t, "title 0100000000ABC000, version 1.2.0"));
    CHECK(has(&t, "romfs about 3.1 GB"));
    CHECK(has(&t, "exefs/   main"));
    CHECK(t.highlight >= 0 && strstr(t.rows[t.highlight], "> Check again"));
    // (a) partial: wrong version, small romfs, the port's note
    c.check = (GfxhostSetupCheck){.dump = GFXHOST_SETUP_DUMP_VERSION | GFXHOST_SETUP_DUMP_ROMFS_SMALL | GFXHOST_SETUP_DUMP_EXEFS_PART,
                                  .romfs_bytes = 1200000000ull};
    snprintf(c.check.version, sizeof c.check.version, "1.0.0");
    snprintf(c.check.note, sizeof c.check.note, "exefs/sdk is missing");
    setup_core_text(&c, &t);
    fits_720p(&t);
    CHECK(has(&t, "incomplete or not the right ones"));
    CHECK(has(&t, "another version of the game: 1.0.0"));
    CHECK(has(&t, "romfs is only 1.2 GB"));
    CHECK(has(&t, "exefs/sdk is missing"));
    // (b) building
    setup_core_enter(&c, GFXHOST_SETUP_BUILDING);
    c.done = 3, c.total = 10, c.build_ms = 83000;
    snprintf(c.step, sizeof c.step, "Recompiling the game code...");
    snprintf(c.tail, sizeof c.tail, "[gamebuild] cc main_042.c");
    setup_core_text(&c, &t);
    fits_720p(&t);
    CHECK(has(&t, "Building game code... 3/10"));
    CHECK(has(&t, " 30%"));
    CHECK(has(&t, "Elapsed 1:23"));
    CHECK(has(&t, "Log: [gamebuild] cc main_042.c"));
    CHECK(t.highlight == -1 && has(&t, "Back+Start or Esc: quit"));
    c.permille = 455;   // (the hook's own fraction for the bar)
    setup_core_text(&c, &t);
    CHECK(has(&t, "3/10") && has(&t, " 45%") && has(&t, "[##################------"));
    c.total = 0, c.permille = -1, c.tail[0] = 0;   // (no count, no bar)
    setup_core_text(&c, &t);
    CHECK(has(&t, "Building game code...") && !has(&t, "["));
    // (c) failed
    setup_core_enter(&c, GFXHOST_SETUP_FAILED);
    snprintf(c.why, sizeof c.why, "the compiler stopped: out of memory");
    setup_core_text(&c, &t);
    fits_720p(&t);
    CHECK(has(&t, "Building the game code failed:"));
    CHECK(has(&t, "out of memory"));
    CHECK(has(&t, g_log));
    CHECK(t.highlight >= 0 && strstr(t.rows[t.highlight], "Try the build again"));
    // no builder
    c.check = STALE;
    setup_core_enter(&c, GFXHOST_SETUP_NO_BUILDER);
    setup_core_text(&c, &t);
    fits_720p(&t);
    CHECK(has(&t, "was built for another version"));
    // the paths view: a long path whole
    char longp[300];
    snprintf(longp, sizeof longp, "/media/SHARE/a-very-long-folder-name-for-testing/another-long-part-of-the-path/roms/ports/testgame/extracted");
    snprintf(c.data_dir, sizeof c.data_dir, "%s", longp);
    c.paths = true;
    setup_core_text(&c, &t);
    fits_720p(&t);
    CHECK(has(&t, "folder paths"));
    char joined[600] = "";
    int in_dir = 0;
    for (int r = 0; r < t.nrows; r++) {
        if (!strcmp(t.rows[r], "Log:")) in_dir = 0;
        if (in_dir) strcat(joined, t.rows[r] + 2);
        if (!strcmp(t.rows[r], "Game files go in:")) in_dir = 1;
    }
    CHECK(strstr(joined, longp) != NULL);
}

static void t_wrap(void) {
    char l[8][SETUP_COLS + 1];
    int n = setup_core_wrap("/aaaa/bbbb/cccc/dddd", 11, l, 8);
    CHECK(n == 2 && !strcmp(l[0], "/aaaa/bbbb/") && !strcmp(l[1], "cccc/dddd"));
    n = setup_core_wrap("abcdefghijklmnop", 5, l, 8);   // (no break: hard)
    CHECK(n == 4 && !strcmp(l[0], "abcde") && !strcmp(l[3], "p"));
    n = setup_core_wrap("one two three", 8, l, 1);       // (at most max)
    CHECK(n == 1 && !strcmp(l[0], "one two "));
    CHECK(setup_core_wrap("", 10, l, 8) == 0);
    char g[32];
    setup_core_gb(3075188409ull, g, sizeof g);
    CHECK(!strcmp(g, "3.1 GB"));
    setup_core_gb(0, g, sizeof g);
    CHECK(!strcmp(g, "0.0 GB"));
    setup_core_gb(1000000, g, sizeof g);
    CHECK(!strcmp(g, "1 MB"));
    setup_core_gb(120400000, g, sizeof g);
    CHECK(!strcmp(g, "120 MB"));
    setup_core_gb(1, g, sizeof g);
    CHECK(!strcmp(g, "1 MB"));
}

static void t_input(void) {
    Fake f = {0};
    GfxhostSetupPort p = port_of(&f, true);
    SetupCore c;
    setup_core_init(&c, &p);
    c.check = EMPTY;
    setup_core_enter(&c, GFXHOST_SETUP_MISSING);
    CHECK(setup_core_input(&c, GFXHOST_PAD_EAST, 0, 0) == SETUP_ACT_RETRY);   // (cursor 0: Check again)
    CHECK(setup_core_input(&c, GFXHOST_PAD_EAST, 0, 0) == SETUP_ACT_NONE);    // (held: once)
    CHECK(setup_core_input(&c, 0, 0, 0) == SETUP_ACT_NONE);
    setup_core_input(&c, GFXHOST_PAD_DPAD_DOWN, 0, 0);
    CHECK(c.cursor == 1);
    setup_core_input(&c, 0, 0, 0);
    setup_core_input(&c, GFXHOST_PAD_DPAD_DOWN, 0, 0);
    setup_core_input(&c, 0, 0, 0);
    setup_core_input(&c, GFXHOST_PAD_DPAD_DOWN, 0, 0);   // (stays on the last)
    CHECK(c.cursor == 2);
    CHECK(setup_core_input(&c, GFXHOST_PAD_DPAD_DOWN | GFXHOST_PAD_EAST, 0, 0) == SETUP_ACT_QUIT);
    setup_core_input(&c, 0, 0, 0);
    setup_core_input(&c, 0, 30000, 0);   // (stick up, y up: the row above)
    CHECK(c.cursor == 1);
    setup_core_input(&c, 0, 30000, 0);   // (held: once)
    CHECK(c.cursor == 1);
    CHECK(setup_core_input(&c, 0, 0, 0) == SETUP_ACT_NONE);
    CHECK(setup_core_input(&c, GFXHOST_PAD_EAST, 0, 0) == SETUP_ACT_PATHS && c.paths);   // (Show the full folder paths)
    CHECK(setup_core_input(&c, GFXHOST_PAD_SOUTH, 0, 0) == SETUP_ACT_PATHS && !c.paths); // (B: back)
    setup_core_input(&c, 0, 0, 0);
    CHECK(setup_core_input(&c, GFXHOST_PAD_LSTICK, 0, 0) == SETUP_ACT_NONE);
    CHECK(setup_core_input(&c, GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK, 0, 0) == SETUP_ACT_PATHS && c.paths);  // (L3+R3)
    CHECK(setup_core_input(&c, GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK, 0, 0) == SETUP_ACT_NONE && c.paths);  // (held)
    setup_core_input(&c, 0, 0, 0);
    CHECK(setup_core_input(&c, GFXHOST_PAD_GUIDE, 0, 0) == SETUP_ACT_PATHS && !c.paths);   // (Guide too)
    setup_core_input(&c, 0, 0, 0);
    CHECK(setup_core_input(&c, GFXHOST_PAD_BACK, 0, 0) == SETUP_ACT_NONE);
    CHECK(setup_core_input(&c, GFXHOST_PAD_BACK | GFXHOST_PAD_START, 0, 0) == SETUP_ACT_QUIT);   // (Back + Start)
    setup_core_input(&c, 0, 0, 0);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_RETRY) == SETUP_ACT_RETRY);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_PATH) == SETUP_ACT_PATHS && c.paths);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_BACK) == SETUP_ACT_PATHS && !c.paths);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_DOWN) == SETUP_ACT_NONE && c.cursor == 1);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_UP) == SETUP_ACT_NONE && c.cursor == 0);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_SELECT) == SETUP_ACT_RETRY);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_QUIT) == SETUP_ACT_QUIT);
    // building: only Quit; retry does nothing
    setup_core_enter(&c, GFXHOST_SETUP_BUILDING);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_RETRY) == SETUP_ACT_NONE);
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_DOWN) == SETUP_ACT_NONE && c.cursor == 0);
    CHECK(setup_core_input(&c, GFXHOST_PAD_EAST, 0, 0) == SETUP_ACT_NONE);   // (A does not stop a build)
    CHECK(setup_core_input(&c, 0, 0, GFXHOST_SETUP_KEY_SELECT) == SETUP_ACT_NONE);
    CHECK(setup_core_input(&c, GFXHOST_PAD_BACK | GFXHOST_PAD_START, 0, 0) == SETUP_ACT_QUIT);
}

static void t_script(void) {
    SetupScriptStep s[SETUP_SCRIPT_MAX];
    CHECK(setup_script_parse(NULL, s, SETUP_SCRIPT_MAX) == 0);
    CHECK(setup_script_parse("", s, SETUP_SCRIPT_MAX) == 0);
    CHECK(setup_script_parse("1500:retry,3000:paths, 4000:a,5000:quit", s, SETUP_SCRIPT_MAX) == 4);
    CHECK(s[0].ms == 1500 && s[0].keys == GFXHOST_SETUP_KEY_RETRY && !s[0].buttons);
    CHECK(s[2].ms == 4000 && s[2].buttons == GFXHOST_PAD_EAST);
    CHECK(s[3].keys == GFXHOST_SETUP_KEY_QUIT);
    CHECK(setup_script_parse("100:l3r3", s, SETUP_SCRIPT_MAX) == 1 && s[0].buttons == (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK));
    CHECK(setup_script_parse("100:jump", s, SETUP_SCRIPT_MAX) == -1);
    CHECK(setup_script_parse("quit", s, SETUP_SCRIPT_MAX) == -1);
    CHECK(setup_script_parse("200:quit,100:retry", s, SETUP_SCRIPT_MAX) == -1);   // (out of order)
    CHECK(setup_script_parse("1:quit,2:quit", s, 1) == -1);                        // (too many)
}

// ---- the run loop
static void t_run(void) {
    // (d) ready: no window, no poll, no screen
    {
        Fake f = {.nseq = 1, .seq = {OK}};
        GfxhostSetupPort p = port_of(&f, true);
        g_frames = 0;
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_READY);
        CHECK(f.opens == 0 && f.polls == 0 && g_frames == 0 && f.nstates == 0 && f.checks == 1);
        CHECK(gfxhost_setup_check(NULL, &p, NULL) == GFXHOST_SETUP_READY);
    }
    // (a) missing, then quit
    {
        Fake f = {.nseq = 1, .seq = {EMPTY}};
        f.keys_at[3] = GFXHOST_SETUP_KEY_QUIT;
        GfxhostSetupPort p = port_of(&f, true);
        GfxhostSetupCheck k;
        CHECK(gfxhost_setup_check(NULL, &p, &k) == GFXHOST_SETUP_MISSING && k.dump == EMPTY.dump);
        f.checks = 0;
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_QUIT);
        CHECK(f.opens == 1 && f.polls == 4 && g_frames >= 3);
        CHECK(f.nstates == 2 && f.states[0] == GFXHOST_SETUP_MISSING && f.states[1] == GFXHOST_SETUP_QUIT);
        CHECK(strstr(g_screen, "No game files were found.") != NULL);
    }
    // (a) missing, the player copies the files, Check again: ready (the game starts in the open window)
    {
        Fake f = {.nseq = 2, .seq = {EMPTY, OK}};
        f.pad_at[2] = GFXHOST_PAD_EAST;
        GfxhostSetupPort p = port_of(&f, true);
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_READY);
        CHECK(f.opens == 1 && f.checks == 2 && f.states[f.nstates - 1] == GFXHOST_SETUP_READY);
    }
    // (b) the dump there, no game code: the build runs, the screen shows its progress, then ready
    {
        Fake f = {.nseq = 2, .seq = {NOCODE, OK}};
        GfxhostSetupPort p = port_of(&f, true);
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_READY);
        CHECK(f.builds == 1 && f.opens == 1);
        CHECK(f.nstates == 3 && f.states[0] == GFXHOST_SETUP_NEED_BUILD && f.states[1] == GFXHOST_SETUP_BUILDING &&
              f.states[2] == GFXHOST_SETUP_READY);
        CHECK(strstr(g_screen, "Building game code... 3/10") != NULL);
        CHECK(strstr(g_screen, "Recompiling the game code...") != NULL);
    }
    // (c) the build fails: the error screen; Try again builds again and passes
    {
        Fake f = {.nseq = 3, .seq = {STALE, STALE, OK}, .build_rc = {1, 0}};
        GfxhostSetupPort p = port_of(&f, true);
        for (int i = 20; i < 64; i++) f.keys_at[i] = i == 40 ? GFXHOST_SETUP_KEY_RETRY : 0;
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_READY);
        CHECK(f.builds == 2);
        int failed = 0;
        for (int i = 0; i < f.nstates; i++) failed += f.states[i] == GFXHOST_SETUP_FAILED;
        CHECK(failed == 1);
    }
    // (c) the build fails, the player quits on the error screen; the text names the reason and the log; the log's
    // last line shown is the build's, not the screen's own "[setup]" lines
    {
        FILE *lf = fopen(g_log, "w");
        if (lf) fputs("[gamebuild] compiling main_007.c failed (exit 1): error: out of memory\n[setup] screen: failed\n", lf), fclose(lf);
        Fake f = {.nseq = 1, .seq = {STALE}, .build_rc = {1}};
        f.keys_at[40] = GFXHOST_SETUP_KEY_QUIT;
        GfxhostSetupPort p = port_of(&f, true);
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_QUIT);
        CHECK(strstr(g_screen, "Building the game code failed:") && strstr(g_screen, "out of memory") &&
              strstr(g_screen, g_log));
        CHECK(strstr(g_screen, "compiling main_007.c failed") && !strstr(g_screen, "[setup]"));
        remove(g_log);
    }
    // a build that passes while the check still says stale: the error screen, never a build loop
    {
        Fake f = {.nseq = 1, .seq = {STALE}};
        f.keys_at[40] = GFXHOST_SETUP_KEY_QUIT;
        GfxhostSetupPort p = port_of(&f, true);
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_QUIT);
        CHECK(f.builds == 1 && strstr(g_screen, "still missing"));
    }
    // no build hook: NO_BUILDER; the window closes
    {
        Fake f = {.nseq = 1, .seq = {NOCODE}, .close_at = 5};
        GfxhostSetupPort p = port_of(&f, false);
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_QUIT);
        CHECK(f.states[0] == GFXHOST_SETUP_NO_BUILDER && f.builds == 0);
        CHECK(strstr(g_screen, "cannot build it") != NULL);
    }
    // a port without the required callbacks: QUIT, nothing called
    {
        Fake f = {.nseq = 1, .seq = {EMPTY}};
        GfxhostSetupPort p = port_of(&f, true);
        p.poll = NULL;
        CHECK(gfxhost_setup_run(NULL, &p) == GFXHOST_SETUP_QUIT && f.checks == 0);
        p.size = 8;
        CHECK(gfxhost_setup_check(NULL, &p, NULL) == GFXHOST_SETUP_QUIT);
    }
}

int main(void) {
    make_dir();
    t_classify();
    t_text();
    t_wrap();
    t_input();
    t_script();
    int saved = -1;
    if (!getenv("SETUP_TEST_LOG")) {
        fflush(stderr);
        saved = dup(2);
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) dup2(nul, 2), close(nul);
    }
    t_run();
    if (saved >= 0) fflush(stderr), dup2(saved, 2), close(saved);
    if (fails) { printf("t_core_setup: %d failures\n", fails); return 1; }
    printf("t_core_setup: ok\n");
    return 0;
}
