// core/port: the app's game list screen (ports-in-monorepo U3, OWNER 12-09). `nxglue` with no --port: the player's added
// games (official title from their own dump, games.c) + "Add game" (a folder / game-file browser, then the dump's own
// title id + build id pick the port) + "Add to the system menu" (the per-game frontend entries). Drawn with the library's
// own screen view (gfx-host gfxhost_screen_*, the setup pages' look: sys-host's setup art; theme AAA: the loading loop,
// as the setup binder does) and the setup binder's input poll, in the host unit's window (the entry runs this in place
// of the setup when app.c asked for the list). A chosen game is played by its own unit: the entry re-executes the app
// with --port <code> (+ --dump <path> for a new game: that unit's setup page builds and caches the game code). Linux
// only (the setup engine and builder are POSIX; Windows v0.4.0). SPDX-License-Identifier: MIT
#if defined(__linux__)
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "port_int.h"
#include "nxglue_setup.h"   // (the setup binder's input poll, frame clock and theme loop: core/port is its caller)

enum { PG_LIST = 1, PG_RESULT = 2, PG_WROTE = 3, PG_ROOTS = 4, PG_BROWSE = 16 };
enum { ID_ADD = -2, ID_MENU = -3, ID_QUIT = -4, ID_PLAY_NEW = -5, ID_OTHER = -6, ID_BACK = -7, ID_UP = -8, ID_USE = -9 };
#define MAX_ROWS 250

typedef struct ListState {
    const NxglueListUi *ui;
    NxglueAppGame games[64];
    int n_games;
    NxglueAppGame found;
    char cwd[1024];
    char names[MAX_ROWS][256];
    GfxhostScreenItem items[MAX_ROWS + 8];
    char vals[64][48];
    const char *body[NXGLUE_APP_GAME_MSGS + 4];
    char lines[NXGLUE_APP_GAME_MSGS + 4][220];
    uint32_t page, page_seq;
} ListState;

static bool isdir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static bool game_file(const char *n) {
    const char *d = strrchr(n, '.');
    return d && (!strcasecmp(d, ".nsp") || !strcasecmp(d, ".xci") || !strcasecmp(d, ".nsz") || !strcasecmp(d, ".xcz"));
}
static int cmp_name(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

static void show(ListState *L, uint32_t page, uint32_t layout, uint32_t flags, const char *title, const char *path,
                 uint32_t n_body, uint32_t n_items, int32_t cursor, const char *footer) {
    GfxhostScreenView v = {.size = sizeof v, .layout = layout, .page = page, .flags = flags, .title = title, .path = path,
                           .body = L->body, .n_body = n_body, .items = L->items, .n_items = n_items, .cursor = cursor, .footer = footer};
    L->page = page;
    gfxhost_screen_show(L->ui->inst, &v);
}

static void page_list(ListState *L) {
    L->n_games = nxglue_app_games_load(L->ui->library, L->games, 64);
    uint32_t k = 0, nb = 0;
    for (int i = 0; i < L->n_games && k < 64; i++) {
        NxglueAppGame *g = &L->games[i];
        snprintf(L->vals[k], sizeof L->vals[k], "%s", g->version_text);
        L->items[k] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_GAME, 0, i, g->title[0] ? g->title : g->code,
                                          L->vals[k], "Play"};
        k++;
    }
    if (!L->n_games) {
        snprintf(L->lines[nb], sizeof L->lines[nb], "No games yet. Add a game: choose the folder or game file of your own dump.");
        L->body[nb] = L->lines[nb], nb++;
    }
    L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_FOLDER, 0, ID_ADD, "Add game", NULL,
                                        "Choose your game files: the game is found from its own title and version"};
    if (L->n_games)
        L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_NONE, 0, ID_MENU, "Add to the system menu",
                                            NULL, "One entry per game in the Ports menu (Batocera, ROCKNIX) or the desktop menu (Steam lists those too)"};
    L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_NONE, 0, ID_QUIT, "Quit", NULL, NULL};
    show(L, PG_LIST, GFXHOST_SCREEN_FULL, 0, "Games", NULL, nb, k, 0, "Up/Down move   A select   B quit");
}

static void page_browse(ListState *L, const char *dir) {
    char *rp = realpath(dir, NULL);
    snprintf(L->cwd, sizeof L->cwd, "%s", rp ? rp : dir);
    free(rp);
    int n = 0;
    DIR *d = opendir(L->cwd);
    struct dirent *e;
    while (d && (e = readdir(d)) && n < MAX_ROWS) {
        if (e->d_name[0] == '.') continue;
        char p[1300];
        snprintf(p, sizeof p, "%s/%s", L->cwd, e->d_name);
        if (isdir(p) || game_file(e->d_name)) snprintf(L->names[n++], sizeof L->names[0], "%s", e->d_name);
    }
    if (d) closedir(d);
    qsort(L->names, (size_t)n, sizeof L->names[0], cmp_name);
    uint32_t k = 0;
    if (strcmp(L->cwd, "/")) L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ENTRY, GFXHOST_SCREEN_ICON_UP, 0, ID_UP, "..", NULL, NULL};
    char ex[1400];
    snprintf(ex, sizeof ex, "%s/exefs", L->cwd);
    if (isdir(ex))
        L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_GAME, 0, ID_USE, "Use this folder", NULL, NULL};
    for (int i = 0; i < n; i++) {
        char p[1400];
        snprintf(p, sizeof p, "%s/%s/exefs", L->cwd, L->names[i]);
        uint32_t icon = game_file(L->names[i]) || isdir(p) ? GFXHOST_SCREEN_ICON_GAME : GFXHOST_SCREEN_ICON_FOLDER;
        L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ENTRY, icon, 0, i, L->names[i], NULL, NULL};
    }
    if (!n) {
        snprintf(L->lines[0], sizeof L->lines[0], "%s", d ? "No folders or game files here." : "This folder can't be read.");
        L->body[0] = L->lines[0];
    }
    show(L, PG_BROWSE + (++L->page_seq % 1000), GFXHOST_SCREEN_FULL, 0, "Add game: choose your game files", L->cwd, n ? 0u : 1u, k, 0,
         "A open   X use this folder   Y places   B back");
}

static void page_roots(ListState *L) {
    const char *home = getenv("HOME"), *user = getenv("USER");
    char media[300];
    snprintf(media, sizeof media, "/run/media/%s", user ? user : "");
    const char *cand[] = {home, "/userdata/roms", "/storage/roms", media, "/media", "/mnt", "/"};
    uint32_t k = 0;
    for (size_t i = 0; i < sizeof cand / sizeof *cand && k < 16; i++) {
        if (!cand[i] || !*cand[i] || !isdir(cand[i])) continue;
        snprintf(L->names[k], sizeof L->names[0], "%s", cand[i]);
        L->items[k] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ENTRY, GFXHOST_SCREEN_ICON_DRIVE, 0, (int32_t)k, L->names[k], NULL, NULL};
        k++;
    }
    show(L, PG_ROOTS, GFXHOST_SCREEN_FULL, 0, "Add game: places", NULL, 0, k, 0, "A open   B back");
}

static void page_result(ListState *L, const char *path) {
    char probe[1200];
    snprintf(probe, sizeof probe, "%s/probe", L->ui->library);
    uint32_t n;
    const NxglueUnit *const *u = nxglue_app_units(&n);
    int st = nxglue_app_identify(u, n, path, probe, &L->found);
    const NxglueAppGame *g = &L->found;
    uint32_t nb = 0, k = 0;
    // (the log keeps the port code and title id, never the official title: section 11)
    fprintf(stderr, "[games] add %s: %s%s%s (title %016llX)\n", path, nxglue_app_game_status_name(st), g->code[0] ? ", port " : "", g->code,
            (unsigned long long)g->title_id);
    if (st == NXGLUE_APP_GAME_OK) {
        snprintf(L->lines[nb], sizeof L->lines[nb], "Version %s, from %.150s", g->version ? g->version : "?", g->root);
        L->body[nb] = L->lines[nb], nb++;
        snprintf(L->lines[nb], sizeof L->lines[nb], "The game code is built once on this device (this takes a while), then the game starts.");
        L->body[nb] = L->lines[nb], nb++;
        L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_GAME, 0, ID_PLAY_NEW, "Add and build", NULL, NULL};
        L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_FOLDER, 0, ID_OTHER, "Choose other files", NULL, NULL};
        L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_NONE, 0, ID_BACK, "Back to the list", NULL, NULL};
        static char t[300];
        snprintf(t, sizeof t, "Add %s?", g->title);
        show(L, PG_RESULT, GFXHOST_SCREEN_FULL, 0, t, NULL, nb, k, 0, "A select   B back to the list");
        return;
    }
    for (uint32_t i = 1; i < g->n_msg && nb < NXGLUE_APP_GAME_MSGS; i++) L->body[nb++] = g->msg[i];
    L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_FOLDER, 0, ID_OTHER, "Choose other files", NULL, NULL};
    L->items[k++] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_NONE, 0, ID_BACK, "Back to the list", NULL, NULL};
    show(L, PG_RESULT, GFXHOST_SCREEN_FULL, GFXHOST_SCREEN_V_ERROR, g->n_msg ? g->msg[0] : "These files can't be added", NULL, nb, k, 0, "A select   B back to the list");
}

static void page_wrote(ListState *L) {
    const char *target = access("/userdata/roms/ports", F_OK) == 0 || access("/storage/roms/ports", F_OK) == 0 ? "board" : "desktop";
    char rep[2048] = "";
    FILE *f = fmemopen(rep, sizeof rep - 1, "w");
    int w = nxglue_app_write_launchers(L->ui->library, target, NULL, NULL, f);
    if (f) fclose(f);
    uint32_t nb = 0;
    for (char *s = rep, *e; *s && nb < 8; s = e + 1) {
        e = strchr(s, '\n');
        if (!e) e = s + strlen(s);
        snprintf(L->lines[nb], sizeof L->lines[nb], "%.*s", (int)(e - s), s);
        L->body[nb] = L->lines[nb], nb++;
        if (!*e) break;
    }
    L->items[0] = (GfxhostScreenItem){GFXHOST_SCREEN_ITEM_ACTION, GFXHOST_SCREEN_ICON_NONE, 0, ID_BACK, "Back to the list", NULL, NULL};
    show(L, PG_WROTE, GFXHOST_SCREEN_FULL, w < 0 ? GFXHOST_SCREEN_V_ERROR : 0,
         w < 0 ? "Some menu entries could not be written" : "Menu entries written", NULL, nb, 1, 0, "A back to the list");
}

static void browse_parent(ListState *L) {
    char p[1100];
    snprintf(p, sizeof p, "%s", L->cwd);
    char *s = strrchr(p, '/');
    if (s && s != p) *s = 0;
    else snprintf(p, sizeof p, "/");
    page_browse(L, p);
}

// 1: run the unit out->code with out->dump (the game just added, or the added game's registered dump); 0: the player quit
int nxglue_port__games_screen(const NxglueListUi *ui, char *code, size_t code_n, char *dump, size_t dump_n) {
    static ListState L;
    memset(&L, 0, sizeof L);
    L.ui = ui;
    code[0] = dump[0] = 0;
    NxglueSetupRun r = {.size = sizeof r, .flags = ui->desktop ? NXGLUE_SETUP_F_DESKTOP : 0u, .inst = ui->inst, .user = ui->user,
                        .open_window = ui->open_window, .window = ui->window, .quit_signalled = ui->quit_signalled};
    if (ui->open_window) ui->open_window(ui->user);
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    SyshostSetupArt art = {.size = sizeof art};
    GfxhostScreenBg bg;
    memset(&bg, 0, sizeof bg);
    GfxhostScreenCfg sc = {sizeof sc, ui->desktop ? GFXHOST_SCREEN_F_BACK_START_QUITS : 0u, NULL};
    if (syshost_setup_art(&art) == SYSHOST_SETUP_OK) {
        bg.size = sizeof bg, bg.w = art.w, bg.h = art.h, bg.n_frames = art.n_frames, bg.frame_ms = art.frame_ms;
        bg.scrim_permille = 700, bg.frames = art.frames;
        bg.safe = (GfxhostScreenRect){art.safe_x, art.safe_y, art.safe_w, art.safe_h};
        bg.crop43_x0 = art.crop43_x0, bg.crop43_x1 = art.crop43_x1;
        sc.bg = &bg;
    }
    gfxhost_screen_begin(ui->inst, &sc);
    SyshostMovieLoop *loop = nxglue_setup__theme_aaa(&r) ? nxglue_setup__loop_open(&r) : NULL;   // (Pixel: never opened)
    static NxglueSetupInput I;
    memset(&I, 0, sizeof I);
    int np = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&np);
    for (int i = 0; i < np; i++) nxglue_setup__pad_open(&I, ids[i]);
    SDL_free(ids);
    page_list(&L);
    float hz = 0;
    const uint64_t tick_ns = nxglue_setup__tick_ns(&hz);
    const uint32_t shot_ticks = nxglue_setup__ticks(NXGLUE_SETUP__SHOT_MS, tick_ns);
    // --shots (tests, the owner's screenshots): each scripted page is saved once, then the list ends
    uint32_t shot_step = 0, shot_wait = ui->shots ? shot_ticks : 0;
    int rc = 0;
    uint64_t next = SDL_GetTicksNS();
    for (;;) {
        GfxhostPadState pad;
        nxglue_setup__poll(&r, &I, &pad);
        GfxhostScreenOut o = {.size = sizeof o};
        gfxhost_screen_input(ui->inst, &pad, I.keys, &I.ptr, &o);
        int32_t id = o.item;
        if (o.event == GFXHOST_SCREEN_EV_QUIT) break;
        if (o.event == GFXHOST_SCREEN_EV_TEXT && L.page != PG_LIST) page_result(&L, o.text);
        else if (o.event == GFXHOST_SCREEN_EV_BACK) {
            if (L.page >= PG_BROWSE) browse_parent(&L);
            else if (L.page == PG_LIST) break;
            else page_list(&L);
        } else if (o.event == GFXHOST_SCREEN_EV_Y && L.page >= PG_BROWSE) page_roots(&L);
        else if (o.event == GFXHOST_SCREEN_EV_X && L.page >= PG_BROWSE) page_result(&L, L.cwd);
        else if (o.event == GFXHOST_SCREEN_EV_ACTIVATE) {
            if (L.page == PG_LIST) {
                if (id >= 0 && id < L.n_games) {
                    snprintf(code, code_n, "%s", L.games[id].code);
                    snprintf(dump, dump_n, "%s", L.games[id].dump);   // (its registered dump: the run takes the files from there, 12-10)
                    rc = 1;
                    break;
                }
                if (id == ID_ADD) {
                    const char *h = getenv("HOME");
                    page_browse(&L, h && isdir(h) ? h : "/");
                } else if (id == ID_MENU) page_wrote(&L);
                else if (id == ID_QUIT) break;
            } else if (L.page == PG_ROOTS) {
                if (id >= 0) page_browse(&L, L.names[id]);
            } else if (L.page >= PG_BROWSE) {
                if (id == ID_UP) browse_parent(&L);
                else if (id == ID_USE) page_result(&L, L.cwd);
                else if (id >= 0) {
                    char p[1300], ex[1400];
                    snprintf(p, sizeof p, "%s/%s", L.cwd, L.names[id]);
                    snprintf(ex, sizeof ex, "%s/exefs", p);
                    if (!isdir(p) || isdir(ex)) page_result(&L, p);   // (a game file, or a dump folder: identify it)
                    else page_browse(&L, p);
                }
            } else if (L.page == PG_RESULT) {
                if (id == ID_PLAY_NEW) {
                    if (nxglue_app_games_put(ui->library, &L.found) != 0) fprintf(stderr, "[games] can't write %s/games.tsv\n", ui->library);
                    snprintf(code, code_n, "%s", L.found.code);
                    snprintf(dump, dump_n, "%s", L.found.dump);
                    rc = 1;
                    break;
                }
                if (id == ID_OTHER) {
                    char p[1100];
                    snprintf(p, sizeof p, "%s", L.found.dump);
                    char *s = strrchr(p, '/');
                    if (s && s != p) *s = 0;
                    page_browse(&L, isdir(p) ? p : "/");
                } else page_list(&L);
            } else page_list(&L);
        }
        char shot[1300];
        const char *sp = NULL;
        if (shot_wait && !--shot_wait) {
            static const char *const nm[] = {"list", "add", "browse"};
            snprintf(shot, sizeof shot, "%s/%02u-%s%s%s.png", ui->shots, shot_step, nm[shot_step], shot_step == 1 ? "-" : "",
                     shot_step == 1 ? nxglue_app_game_status_name(L.found.status) : "");
            for (char *c = strrchr(shot, '/'); c && *c; c++) if (*c == ' ') *c = '_';
            sp = shot;
            fprintf(stderr, "[games] shot %s\n", shot);
        }
        nxglue_setup__loop_tick(&r, &loop);
        gfxhost_screen_frame(ui->inst, sp);
        if (sp) {   // the scripted walk: list -> the result for --shot-add -> the browser at its folder -> end
            shot_step++;
            if (shot_step == 1 && ui->shot_add) page_result(&L, ui->shot_add), shot_wait = shot_ticks;
            else if (shot_step == 2 && ui->shot_add) {
                char p[1100];
                snprintf(p, sizeof p, "%s", ui->shot_add);
                char *s = strrchr(p, '/');
                if (s && s != p) *s = 0;
                page_browse(&L, p), shot_wait = shot_ticks;
            } else break;
        }
        next += tick_ns;
        const uint64_t now = SDL_GetTicksNS();
        if (next > now) SDL_DelayNS(next - now);
        else next = now;
    }
    nxglue_setup__loop_close(&loop);
    gfxhost_screen_end(ui->inst);
    for (int i = 0; i < 8; i++) if (I.pads[i]) SDL_CloseGamepad(I.pads[i]), I.pads[i] = NULL;
    syshost_setup_assets_free();
    return rc;
}
#endif
