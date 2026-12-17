// G0: the setup binder (nxglue_setup.h) against the real sys-host and gfx-host headers, with the module calls it
// makes stubbed here (no module is linked: CONTRACTS 1): its settings list, the view copy and one run of the loop.
// SPDX-License-Identifier: MIT
#include "tu.h"
#include "nxglue_setup.h"
#include <sys/stat.h>
#include <unistd.h>

// ---- stubs
static int n_open, n_close, n_tick, n_input, n_begin, n_show, n_frame, n_end, n_sinput, n_free, music_cb, music_last = -1;
static int boot_after = 6, y_at = 2, act_at = 3, quit_tick;
static SyshostSetupNav nav_last;
static GfxhostScreenView shown;
static char shown_footer[160];
static SyshostSetup *const fake_s = (SyshostSetup *)(uintptr_t)0x5e7;
static struct GfxhostInstance *const fake_inst = (struct GfxhostInstance *)(uintptr_t)0x2b0;
int syshost_setup_open(const SyshostSetupPort *p, const SyshostSetupCfg *c, SyshostSetup **out) { (void)p, (void)c; n_open++; *out = fake_s; return 0; }
int syshost_setup_input(SyshostSetup *s, const SyshostSetupNav *nav) { CHECK(s == fake_s); n_input++; nav_last = *nav; return 0; }
uint32_t syshost_setup_tick(SyshostSetup *s, uint64_t now, SyshostSetupView *v) {
    (void)now;
    CHECK(s == fake_s && v->size == sizeof *v);
    n_tick++;
    v->page = SYSHOST_SETUP_PG_WELCOME, v->seq = 1, v->n_rows = 4, v->row_first = 0, v->cursor = 0;
    for (int i = 0; i < 4; i++) snprintf(v->rows[i].text, sizeof v->rows[i].text, "row %d", i), v->rows[i].icon = SYSHOST_SETUP_ICON_ACTION;
    snprintf(v->footer, sizeof v->footer, "A: select");
    if (quit_tick && n_tick >= quit_tick) return SYSHOST_SETUP_T_QUIT;
    return n_tick >= boot_after ? SYSHOST_SETUP_T_BOOT : SYSHOST_SETUP_T_RUN;
}
void syshost_setup_close(SyshostSetup *s) { CHECK(s == fake_s); n_close++; }
// (nxglue_setup_boot: the check says READY after check_ready_at calls; the port it was given is kept for the checks)
static int n_check, check_ready_at = 1;
static SyshostSetupPort seen_port;
int syshost_setup_check(const SyshostSetupPort *p, SyshostSetupReport *r) {
    CHECK(r->size == sizeof *r);
    seen_port = *p;
    n_check++;
    r->state = n_check >= check_ready_at ? SYSHOST_SETUP_READY : SYSHOST_SETUP_NEED_SETUP;
    snprintf(r->dump_dir, sizeof r->dump_dir, "/games/dump");
    snprintf(r->why, sizeof r->why, "%s", r->state ? "no dump" : "ready");
    return 0;
}
// (H8: the problem page's text; explain_pr says what the folder has)
static int n_explain, explain_pr = SYSHOST_SETUP_PR_NOT_FOUND;
int syshost_setup_explain(const SyshostSetupPort *p, const char *d, SyshostSetupView *v) {
    CHECK(p && v && v->size == sizeof *v);
    n_explain++;
    memset(v, 0, sizeof *v);
    v->size = sizeof *v;
    if (explain_pr) {
        snprintf(v->title, sizeof v->title, "No game files here");
        snprintf(v->body[0], sizeof v->body[0], "%s", d ? d : "(no folder chosen)");
        snprintf(v->body[1], sizeof v->body[1], "Choose the folder that holds exefs/ (main, main.npdm) and romfs/.");
        v->n_body = 2, v->page = SYSHOST_SETUP_PG_PROBLEM, v->problem = (uint32_t)explain_pr;
    } else v->page = SYSHOST_SETUP_PG_DONE;
    return explain_pr;
}
int syshost_setup_art(SyshostSetupArt *out) { (void)out; return SYSHOST_SETUP_E_FAILED; }   // (plain background)
int syshost_setup_music(SyshostSetupMusic *out) { (void)out; return SYSHOST_SETUP_E_FAILED; }
void syshost_setup_assets_free(void) { n_free++; }
uint32_t gfxhost_screen_begin(struct GfxhostInstance *i, const GfxhostScreenCfg *c) { CHECK(i == fake_inst && c->size == sizeof *c && !c->bg); n_begin++; return 0; }
uint32_t gfxhost_screen_show(struct GfxhostInstance *i, const GfxhostScreenView *v) {
    CHECK(i == fake_inst);
    n_show++;
    shown = *v;
    snprintf(shown_footer, sizeof shown_footer, "%s", v->footer ? v->footer : "");
    return 0;
}
uint32_t gfxhost_screen_input(struct GfxhostInstance *i, const GfxhostPadState *pad, uint32_t keys, const GfxhostScreenPointer *m, GfxhostScreenOut *out) {
    (void)pad, (void)keys, (void)m;
    CHECK(i == fake_inst && out->size == sizeof *out);
    n_sinput++;
    out->event = GFXHOST_SCREEN_EV_NONE, out->item = -1;
    if (n_sinput == y_at) out->event = GFXHOST_SCREEN_EV_Y;
    if (n_sinput == act_at) out->event = GFXHOST_SCREEN_EV_ACTIVATE, out->item = 3, out->index = 3;
    return 0;
}
uint32_t gfxhost_screen_frame(struct GfxhostInstance *i, const char *shot) { (void)shot; CHECK(i == fake_inst); n_frame++; return 0; }
uint32_t gfxhost_screen_end(struct GfxhostInstance *i) { CHECK(i == fake_inst); n_end++; return 0; }
// (the AAA loading loop: the screen's stream call and sys-host's loop player)
static int n_stream, n_stream_null, n_lopen, n_lframe, n_lclose, lopen_rc, lframe_fail_at;
static uint64_t stream_last_seq;
static char g_open_path[1200];   // (the path the loop player was asked to open)
static int stream_seq_ok = 1;
static SyshostMovieLoop *const fake_loop = (SyshostMovieLoop *)(uintptr_t)0x100b;
uint32_t gfxhost_screen_bg_stream(struct GfxhostInstance *i, const uint8_t *px, uint32_t w, uint32_t h, uint32_t stride, uint64_t seq) {
    CHECK(i == fake_inst);
    if (!px) { n_stream_null++; return 0; }
    CHECK(w == 16 && h == 9 && stride == 64);
    if (seq <= stream_last_seq) stream_seq_ok = 0;
    stream_last_seq = seq;
    n_stream++;
    return 0;
}
int syshost_movie_loop_open(const char *path, uint32_t mw, uint32_t mh, SyshostMovieLoop **out) {
    (void)mw, (void)mh;
    CHECK(path && strstr(path, "themes/aaa/loading-loop.webm") && out);
    snprintf(g_open_path, sizeof g_open_path, "%s", path);
    n_lopen++;
    *out = lopen_rc ? NULL : fake_loop;
    return lopen_rc;
}
int syshost_movie_loop_frame(SyshostMovieLoop *l, const uint8_t **px, uint32_t *w, uint32_t *h, uint32_t *stride, uint64_t *seq) {
    static uint8_t pic[64 * 9];
    CHECK(l == fake_loop);
    n_lframe++;
    if (lframe_fail_at && n_lframe >= lframe_fail_at) return SYSHOST_MOVIE_LOOP_E_DECODER;
    *px = pic, *w = 16, *h = 9, *stride = 64, *seq = (uint64_t)(n_lframe + 1) / 2;   // (a new frame every other tick)
    return (n_lframe & 1) ? 1 : 0;
}
void syshost_movie_loop_close(SyshostMovieLoop *l) { CHECK(l == fake_loop); n_lclose++; }
// the movie transcode (sys-host 4.14.2), stubbed: the binder's phase calls these
static int n_tc_plan, n_tc_run, tc_plan_rc, tc_run_rc;
static char tc_romfs[600], tc_out[600], tc_use[600];
int syshost_movie_transcode_plan(const SyshostMovieTranscode *t, char *why, size_t n) {
    CHECK(t && t->size == sizeof *t && t->romfs_dir && t->out_dir);
    snprintf(tc_romfs, sizeof tc_romfs, "%s", t->romfs_dir), snprintf(tc_out, sizeof tc_out, "%s", t->out_dir);
    if (n) snprintf(why, n, "stub");
    n_tc_plan++;
    return tc_plan_rc;
}
int syshost_movie_transcode_run(const SyshostMovieTranscode *t, char *why, size_t n) {
    CHECK(t && t->progress && t->cancelled && t->log && t->user);
    t->progress(t->user, 1, 2, "a.mp4");
    (void)why, (void)n;
    n_tc_run++;
    return tc_run_rc;
}
void syshost_movie_transcode_use(const char *dir) { snprintf(tc_use, sizeof tc_use, "%s", dir ? dir : ""); }
// the graphics phase's gfx-host calls (gfxhost_prepare.h), stubbed
static uint32_t gp_needed_rc, gp_run_rc;
static int n_gp_run;
static char gp_romfs[600];
static int gp_cancel;
uint32_t gfxhost_prepare_needed(struct GfxhostInstance *inst) { (void)inst; return gp_needed_rc; }
uint32_t gfxhost_prepare_run(struct GfxhostInstance *inst, const GfxhostPrepareReq *q, GfxhostPrepareProgress progress, const volatile int *cancel) {
    (void)inst;
    CHECK(q && q->size == sizeof *q && q->kind == GFXHOST_PREPARE_SHADERS && q->romfs && (q->flags & GFXHOST_PREPARE_F_INSTALL));
    CHECK(q->status && q->cancelled && !progress && !cancel);
    snprintf(gp_romfs, sizeof gp_romfs, "%s", q->romfs);
    GfxhostPrepareStatus st = {sizeof st, 3, 9, 1, 0, 7, 3u << 20, "shaders.bfsha"};
    q->status(q->ctx, &st);
    CHECK(q->cancelled(q->ctx) == gp_cancel);
    n_gp_run++;
    return gp_run_rc;
}
static void on_music(void *u, uint32_t on) { (void)u; music_cb++; music_last = (int)on; }
static void unused_tu(void) { (void)tu_config; }   // (tu.h's loop helpers: not used by these cases)

// the two rows the setup owns: SETDESC_F_SETUP, section [setup]; NO_JOBS leaves Build speed out
static void t_setup_list(void) {
    const SetdescList *l = nxglue_setup_settings(0);
    CHECK(l->size == sizeof(SetdescList) && l->version == NXGLUE_ABI && !strcmp(l->section, "setup") && l->count == 2);
    const SetdescItem *j = SETDESC_ITEM_AT(l, 0), *m = SETDESC_ITEM_AT(l, 1);
    CHECK(!strcmp(j->key, "setup_jobs") && j->type == SETDESC_ENUM && j->choice_count == 3 && (j->flags & SETDESC_F_SETUP));
    CHECK(!strcmp(m->key, "setup_music") && m->type == SETDESC_BOOL && m->def == 1 && (m->flags & SETDESC_F_SETUP));
    CHECK(!(j->flags & ~SETDESC_F_KNOWN_V1) && !(m->flags & ~SETDESC_F_KNOWN_V1));
    CHECK(strlen(j->label) <= SETDESC_LABEL_MAX && strlen(m->label) <= SETDESC_LABEL_MAX);
    const SetdescList *n = nxglue_setup_settings(NXGLUE_SETUP_LIST_NO_JOBS);
    CHECK(n->count == 1 && !strcmp(SETDESC_ITEM_AT(n, 0)->key, "setup_music"));
}
// the engine's view into the screen library's: kinds, ids = absolute rows, the cursor relative to the window,
// help on the cursor row, progress, the error colour, the music hint in the footer
static void t_setup_copy(void) {
    static SyshostSetupView e;
    static NxglueSetupScreen S;
    memset(&e, 0, sizeof e);
    e.size = sizeof e, e.page = SYSHOST_SETUP_PG_OPTIONS, e.layout = SYSHOST_SETUP_LAYOUT_FULL, e.n_rows = 3, e.row_first = 10, e.cursor = 11;
    e.rows[0].icon = SYSHOST_SETUP_ICON_OPTION, snprintf(e.rows[0].value, sizeof e.rows[0].value, "Auto");
    e.rows[1].icon = SYSHOST_SETUP_ICON_FOLDER, e.rows[2].icon = SYSHOST_SETUP_ICON_ACTION, e.rows[2].flags = SYSHOST_SETUP_ROW_DISABLED;
    snprintf(e.help, sizeof e.help, "the help line");
    e.progress_permille = 400, snprintf(e.elapsed, sizeof e.elapsed, "3:05"), snprintf(e.eta, sizeof e.eta, "about 2 min left");
    snprintf(e.footer, sizeof e.footer, "A: select");
    nxglue_setup__copy(&S, &e, 1);
    CHECK(S.v.layout == GFXHOST_SCREEN_FULL && S.v.n_items == 3 && S.v.cursor == 1 && (S.v.flags & GFXHOST_SCREEN_V_CURSOR));
    CHECK(S.items[0].kind == GFXHOST_SCREEN_ITEM_OPTION && !strcmp(S.items[0].value, "Auto") && S.items[0].id == 10);
    CHECK(S.items[1].kind == GFXHOST_SCREEN_ITEM_ENTRY && S.items[1].icon == GFXHOST_SCREEN_ICON_FOLDER && S.items[1].help);
    CHECK(S.items[2].kind == GFXHOST_SCREEN_ITEM_ACTION && (S.items[2].flags & GFXHOST_SCREEN_IF_DISABLED) && !S.items[2].help);
    CHECK(S.v.progress && S.v.progress->permille == 400 && S.v.progress->elapsed_ms == 185000);
    CHECK(strstr(S.v.footer, "A: select") && strstr(S.v.footer, "Y music off") && !(S.v.flags & GFXHOST_SCREEN_V_ERROR));
    e.page = SYSHOST_SETUP_PG_PROBLEM, e.problem = SYSHOST_SETUP_PR_WRONG_GAME, e.progress_permille = -1;
    nxglue_setup__copy(&S, &e, 0);
    CHECK((S.v.flags & GFXHOST_SCREEN_V_ERROR) && !S.v.progress && strstr(S.v.footer, "Y music on"));
    CHECK(S.v.page == (SYSHOST_SETUP_PG_PROBLEM << 8 | SYSHOST_SETUP_PR_WRONG_GAME));
}
// one run: open, the view shown, Y toggles the music (saved through the port's hook), an activate reaches the engine
// as select + activate, the engine's BOOT ends it; screen end, engine close and the asset free each once
static void t_setup_run(void) {
    setenv("SDL_AUDIO_DRIVER", "dummy", 1), setenv("SDL_VIDEO_DRIVER", "dummy", 1);
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    SyshostSetupPort port = {.size = sizeof port, .game = "Test"};
    NxglueSetupRun r = {.size = sizeof r, .inst = fake_inst, .port = &port, .music = 1, .music_changed = on_music};
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT);
    CHECK(n_open == 1 && n_begin == 1 && n_tick == boot_after + (int)nxglue_setup__ticks(NXGLUE_SETUP__DONE_MS, nxglue_setup__tick_ns(NULL)) - 1 && n_frame == n_tick);   // (+ the done page's frames)
    CHECK(n_end == 1 && n_close == 1 && n_free == 1 && n_show >= 2);
    CHECK(music_cb == 1 && music_last == 0 && strstr(shown_footer, "Y music on"));
    CHECK(nav_last.select == 3 && nav_last.activate == 1);
    NxglueSetupRun bad = r;
    bad.size = 4;
    CHECK(nxglue_setup_run(&bad) == SYSHOST_SETUP_E_INVALID);
    SDL_Quit();
}

// the theme: the user's theme setting alone (gfx-host's menu_theme through gfxhost_screen_theme), never a port list.
// Pixel never opens the loop and never streams; AAA opens the library theme pack's themes/aaa/loading-loop.webm
// (syshost_paths_resource, else the exe folder) and streams each new frame (seq rising); an open failure (no file, no
// FFmpeg, no decoder) or a decode failure keeps / brings back the art with one log line; the loop is closed once.
// The 11-29 bug (aaaloop2): ports have no [video] list of their own, so a port-list scan kept every port on Pixel.
static uint32_t g_theme;
uint32_t gfxhost_screen_theme(struct GfxhostInstance *i) { (void)i; return g_theme; }
static const char *g_res;   // syshost_paths_resource's answer (NULL: not installed)
int syshost_paths_resource(const char *name, const char *dev_rel, char *out, size_t n) {
    CHECK(name && !strcmp(name, "themes/aaa/loading-loop.webm") && !dev_rel);
    if (!g_res) return 0;
    snprintf(out, n, "%s", g_res);
    return 1;
}
static char g_log[4096];
static void theme_log(void *u, const char *line) { (void)u; strncat(g_log, line, sizeof g_log - strlen(g_log) - 2); strcat(g_log, "\n"); }
static int count_lines(const char *what) { int k = 0; for (const char *q = g_log; (q = strstr(q, what)); q++) k++; return k; }
static void theme_reset(void) {
    n_stream = n_stream_null = n_lopen = n_lframe = n_lclose = lopen_rc = lframe_fail_at = 0;
    stream_last_seq = 0, stream_seq_ok = 1, g_log[0] = 0, n_tick = 0, g_open_path[0] = 0;
}
static void t_setup_theme(void) {
    setenv("SDL_AUDIO_DRIVER", "dummy", 1), setenv("SDL_VIDEO_DRIVER", "dummy", 1);
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    // a real port: its own lists only (no [video] list: that list is gfx-host's), no theme file of its own
    static const SetdescItem gitems[] = {{.size = sizeof(SetdescItem), .id = 1, .type = SETDESC_BOOL, .key = "cheats", .label = "Cheats"}};
    SetdescList game = {.size = sizeof game, .version = NXGLUE_ABI, .owner = "test", .section = "game", .items = gitems,
                        .count = 1, .item_stride = sizeof(SetdescItem)};
    const SetdescList *lists[1] = {&game};
    SyshostSetupPort port = {.size = sizeof port, .game = "Test", .lists = lists, .n_lists = 1};
    NxglueSetupRun r = {.size = sizeof r, .inst = fake_inst, .port = &port, .log = theme_log};
    y_at = act_at = -1;
    // Pixel (the default setting): today's path (no loop, no stream, no theme line)
    theme_reset(), g_theme = GFXHOST_SCREEN_THEME_PIXEL, g_res = NULL;
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT);
    CHECK(n_lopen == 0 && n_lframe == 0 && n_stream == 0 && n_stream_null == 0 && !strstr(g_log, "theme AAA"));
    // THE BUG: theme=aaa, a port with no [video] list: AAA is active and the library's loop file is opened and played
    theme_reset(), g_theme = GFXHOST_SCREEN_THEME_AAA, g_res = "/opt/lib/themes/aaa/loading-loop.webm";
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT);
    CHECK(n_lopen == 1 && !strcmp(g_open_path, g_res));
    CHECK(n_lframe == n_tick && n_stream == (n_tick + 1) / 2 && n_stream > 0 && stream_seq_ok && n_lclose == 1 && n_stream_null == 0);
    CHECK(count_lines("[setup] theme AAA: loading loop /opt/lib/themes/aaa/loading-loop.webm") == 1);
    // the same with no lists at all
    SyshostSetupPort bare = {.size = sizeof bare, .game = "Test"};
    NxglueSetupRun rb = r;
    rb.port = &bare;
    theme_reset();
    CHECK(nxglue_setup_run(&rb) == (int)SYSHOST_SETUP_T_BOOT && n_lopen == 1 && n_stream > 0 && n_lclose == 1);
    // AAA, the file not installed (no resource; open fails on the exe-folder path): the art, exactly one clear line
    theme_reset(), g_res = NULL, lopen_rc = SYSHOST_MOVIE_LOOP_E_FILE;
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT);
    CHECK(n_lopen == 1 && strstr(g_open_path, "themes/aaa/loading-loop.webm") && n_lframe == 0 && n_stream == 0 && n_lclose == 0);
    CHECK(count_lines("[setup] theme AAA:") == 1 && strstr(g_log, "not installed") && strstr(g_log, "the pixel art"));
    // AAA, no FFmpeg: the same fallback, one line naming it
    theme_reset(), g_res = "/opt/lib/themes/aaa/loading-loop.webm", lopen_rc = SYSHOST_MOVIE_LOOP_E_FFMPEG;
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT && n_lopen == 1 && n_stream == 0);
    CHECK(count_lines("[setup] theme AAA:") == 1 && strstr(g_log, "no FFmpeg") && strstr(g_log, "the pixel art"));
    // AAA, no decoder for the stream: the same fallback
    theme_reset(), lopen_rc = SYSHOST_MOVIE_LOOP_E_DECODER;
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT && n_lopen == 1 && n_stream == 0);
    CHECK(count_lines("[setup] theme AAA:") == 1 && strstr(g_log, "no decoder") && strstr(g_log, "the pixel art"));
    // AAA, a decode failure mid-run: back to the art, the loop closed, no more frames asked for
    theme_reset(), lframe_fail_at = 4;
    CHECK(nxglue_setup_run(&r) == (int)SYSHOST_SETUP_T_BOOT);
    CHECK(n_lframe == 4 && n_stream == 2 && n_stream_null == 1 && n_lclose == 1 && strstr(g_log, "stopped"));
    g_theme = GFXHOST_SCREEN_THEME_PIXEL, g_res = NULL;
    y_at = 2, act_at = 3;
    SDL_Quit();
}

// nxglue_setup_boot: READY at the first check boots with no screens; the game code phase is guest-lifter's gamebuild
// after the port's own phases, the builder folders are the port's then the exe's builder/ and the shared .nxbuilder;
// not ready: the screens run once and a second check boots
static uint32_t extra_run(void *ctx, const SyshostSetupIo *io, char *why, size_t n) { (void)ctx, (void)io, (void)why, (void)n; return 0; }
// the movie transcode phase (sys-host 4.14.2): needed() plans once per dump with a romfs/ folder; run() maps the
// progress / cancel / log callbacks to the engine's io and its result to the setup's codes; the port's per-phase
// seconds get one more entry
static int n_io_prog;
static void io_prog(const SyshostSetupIo *io, uint64_t d, uint64_t t, const char *step) { (void)io, (void)d, (void)t, (void)step; n_io_prog++; }
static int io_cancel(const SyshostSetupIo *io) { (void)io; return 0; }
static void io_log(const SyshostSetupIo *io, const char *line) { (void)io, (void)line; }
static int io_cancel2(const SyshostSetupIo *io) { (void)io; return gp_cancel; }
static char io_rows[3][160];
static uint64_t io_done, io_total;
static void io_prog2(const SyshostSetupIo *io, uint64_t d, uint64_t t, const char *step) { (void)io, (void)step; io_done = d, io_total = t; }
static void io_detail(const SyshostSetupIo *io, uint32_t row, const char *text) {
    (void)io;
    CHECK(row < 3);
    snprintf(io_rows[row], sizeof io_rows[row], "%s", text ? text : "");
}
static void t_setup_graphics(void) {
    char d[] = "/tmp/t_binder_gp.XXXXXX", p[600];
    CHECK(mkdtemp(d) != NULL);
    NxglueSetupGame g = {.size = sizeof g, .game = "Test", .lib_id = "0123456789abcdef", .data_dir = "/data", .lib_name = "game.so"};
    NxglueSetupRun r = {.size = sizeof r, .inst = fake_inst};
    CHECK(nxglue_setup_prepare(&g, &r, NULL) == SYSHOST_SETUP_OK);
    const SyshostSetupPort *pt = nxglue_setup_port();
    const SyshostSetupPhase *ph = &pt->phases[pt->n_phases - 1];
    CHECK(!strcmp(ph->id, "graphics") && ph->kind == SYSHOST_SETUP_CALL && (ph->flags & SYSHOST_SETUP_PH_SKIPPABLE) && ph->needed && ph->run);
    gp_needed_rc = 1;
    CHECK(!ph->needed(NULL));   // (no dump known: a plain boot never asks)
    nxglue_setup__chosen(nxglue_setup__state(), d);
    CHECK(!ph->needed(NULL));   // (no romfs/ folder: a game file read in place)
    snprintf(p, sizeof p, "%s/romfs", d), mkdir(p, 0755);
    CHECK(ph->needed(NULL));
    gp_needed_rc = 0;
    CHECK(!ph->needed(NULL));   // (prepared for this driver, or no list)
    gp_needed_rc = 0x104u;
    CHECK(ph->needed(NULL));    // (no device yet: the step runs and finds out)
    SyshostSetupIo io = {.size = sizeof io, .progress = io_prog2, .cancelled = io_cancel2, .log = io_log, .detail = io_detail};
    char why[64] = "";
    gp_run_rc = 0u, gp_cancel = 0;
    CHECK(ph->run(NULL, &io, why, sizeof why) == SYSHOST_SETUP_OK && n_gp_run == 1 && !strcmp(gp_romfs, p));
    CHECK(io_done == 3 && io_total == 9);
    CHECK(!strcmp(io_rows[0], "Pipelines: 3 of 9 prepared (7 build threads)") && !strcmp(io_rows[1], "Shaders from: shaders.bfsha"));
    CHECK(!strcmp(io_rows[2], "Pipeline cache: 3.0 MB (1 not in the game files, 0 refused)"));
    gp_cancel = 1;   // (stopped by Cancel or Skip)
    CHECK(ph->run(NULL, &io, why, sizeof why) == (uint32_t)SYSHOST_SETUP_E_CANCELLED);
    gp_cancel = 0, gp_run_rc = 0x104u;   // (never a failed setup: the game prepares them later)
    CHECK(ph->run(NULL, &io, why, sizeof why) == SYSHOST_SETUP_OK);
    SyshostSetupIo old = {.size = offsetof(SyshostSetupIo, detail), .progress = io_prog2, .cancelled = io_cancel, .log = io_log};
    gp_run_rc = 0u;
    CHECK(ph->run(NULL, &old, why, sizeof why) == SYSHOST_SETUP_OK);   // (an engine without detail rows: progress only)
    rmdir(p), rmdir(d);
}
static void t_setup_movies(void) {
    char d[] = "/tmp/t_binder_tc.XXXXXX", p[600];
    CHECK(mkdtemp(d) != NULL);
    static const uint32_t secs[] = {7};
    NxglueSetupGame g = {.size = sizeof g, .game = "Test", .lib_id = "0123456789abcdef", .data_dir = "/data", .lib_name = "game.so"};
    g.hints = (SyshostSetupHints){.size = sizeof g.hints, .seconds = secs};
    NxglueSetupRun r = {.size = sizeof r, .inst = fake_inst};
    CHECK(nxglue_setup_prepare(&g, &r, NULL) == SYSHOST_SETUP_OK);
    const SyshostSetupPort *pt = nxglue_setup_port();
    CHECK(pt->n_phases == 3 && pt->hints && pt->hints->seconds[0] == 7 && pt->hints->seconds[1] == 120 && pt->hints->seconds[2] == 120);
    const SyshostSetupPhase *ph = &pt->phases[1];
    n_tc_plan = n_tc_run = 0, tc_plan_rc = 2, tc_run_rc = 2;
    nxglue_setup__chosen(nxglue_setup__state(), d);   // a dump with no romfs/ folder (a game file read in place)
    CHECK(!ph->needed(NULL) && n_tc_plan == 0);
    snprintf(p, sizeof p, "%s/romfs", d), mkdir(p, 0755);
    CHECK(ph->needed(NULL) && ph->needed(NULL) && n_tc_plan == 1);   // (planned once per dump)
    CHECK(!strcmp(tc_romfs, p) && !strcmp(tc_out, "/data/movie-transcode"));
    SyshostSetupIo io = {.size = sizeof io, .progress = io_prog, .cancelled = io_cancel, .log = io_log};
    char why[64] = "";
    CHECK(ph->run(NULL, &io, why, sizeof why) == SYSHOST_SETUP_OK && n_tc_run == 1 && n_io_prog == 1);
    tc_plan_rc = 0;
    CHECK(!ph->needed(NULL) && n_tc_plan == 2);   // (planned again after a run: nothing left)
    tc_run_rc = SYSHOST_MOVIE_TC_E_CANCELLED;
    CHECK(ph->run(NULL, &io, why, sizeof why) == (uint32_t)SYSHOST_SETUP_E_CANCELLED);
    tc_run_rc = SYSHOST_MOVIE_TC_E_FAILED;
    CHECK(ph->run(NULL, &io, why, sizeof why) == (uint32_t)SYSHOST_SETUP_E_FAILED);
    rmdir(p), rmdir(d);
}
static void t_setup_boot(void) {
    setenv("SDL_AUDIO_DRIVER", "dummy", 1), setenv("SDL_VIDEO_DRIVER", "dummy", 1);
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    static const SyshostSetupPhase extra[] = {{sizeof(SyshostSetupPhase), SYSHOST_SETUP_CALL, 0, "romfs", "Game data", NULL, NULL, extra_run, NULL}};
    NxglueSetupGame g = {.size = sizeof g, .game = "Test", .lib_id = "0123456789abcdef", .data_dir = "/data", .lib_name = "game.so",
                         .profile = "/app/gamebuild.profile", .builder = "/dev/builder", .extra = extra, .n_extra = 1};
    NxglueSetupRun r = {.size = sizeof r, .inst = fake_inst};
    NxglueSetupBoot b;
    n_check = 0, check_ready_at = 1;
    int o0 = n_open;
    CHECK(nxglue_setup_boot(&g, &r, NULL, &b) == 1 && n_check == 1 && n_open == o0 && !b.screens);
    CHECK(!strcmp(b.dump_dir, "/games/dump") && !strcmp(b.lib, "/data/game.so"));
    CHECK(seen_port.n_phases == 4 && seen_port.phases[0].run == extra_run && seen_port.phases[1].kind == SYSHOST_SETUP_EXEC);
    CHECK(!strcmp(seen_port.phases[3].id, "graphics") && !seen_port.phases[3].needed(NULL));   // (a plain boot: not asked)
    CHECK(seen_port.phases[2].kind == SYSHOST_SETUP_CALL && !strcmp(seen_port.phases[2].id, "movies") && seen_port.phases[2].needed);
    CHECK(!strcmp(tc_use, "/data/movie-transcode"));
    // a plain boot (READY at the first check): no dump known yet, the movie phase is not needed and FFmpeg not probed
    CHECK(!seen_port.phases[2].needed(NULL) && n_tc_plan == 0);
    CHECK((seen_port.phases[1].flags & SYSHOST_SETUP_PH_CODE) && !strcmp(seen_port.phases[1].argv[0], "{builder}/bin/gamebuild"));
    CHECK(!strcmp(seen_port.phases[1].argv[2], "/app/gamebuild.profile") && !strcmp(seen_port.app_version, g.lib_id));
    const SyshostSetupCfg *c = nxglue_setup_cfg();
    CHECK(!strcmp(c->builder_dirs[0], "/dev/builder") && c->builder_dirs[1] && strstr(c->builder_dirs[1], "builder"));
    CHECK(c->builder_dirs[2] && strstr(c->builder_dirs[2], "../.nxbuilder") && c->builder_dirs[3] && strstr(c->builder_dirs[3], "../../.nxbuilder") && !c->builder_dirs[4]);
    n_check = 0, check_ready_at = 2, n_tick = 0;
    CHECK(nxglue_setup_boot(&g, &r, NULL, &b) == 1 && n_check == 2 && n_open == o0 + 1 && b.screens == 1);
    CHECK(!strcmp(nxglue_setup_dump(), "/games/dump"));
    {   // cpu check (gamebuild --check-cpu): <lib>.cpu present; the builder answers 0 -> boot, 11 -> .id moved, screens
        char d[] = "/tmp/t_binder_setup.XXXXXX", p[600];
        CHECK(mkdtemp(d) != NULL);
        snprintf(p, sizeof p, "%s/bin", d), mkdir(p, 0755);
        snprintf(p, sizeof p, "%s/bin/gamebuild", d);
        FILE *f = fopen(p, "w");
        CHECK(f != NULL);
        fprintf(f, "#!/bin/sh\n[ \"$1\" = --check-cpu ] || exit 99\nexit $(cat \"%s/answer\")\n", d), fclose(f), chmod(p, 0755);
        static const char *const names[] = {"game.so", "game.so.cpu", "game.so.id", "answer"};
        for (int i = 0; i < 4; i++) { snprintf(p, sizeof p, "%s/%s", d, names[i]); f = fopen(p, "w"); CHECK(f != NULL); fputs(i == 3 ? "0" : "x", f); fclose(f); }
        NxglueSetupGame gc = g;
        gc.data_dir = d, gc.builder = d;
        n_check = 0, check_ready_at = 1;
        int o1 = n_open;
        CHECK(nxglue_setup_boot(&gc, &r, NULL, &b) == 1 && n_check == 1 && n_open == o1 && !b.screens);
        snprintf(p, sizeof p, "%s/answer", d), f = fopen(p, "w"), fputs("11", f), fclose(f);
        n_check = 0, check_ready_at = 1, n_tick = 0;
        CHECK(nxglue_setup_boot(&gc, &r, NULL, &b) == 1 && n_open == o1 + 1 && b.screens == 1);
        snprintf(p, sizeof p, "%s/game.so.id", d);
        CHECK(access(p, F_OK) != 0);
        snprintf(p, sizeof p, "%s/game.so.id.othercpu", d);
        CHECK(access(p, F_OK) == 0);
        static const char *const all[] = {"game.so", "game.so.cpu", "game.so.id.othercpu", "answer", "bin/gamebuild", "bin"};
        for (int i = 0; i < 6; i++) { snprintf(p, sizeof p, "%s/%s", d, all[i]); i < 5 ? unlink(p) : rmdir(p); }
        rmdir(d);
    }
    NxglueSetupGame bad = g;
    bad.n_extra = NXGLUE_SETUP_MAX_PHASES;
    CHECK(nxglue_setup_boot(&bad, &r, NULL, &b) == SYSHOST_SETUP_E_INVALID);
    SDL_Quit();
}

// H8 nxglue_gamedata_require: ready boots with no screen; missing files without a display print the problem page's
// text to stderr and return 3; files fine but no game code: 4; with a display the screens run, and a quit there is 3
static int code_ok = 1, n_code;
static int code_ready(void *u, const char *d, char *why, size_t n) { (void)u, (void)d; n_code++; if (!code_ok) snprintf(why, n, "no build/game.so: make"); return code_ok; }
static char g_err[8192];
static int run_captured(const NxglueGamedata *q, NxglueSetupBoot *b) {   // stderr into g_err
    fflush(stderr);
    char path[] = "/tmp/t_binder_setup.XXXXXX";
    int fd = mkstemp(path), save = dup(2);
    CHECK(fd >= 0 && save >= 0);
    dup2(fd, 2);
    int rc = nxglue_gamedata_require(q, b);
    fflush(stderr);
    dup2(save, 2), close(save);
    lseek(fd, 0, SEEK_SET);
    ssize_t n = read(fd, g_err, sizeof g_err - 1);
    g_err[n > 0 ? n : 0] = 0;
    close(fd), unlink(path);
    return rc;
}
static void t_gamedata_require(void) {
    setenv("SDL_AUDIO_DRIVER", "dummy", 1), setenv("SDL_VIDEO_DRIVER", "dummy", 1);
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    NxglueSetupGame g = {.size = sizeof g, .game = "Test", .lib_id = "0123456789abcdef", .data_dir = "/data", .lib_name = "game.so"};
    NxglueSetupRun r = {.size = sizeof r, .inst = fake_inst};
    NxglueGamedata q = {.size = sizeof q, .game = &g, .run = &r, .dump_dir = "/data/extracted", .env_prefix = "TEST", .code_ready = code_ready};
    NxglueSetupBoot b;
    // ready: no screen, no engine
    explain_pr = 0, code_ok = 1;
    int o0 = n_open;
    CHECK(nxglue_gamedata_require(&q, &b) == 0 && n_open == o0 && !strcmp(b.dump_dir, "/data/extracted") && !strcmp(b.lib, "/data/game.so"));
    // missing files, headless
    setenv("NXGLUE_SETUP_HEADLESS", "1", 1);
    explain_pr = SYSHOST_SETUP_PR_NOT_FOUND;
    CHECK(run_captured(&q, &b) == SYSHOST_EXIT_NO_GAMEDATA && n_open == o0);
    CHECK(strstr(g_err, "[setup] Test cannot start: No game files here") && strstr(g_err, "[setup] | /data/extracted"));
    CHECK(strstr(g_err, "[setup] | Choose the folder that holds exefs/") && strstr(g_err, "set NXGLUE_DATA_ROOT"));
    CHECK(strstr(g_err, "no setup screen (NXGLUE_SETUP_HEADLESS=1): exit 3"));
    // files fine, no game code, headless
    explain_pr = 0, code_ok = 0;
    CHECK(run_captured(&q, &b) == SYSHOST_EXIT_NO_GAMECODE);
    CHECK(strstr(g_err, "The game code for Test is missing") && strstr(g_err, "[setup] | no build/game.so: make") && strstr(g_err, "exit 4"));
    // no window hooks: text only, whatever the display
    unsetenv("NXGLUE_SETUP_HEADLESS");
    NxglueSetupRun nr = {.size = sizeof nr};
    NxglueGamedata qn = q;
    qn.run = &nr;
    explain_pr = SYSHOST_SETUP_PR_WRONG_GAME;
    CHECK(run_captured(&qn, &b) == SYSHOST_EXIT_NO_GAMEDATA && strstr(g_err, "this build has no setup screens") && n_open == o0);
    // a display (SDL dummy): the screens run; the player quits there -> 3
    n_check = 0, check_ready_at = 99, n_tick = 0, boot_after = 1000000;
    explain_pr = SYSHOST_SETUP_PR_NOT_FOUND, code_ok = 1;
    quit_tick = 2;
    CHECK(run_captured(&q, &b) == SYSHOST_EXIT_NO_GAMEDATA && n_open == o0 + 1 && strstr(g_err, "the setup screens ended"));
    // the screens finish (BOOT) and the check says READY: boot
    quit_tick = 0, n_check = 0, check_ready_at = 2, n_tick = 0, boot_after = 2;   // (the first check in nxglue_setup_boot: not ready)
    CHECK(nxglue_gamedata_require(&q, &b) == 0 && n_open == o0 + 2 && b.screens == 1);
    boot_after = 6;
    // a bad request
    NxglueGamedata bad = q;
    bad.size = 4;
    CHECK(nxglue_gamedata_require(&bad, &b) == 1);
    SDL_Quit();
}

// syshost_paths_init stub: paths_rc is what it returns (E_ROOT fills the player's text)
static int paths_rc, n_paths, n_show_fatal;
static char shown_fatal[200];
int syshost_paths_init(const SyshostPathsConfig *c, char *why, size_t n) {
    CHECK(c && c->size == sizeof *c);
    n_paths++;
    if (paths_rc == SYSHOST_PATHS_E_ROOT && why) snprintf(why, n, "%s can't write to its data folder: /ro/x", c->app_name);
    return paths_rc;
}
static void show_fatal(const char *title, const char *text) { n_show_fatal++; snprintf(shown_fatal, sizeof shown_fatal, "%s|%s", title, text); }
static void t_paths_require(void) {
    const SyshostPathsConfig c = {.size = sizeof c, .env_prefix = "TEST", .app_name = "test-recomp", .data_dir_name = "test-recomp"};
    paths_rc = SYSHOST_PATHS_OK;
    CHECK(nxglue_paths_require(&c, show_fatal) == 0 && n_paths == 1 && n_show_fatal == 0);
    paths_rc = SYSHOST_PATHS_E_ROOT;
    CHECK(nxglue_paths_require(&c, show_fatal) == SYSHOST_EXIT_DATA_ROOT && n_show_fatal == 1);
    CHECK(!strcmp(shown_fatal, "test-recomp|test-recomp can't write to its data folder: /ro/x"));
    CHECK(nxglue_paths_require(&c, NULL) == SYSHOST_EXIT_DATA_ROOT && n_show_fatal == 1);   // no hook: stderr only
    paths_rc = SYSHOST_PATHS_E_INVALID;
    CHECK(nxglue_paths_require(&c, show_fatal) == 1 && n_show_fatal == 2 && strstr(shown_fatal, "cannot be used (-1)"));
}

static const th_case cases[] = {
    TH_CASE(t_setup_list, "binder-setup settings rows"),
    TH_CASE(t_setup_copy, "binder-setup view copy"),
    TH_CASE(t_setup_run, "binder-setup loop"),
    TH_CASE(t_setup_theme, "binder-setup theme: AAA loading loop, fallback to the pixel art"),
    TH_CASE(t_setup_boot, "binder-setup boot (facts + gamebuild phase)"),
    TH_CASE(t_setup_movies, "binder-setup movie transcode phase (sys-host 4.14.2)"),
    TH_CASE(t_setup_graphics, "binder-setup graphics phase (gfx-host 1.31, owner 12-11)"),
    TH_CASE(t_gamedata_require, "binder-setup game files check, no screen, exit codes (H8)"),
    TH_CASE(t_paths_require, "binder-setup data root, exit 5 + message box (H8)"),
};
static void (*const keep_unused)(void) __attribute__((unused)) = unused_tu;
TH_MAIN(cases)
