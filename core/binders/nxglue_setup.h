// TRANSITIONAL (lib-rename S2L F10, owner lib-api-sdk-scope 12-06): an older port entry surface. core/port
// (nxglue_port.h) is the one port contract; this surface is frozen (fixes only, no new features, no new callers) and
// becomes private after the last port wave moves onto core/port. New port code calls core/port.
// nxglue binder for the first-launch setup (milestone S4): it drives
// sys-host's headless setup engine (syshost_setup.h) with gfx-host's screen view (gfxhost_screen.h) in the port's
// window, and plays the setup music. Header only, compiled in one of the port's own files (libnxglue.a includes no
// module header, CONTRACTS 1; the layer row binder-setup in tools/layers.tsv allows sys-host + gfx-host + SDL3).
// The engine decides every page; the screen library draws it and turns pad / keys / mouse into events; this file
// only copies the engine's view into the screen's, maps the events back, pumps SDL and paces the frames.
//
// The setup screen: the background is sys-host's art (v17d, 32 frames x 167 ms; theme AAA: the loading loop video over
// it, gfxhost_screen_bg_stream, falling back to the art when the file or the player is missing;
// syshost_setup_art), the music (sync_groove3a, syshost_setup_music) plays by default; Spacebar or the pad's Y (the left face button, the screen
// library's EV_Y) mutes it and the choice is saved (setup_music). Y is therefore not the picker's "drives" key here:
// B from a top folder reaches the drives list. The art and music are CC BY 4.0 (SYSHOST_SETUP_ASSET_CREDIT).
// Terse / verbose (owner 11-20, row 93): every page starts terse (the safe zone panel); Tab / V / F1, the pad's X (outside
// the picker) or L3+R3 / Guide flip it to the verbose page and back, for the session. The engine decides both views.
//
// Settings (setup S4, the "settings-snapshot" part): nxglue_setup_settings() is a static list (section [setup]) with
// the two rows the setup itself owns, Build speed (setup_jobs, read by the engine) and Setup music (setup_music).
// The port adds it to its aggregator before it resolves the ini (so both rows are read before the first page) and
// hands the engine its wrapped lists (SyshostSetupPort.lists): a value chosen on the options page goes through the
// list's set() into the aggregator and the ini, never through the environment. After nxglue_setup_run returns,
// the port saves its ini and rebuilds any settings snapshot it took before setup (CONTRACTS, binder-setup notes).
// A port that aggregates sys-host's instance list already has setup_jobs there: it passes
// NXGLUE_SETUP_LIST_NO_JOBS.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nxplat_proc.h"   // (shared/plat: the cpu check's child)
#include <sys/stat.h>
#include <SDL3/SDL.h>
#include "syshost_paths.h"
#include "syshost_setup.h"
#include "syshost_movie_loop.h"
#include "gfxhost_screen.h"
// The AAA theme's loading loop (sys-host CONTRACTS 4.14.1, gfx-host §1.39): the player lives in libsyshost_movie.a,
// which a port links only if it plays movies, so its calls are weak here: a port without it links unchanged and
// shows the pixel art in both themes.
#if defined(__ELF__)
#pragma weak syshost_movie_loop_open
#pragma weak syshost_movie_loop_frame
#pragma weak syshost_movie_loop_close
#define NXGLUE_SETUP__LOOP 1
#else
#define NXGLUE_SETUP__LOOP 0
#endif
// The per-box movie transcode (sys-host CONTRACTS 4.14.2): one CALL phase after the game code, "Preparing movies for
// this PC", when the port links libsyshost_movie.a (weak, like the loop player). Its cache is <data_dir>/movie-transcode,
// handed to the movie HLE as a typed value (syshost_movie_transcode_use; never the environment, owner 12-06).
#include "syshost_movie_transcode.h"
#if defined(__ELF__)
#pragma weak syshost_movie_transcode_plan
#pragma weak syshost_movie_transcode_run
#pragma weak syshost_movie_transcode_use
#define NXGLUE_SETUP__TC 1
#else
#define NXGLUE_SETUP__TC 0
#endif
#include "settings_desc.h"

// ---- the setup's own settings rows (static list: the aggregator stores the values)
#define NXGLUE_SETUP_LIST_NO_JOBS 1u   // leave Build speed out (the port aggregates sys-host's list, which has it)
static const SetdescChoice nxglue_setup__jobs_ch[] = {{0, "Auto", "auto"}, {1, "Quiet", "quiet"}, {2, "Fastest", "fastest"}};
static const SetdescItem nxglue_setup__items[] = {
    {sizeof(SetdescItem), 1, SETDESC_ENUM, SETDESC_F_RESTART | SETDESC_F_SETUP, SETDESC_AUD_PLAYER, 103, "setup_jobs",
     "SETUP_JOBS", "Build speed", "system",
     "How many compile jobs the game code build runs: Auto = what memory allows (at most 4 without a fan), Quiet = half the cores, Fastest = every core memory allows",
     NULL, 0, 2, 1, 0, 0, nxglue_setup__jobs_ch, 3, NULL, NULL, NULL, NULL},
    {sizeof(SetdescItem), 2, SETDESC_BOOL, SETDESC_F_SETUP, SETDESC_AUD_PLAYER, 104, "setup_music", "SETUP_MUSIC",
     "Setup music", "system", "Music on the setup screens (Spacebar or the pad's Y mutes it there)", NULL, 0, 1, 1, 1, 0,
     NULL, 0, NULL, NULL, NULL, NULL},
};
static inline const SetdescList *nxglue_setup_settings(uint32_t flags) {
    static SetdescList all = {sizeof(SetdescList), NXGLUE_ABI, "port", "setup", NULL, nxglue_setup__items, 2,
                              sizeof(SetdescItem), NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
    static SetdescList no_jobs = {sizeof(SetdescList), NXGLUE_ABI, "port", "setup", NULL, nxglue_setup__items + 1, 1,
                                  sizeof(SetdescItem), NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
    return (flags & NXGLUE_SETUP_LIST_NO_JOBS) ? &no_jobs : &all;
}

// ---- one run of the setup screens
#define NXGLUE_SETUP_F_DESKTOP 1u   // Back + Start quits (desktop); on Batocera / ROCKNIX the OS owns that chord
typedef struct NxglueSetupRun {
    uint32_t size, flags;
    struct GfxhostInstance *inst;
    const SyshostSetupPort *port;
    const SyshostSetupCfg *cfg;          // may be NULL
    void *user;
    void (*open_window)(void *user);     // the window and the device (gfxhost window open): before the first frame
    SDL_Window *(*window)(void *user);   // pointer scale (pixel density); NULL: 1
    uint32_t music;                      // 1: play the music (the port's setup_music, and not an audio-off run)
    void (*music_changed)(void *user, uint32_t on);   // Y / Space: the port stores setup_music
    int (*quit_signalled)(void *user);   // SIGTERM / SIGINT seen (NULL: none)
    const char *shots;                   // tests: a folder; each new page is saved as NN-<page>[-<problem>].png
    void (*log)(void *user, const char *line);        // NULL: stderr
} NxglueSetupRun;

static inline void nxglue_setup__log(const NxglueSetupRun *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static inline void nxglue_setup__log(const NxglueSetupRun *r, const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (r->log) r->log(r->user, b);
    else fprintf(stderr, "%s\n", b);
}

// ---- music: decoded on a worker (sys-host), looped sample-exactly from the audio callback, muted with a 60 ms ramp
typedef struct NxglueSetupMusic {
    SyshostSetupMusic m;
    SDL_AudioStream *stream;
    SDL_Thread *thread;
    SDL_AtomicInt want_on, stop, ready;
    uint64_t pos;                        // the next frame
    float gain;                          // ramps toward want_on (audio thread only)
    int audio;                           // the audio subsystem was started here
    int16_t buf[4096];
} NxglueSetupMusic;
static inline void SDLCALL nxglue_setup__music_cb(void *u, SDL_AudioStream *s, int additional, int total) {
    (void)total;
    NxglueSetupMusic *M = (NxglueSetupMusic *)u;
    const uint32_t ch = M->m.channels;
    const float step = 1.0f / (0.060f * (float)M->m.rate);
    while (additional > 0) {
        int frames = (int)(sizeof M->buf / sizeof M->buf[0] / ch);
        if (frames * (int)(ch * 2) > additional) frames = additional / (int)(ch * 2);
        if (frames <= 0) break;
        const float target = SDL_GetAtomicInt(&M->want_on) ? 1.0f : 0.0f;
        for (int i = 0; i < frames; i++) {
            if (M->gain < target) M->gain = M->gain + step > target ? target : M->gain + step;
            else if (M->gain > target) M->gain = M->gain - step < target ? target : M->gain - step;
            const int16_t *src = M->m.pcm + M->pos * ch;
            for (uint32_t c = 0; c < ch; c++) M->buf[i * ch + c] = (int16_t)((float)src[c] * M->gain);
            if (++M->pos >= M->m.frames) M->pos = 0;   // (the loop: the last frame is followed by the first)
        }
        SDL_PutAudioStreamData(s, M->buf, frames * (int)(ch * 2));
        additional -= frames * (int)(ch * 2);
    }
}
static inline int SDLCALL nxglue_setup__music_thread(void *u) {
    NxglueSetupMusic *M = (NxglueSetupMusic *)u;
    M->m.size = sizeof M->m;
    if (syshost_setup_music(&M->m) != SYSHOST_SETUP_OK || SDL_GetAtomicInt(&M->stop)) return 1;
    SDL_AudioSpec spec = {SDL_AUDIO_S16, (int)M->m.channels, (int)M->m.rate};
    M->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nxglue_setup__music_cb, M);
    if (!M->stream) return 1;
    SDL_SetAtomicInt(&M->ready, 1);
    if (!SDL_GetAtomicInt(&M->stop)) SDL_ResumeAudioStreamDevice(M->stream);
    return 0;
}
static inline void nxglue_setup__music_start(NxglueSetupMusic *M, uint32_t on) {
    memset(M, 0, sizeof *M);
    SDL_SetAtomicInt(&M->want_on, on ? 1 : 0);
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return;   // (main thread; no audio device: silent setup)
    M->audio = 1;
    M->thread = SDL_CreateThread(nxglue_setup__music_thread, "setup-music", M);
}
static inline void nxglue_setup__music_end(NxglueSetupMusic *M) {
    SDL_SetAtomicInt(&M->stop, 1);
    if (M->thread) { int rc; SDL_WaitThread(M->thread, &rc); M->thread = NULL; }
    if (M->stream) {
        SDL_SetAtomicInt(&M->want_on, 0);   // (fade out: 60 ms ramp, then the stream goes)
        SDL_Delay(90);
        SDL_DestroyAudioStream(M->stream);
        M->stream = NULL;
    }
    if (M->audio) SDL_QuitSubSystem(SDL_INIT_AUDIO), M->audio = 0;
}

// ---- view copy (engine -> screen library)
typedef struct NxglueSetupScreen {
    GfxhostScreenView v;
    GfxhostScreenItem items[SYSHOST_SETUP_ROWS];
    GfxhostScreenProgress prog;
    const char *body[SYSHOST_SETUP_BODY];
    char footer[SYSHOST_SETUP_TEXT + 24];
} NxglueSetupScreen;
static inline uint32_t nxglue_setup__icon(uint32_t i) {
    switch (i) {
    case SYSHOST_SETUP_ICON_FOLDER: return GFXHOST_SCREEN_ICON_FOLDER;
    case SYSHOST_SETUP_ICON_UP: return GFXHOST_SCREEN_ICON_UP;
    case SYSHOST_SETUP_ICON_DRIVE: return GFXHOST_SCREEN_ICON_DRIVE;
    case SYSHOST_SETUP_ICON_GAME: return GFXHOST_SCREEN_ICON_GAME;
    default: return GFXHOST_SCREEN_ICON_NONE;
    }
}
static inline uint64_t nxglue_setup__elapsed_ms(const char *t) {   // "m:ss" or "h:mm:ss"
    unsigned a = 0, b = 0, c = 0;
    int n = sscanf(t, "%u:%u:%u", &a, &b, &c);
    return n == 3 ? ((uint64_t)a * 3600 + b * 60 + c) * 1000 : n == 2 ? ((uint64_t)a * 60 + b) * 1000 : 0;
}
static inline void nxglue_setup__copy(NxglueSetupScreen *S, const SyshostSetupView *e, uint32_t music_on) {
    memset(S, 0, sizeof *S);
    GfxhostScreenView *v = &S->v;
    v->size = sizeof *v;
    v->layout = e->layout == SYSHOST_SETUP_LAYOUT_FULL ? GFXHOST_SCREEN_FULL : GFXHOST_SCREEN_PANEL;
    v->page = e->page << 8 | (e->problem & 0xff);
    v->flags = GFXHOST_SCREEN_V_CURSOR;   // the engine owns the absolute cursor (its 32-row window moves under it)
    if (e->page == SYSHOST_SETUP_PG_PROBLEM || e->page == SYSHOST_SETUP_PG_FAILED) v->flags |= GFXHOST_SCREEN_V_ERROR;
    v->title = e->title;
    for (uint32_t i = 0; i < e->n_body && i < SYSHOST_SETUP_BODY; i++) S->body[i] = e->body[i];
    v->body = S->body, v->n_body = e->n_body < SYSHOST_SETUP_BODY ? e->n_body : SYSHOST_SETUP_BODY;
    uint32_t n = e->n_rows < SYSHOST_SETUP_ROWS ? e->n_rows : SYSHOST_SETUP_ROWS;
    for (uint32_t i = 0; i < n; i++) {
        const SyshostSetupViewRow *r = &e->rows[i];
        GfxhostScreenItem *it = &S->items[i];
        it->id = (int32_t)(e->row_first + i);
        it->label = r->text;
        it->icon = nxglue_setup__icon(r->icon);
        it->kind = r->icon == SYSHOST_SETUP_ICON_OPTION ? GFXHOST_SCREEN_ITEM_OPTION
                 : r->icon == SYSHOST_SETUP_ICON_ACTION || r->icon == SYSHOST_SETUP_ICON_NONE ? GFXHOST_SCREEN_ITEM_ACTION
                 : GFXHOST_SCREEN_ITEM_ENTRY;
        it->value = r->value[0] ? r->value : NULL;
        if (r->flags & SYSHOST_SETUP_ROW_DISABLED) it->flags |= GFXHOST_SCREEN_IF_DISABLED;
        if (r->flags & SYSHOST_SETUP_ROW_REBUILD) it->flags |= GFXHOST_SCREEN_IF_REBUILD;
        if ((int32_t)(e->row_first + i) == e->cursor && e->help[0]) it->help = e->help;
    }
    v->items = S->items, v->n_items = n;
    v->cursor = e->cursor >= 0 ? e->cursor - (int32_t)e->row_first : -1;
    if (e->progress_permille >= 0) {
        S->prog.permille = e->progress_permille;
        S->prog.phase_label = e->phase[0] ? e->phase : NULL;
        S->prog.count = e->count[0] ? e->count : NULL;
        S->prog.eta = e->eta[0] ? e->eta : NULL;
        S->prog.elapsed_ms = nxglue_setup__elapsed_ms(e->elapsed);
        v->progress = &S->prog;
    }
    snprintf(S->footer, sizeof S->footer, "%s%sY music %s", e->footer, e->footer[0] ? "  " : "", music_on ? "off" : "on");
    v->footer = S->footer;
}
static inline const char *nxglue_setup__page_name(uint32_t pg) {
    static const char *const n[] = {"", "welcome", "scanning", "found", "pick", "problem", "options", "review", "building",
                                    "cancel", "resume", "failed", "done", "details", "update", "busy"};
    return pg < sizeof n / sizeof n[0] ? n[pg] : "page";
}

// ---- input (SDL -> screen library)
typedef struct NxglueSetupInput {
    SDL_Gamepad *pads[8];
    uint32_t keys, music_toggle;
    GfxhostScreenPointer ptr;
    char text[1024];
    int has_text;
} NxglueSetupInput;
static inline void nxglue_setup__pad_open(NxglueSetupInput *I, SDL_JoystickID id) {
    for (int i = 0; i < 8; i++) if (I->pads[i] && SDL_GetGamepadID(I->pads[i]) == id) return;
    for (int i = 0; i < 8; i++) if (!I->pads[i]) { I->pads[i] = SDL_OpenGamepad(id); return; }
}
static inline void nxglue_setup__poll(const NxglueSetupRun *r, NxglueSetupInput *I, GfxhostPadState *pad) {
    I->keys = 0, I->music_toggle = 0, I->has_text = 0;
    I->ptr.wheel = 0, I->ptr.text = NULL;
    float dens = 1.0f;
    SDL_Window *w = r->window ? r->window(r->user) : NULL;
    if (w) dens = SDL_GetWindowPixelDensity(w);
    if (dens <= 0) dens = 1.0f;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: I->keys |= GFXHOST_SCREEN_KEY_QUIT; break;
        case SDL_EVENT_GAMEPAD_ADDED: nxglue_setup__pad_open(I, e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            for (int i = 0; i < 8; i++)
                if (I->pads[i] && SDL_GetGamepadID(I->pads[i]) == e.gdevice.which) SDL_CloseGamepad(I->pads[i]), I->pads[i] = NULL;
            break;
        case SDL_EVENT_KEY_DOWN: {
            const SDL_Keymod mod = e.key.mod;
            switch (e.key.scancode) {
            case SDL_SCANCODE_UP: I->keys |= GFXHOST_SCREEN_KEY_UP; break;
            case SDL_SCANCODE_DOWN: I->keys |= GFXHOST_SCREEN_KEY_DOWN; break;
            case SDL_SCANCODE_LEFT: I->keys |= GFXHOST_SCREEN_KEY_LEFT; break;
            case SDL_SCANCODE_RIGHT: I->keys |= GFXHOST_SCREEN_KEY_RIGHT; break;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: if (!e.key.repeat) I->keys |= GFXHOST_SCREEN_KEY_ENTER; break;
            case SDL_SCANCODE_SPACE: if (!e.key.repeat) I->music_toggle = 1; break;   // (Space mutes)
            case SDL_SCANCODE_BACKSPACE: case SDL_SCANCODE_ESCAPE: if (!e.key.repeat) I->keys |= GFXHOST_SCREEN_KEY_BACK; break;
            case SDL_SCANCODE_HOME: I->keys |= GFXHOST_SCREEN_KEY_HOME; break;
            case SDL_SCANCODE_END: I->keys |= GFXHOST_SCREEN_KEY_END; break;
            case SDL_SCANCODE_PAGEUP: I->keys |= GFXHOST_SCREEN_KEY_PGUP; break;
            case SDL_SCANCODE_PAGEDOWN: I->keys |= GFXHOST_SCREEN_KEY_PGDN; break;
            // (Tab / V / F1: the terse / verbose view, row 93; the pad's X does it too outside the picker, in the engine)
            case SDL_SCANCODE_TAB: case SDL_SCANCODE_F1: if (!e.key.repeat) I->keys |= GFXHOST_SCREEN_KEY_DETAILS; break;
            case SDL_SCANCODE_INSERT: case SDL_SCANCODE_F2: if (!e.key.repeat) I->keys |= GFXHOST_SCREEN_KEY_X; break;
            case SDL_SCANCODE_F3: case SDL_SCANCODE_M: if (!e.key.repeat) I->music_toggle = 1; break;
            case SDL_SCANCODE_H: case SDL_SCANCODE_F4: if (!e.key.repeat) I->keys |= GFXHOST_SCREEN_KEY_HIDDEN; break;
            case SDL_SCANCODE_Q: if (mod & SDL_KMOD_CTRL) I->keys |= GFXHOST_SCREEN_KEY_QUIT; break;
            case SDL_SCANCODE_V:   // Ctrl+V pastes a path; V alone is the view key (above)
                if ((mod & SDL_KMOD_CTRL) && SDL_HasClipboardText()) {
                    char *t = SDL_GetClipboardText();
                    if (t && *t) snprintf(I->text, sizeof I->text, "%s", t), I->has_text = 1;
                    SDL_free(t);
                } else if (!(mod & SDL_KMOD_CTRL) && !e.key.repeat) I->keys |= GFXHOST_SCREEN_KEY_DETAILS;
                break;
            default: break;
            }
            break;
        }
        case SDL_EVENT_DROP_FILE:
            if (e.drop.data) snprintf(I->text, sizeof I->text, "%s", e.drop.data), I->has_text = 1;
            break;
        case SDL_EVENT_MOUSE_MOTION: I->ptr.x = (int32_t)(e.motion.x * dens), I->ptr.y = (int32_t)(e.motion.y * dens); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
            const uint32_t b = e.button.button == SDL_BUTTON_LEFT ? 1u : e.button.button == SDL_BUTTON_RIGHT ? 2u : 0u;
            I->ptr.x = (int32_t)(e.button.x * dens), I->ptr.y = (int32_t)(e.button.y * dens);
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) I->ptr.buttons |= b; else I->ptr.buttons &= ~b;
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: I->ptr.wheel += (int32_t)(e.wheel.y > 0 ? 1 : e.wheel.y < 0 ? -1 : 0); break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: I->ptr.x = I->ptr.y = -1; break;
        default: break;
        }
    }
    if (r->quit_signalled && r->quit_signalled(r->user)) I->keys |= GFXHOST_SCREEN_KEY_QUIT;
    memset(pad, 0, sizeof *pad);
    pad->size = sizeof *pad;
    for (int i = 0; i < 8; i++) {
        SDL_Gamepad *g = I->pads[i];
        if (!g) continue;
        for (int b = 0; b < 15; b++) if (SDL_GetGamepadButton(g, (SDL_GamepadButton)b)) pad->buttons |= 1u << b;   // (GFXHOST_PAD_* = SDL's order)
        if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) pad->buttons |= GFXHOST_PAD_LTRIGGER;
        if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000) pad->buttons |= GFXHOST_PAD_RTRIGGER;
        const int lx = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), ly = -(int)SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
        if (!pad->lx && (lx > 8000 || lx < -8000)) pad->lx = lx < -32767 ? -32767 : lx;
        if (!pad->ly && (ly > 8000 || ly < -8000)) pad->ly = ly > 32767 ? 32767 : ly;
    }
    I->ptr.size = sizeof I->ptr;
    if (I->has_text) I->ptr.text = I->text;
}

// ---- the frame-player's clock (v0.3.0 row 36): the loop runs in step with the display. One tick is a whole number of
// the window's display refreshes (its rate up to 75 Hz: 60 Hz -> every refresh, 120 -> every 2nd, 144 -> every 2nd),
// so the art's 167 ms frames are held for an even run of refreshes; the old fixed 30 Hz loop gave a 2-1 refresh
// pattern on a 50 Hz TV and drifted against 59.94 Hz. Unknown rate (offscreen, dummy video): 60 Hz. The frames are
// decoded once before the first page (sys-host) and are one device image (gfx-host): a tick only picks one.
#define NXGLUE_SETUP__MAX_HZ 75u
#define NXGLUE_SETUP__DONE_MS 1500u   // (the done page stays up 1.5 s)
#define NXGLUE_SETUP__SHOT_MS 333u    // (a shot waits this long after a new page)
static inline uint64_t nxglue_setup__tick_ns(float *hz_out) {
    float hz = 0;
    int n = 0;
    SDL_Window **w = SDL_GetWindows(&n);
    SDL_DisplayID d = (w && n > 0) ? SDL_GetDisplayForWindow(w[0]) : 0;
    SDL_free(w);
    if (!d) d = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *m = d ? SDL_GetCurrentDisplayMode(d) : NULL;
    if (m && m->refresh_rate >= 20.0f && m->refresh_rate <= 1000.0f) hz = m->refresh_rate;
    if (hz <= 0) hz = 60.0f;
    uint32_t k = 1;
    while (hz / (float)k > (float)NXGLUE_SETUP__MAX_HZ + 0.5f) k++;
    if (hz_out) *hz_out = hz / (float)k;
    return (uint64_t)(1e9 * (double)k / (double)hz);
}
static inline uint32_t nxglue_setup__ticks(uint32_t ms, uint64_t tick_ns) {
    return (uint32_t)(((uint64_t)ms * 1000000ull + tick_ns - 1) / tick_ns);
}
// ---- the theme: the user's theme setting alone, gfx-host's [video] menu_theme (gfxhost_screen_theme, HOST_ABI 32: the
// value the in-game menu draws with; Pixel 0 default, AAA 1). No port list is read and the port supplies no theme file:
// AAA plays the library theme pack's loading loop themes/aaa/loading-loop.webm (installed beside the executable or in
// Contents/Resources: syshost_paths_resource; core/themes/themes.tsv) over the screens (private
// builds only while its licence is pending). The setup music is the same in both themes.
static inline uint32_t nxglue_setup__theme_aaa(const NxglueSetupRun *r) {
    return gfxhost_screen_theme(r->inst) == GFXHOST_SCREEN_THEME_AAA;
}
#define NXGLUE_SETUP__LOOP_FILE "themes/aaa/loading-loop.webm"
// AAA: open the loop (NULL: the pixel art stays, one line says why)
static inline SyshostMovieLoop *nxglue_setup__loop_open(const NxglueSetupRun *r) {
#if NXGLUE_SETUP__LOOP
    if (!syshost_movie_loop_open || !syshost_movie_loop_frame || !syshost_movie_loop_close) {
        nxglue_setup__log(r, "[setup] theme AAA: this build has no movie player (libsyshost_movie.a): the pixel art");
        return NULL;
    }
    char path[1200];
    if (!syshost_paths_resource(NXGLUE_SETUP__LOOP_FILE, NULL, path, sizeof path)) {   // (not installed: open says so)
        const char *base = SDL_GetBasePath();
        snprintf(path, sizeof path, "%s%s", base ? base : "", NXGLUE_SETUP__LOOP_FILE);
    }
    SyshostMovieLoop *l = NULL;
    int rc = syshost_movie_loop_open(path, 1920, 1080, &l);
    if (rc != SYSHOST_MOVIE_LOOP_OK || !l) {
        nxglue_setup__log(r, "[setup] theme AAA: the loading loop %s did not open (%d%s): the pixel art", path, rc,
                          rc == SYSHOST_MOVIE_LOOP_E_FILE ? ", not installed with the library theme pack or not a video"
                          : rc == SYSHOST_MOVIE_LOOP_E_FFMPEG ? ", no FFmpeg"
                          : rc == SYSHOST_MOVIE_LOOP_E_DECODER ? ", no decoder for it" : "");
        return NULL;
    }
    nxglue_setup__log(r, "[setup] theme AAA: loading loop %s", path);
    return l;
#else
    nxglue_setup__log(r, "[setup] theme AAA: no movie player on this platform: the pixel art");
    return NULL;
#endif
}
// each tick: the newest frame to the screen; a decode failure ends the loop and brings the art back
static inline void nxglue_setup__loop_tick(const NxglueSetupRun *r, SyshostMovieLoop **lp) {
#if NXGLUE_SETUP__LOOP
    if (!*lp) return;
    const uint8_t *px = NULL;
    uint32_t w = 0, h = 0, stride = 0;
    uint64_t seq = 0;
    int k = syshost_movie_loop_frame(*lp, &px, &w, &h, &stride, &seq);
    if (k == 1) gfxhost_screen_bg_stream(r->inst, px, w, h, stride, seq);
    else if (k < 0) {
        nxglue_setup__log(r, "[setup] theme AAA: the loading loop stopped (%d): the pixel art", k);
        gfxhost_screen_bg_stream(r->inst, NULL, 0, 0, 0, 0);
        syshost_movie_loop_close(*lp);
        *lp = NULL;
    }
#else
    (void)r, (void)lp;
#endif
}
static inline void nxglue_setup__loop_close(SyshostMovieLoop **lp) {
#if NXGLUE_SETUP__LOOP
    if (*lp) syshost_movie_loop_close(*lp);
#endif
    *lp = NULL;
}

// ---- the run: returns SYSHOST_SETUP_T_BOOT (start the game) or SYSHOST_SETUP_T_QUIT; < 0: the engine did not open
static inline int nxglue_setup_run(const NxglueSetupRun *r) {
    if (!r || r->size < sizeof *r || !r->inst || !r->port) return SYSHOST_SETUP_E_INVALID;
    SyshostSetup *s = NULL;
    int rc = syshost_setup_open(r->port, r->cfg, &s);
    if (rc != SYSHOST_SETUP_OK) { nxglue_setup__log(r, "[setup] the setup engine did not open (%d)", rc); return rc; }
    if (r->open_window) r->open_window(r->user);
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    SyshostSetupArt art = {.size = sizeof art};
    GfxhostScreenBg bg;
    memset(&bg, 0, sizeof bg);
    GfxhostScreenCfg sc = {sizeof sc, (r->flags & NXGLUE_SETUP_F_DESKTOP) ? GFXHOST_SCREEN_F_BACK_START_QUITS : 0u, NULL};
    if (syshost_setup_art(&art) == SYSHOST_SETUP_OK) {
        bg.size = sizeof bg, bg.w = art.w, bg.h = art.h, bg.n_frames = art.n_frames, bg.frame_ms = art.frame_ms;
        bg.scrim_permille = 700, bg.frames = art.frames;
        bg.safe = (GfxhostScreenRect){art.safe_x, art.safe_y, art.safe_w, art.safe_h};
        bg.crop43_x0 = art.crop43_x0, bg.crop43_x1 = art.crop43_x1;
        sc.bg = &bg;
    } else nxglue_setup__log(r, "[setup] the background art did not decode: plain background");
    uint32_t vr = gfxhost_screen_begin(r->inst, &sc);
    if (vr != 0) nxglue_setup__log(r, "[setup] gfxhost_screen_begin: %u", vr);
    SyshostMovieLoop *loop = nxglue_setup__theme_aaa(r) ? nxglue_setup__loop_open(r) : NULL;   // (Pixel: never opened)
    static NxglueSetupMusic M;
    uint32_t music_on = r->music ? 1u : 0u;
    nxglue_setup__music_start(&M, music_on);
    float tick_hz = 0;
    const uint64_t tick_ns = nxglue_setup__tick_ns(&tick_hz);
    const uint32_t done_ticks = nxglue_setup__ticks(NXGLUE_SETUP__DONE_MS, tick_ns), shot_ticks = nxglue_setup__ticks(NXGLUE_SETUP__SHOT_MS, tick_ns);
    nxglue_setup__log(r, "[setup] screens: art %ux%u x%u of %u ms, music %s, loop %.2f Hz", art.w, art.h, art.n_frames, art.frame_ms,
                      music_on ? "on" : "off", (double)tick_hz);
    static NxglueSetupInput I;
    memset(&I, 0, sizeof I);
    {   // the pads already connected
        int n = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&n);
        for (int i = 0; i < n; i++) nxglue_setup__pad_open(&I, ids[i]);
        SDL_free(ids);
    }
    static SyshostSetupView ev;
    static NxglueSetupScreen S;
    uint32_t last_seq = UINT32_MAX, last_page = 0, shot_wait = 0, nshot = 0, shown_music = 2, linger = 0;
    uint64_t last_show = 0;
    int32_t last_cursor = INT32_MIN;
    uint32_t t = SYSHOST_SETUP_T_RUN;
    uint64_t next = SDL_GetTicksNS();
    char shot[1100];
    for (;;) {
        GfxhostPadState pad;
        nxglue_setup__poll(r, &I, &pad);
        GfxhostScreenOut out = {.size = sizeof out};
        gfxhost_screen_input(r->inst, &pad, I.keys, &I.ptr, &out);
        SyshostSetupNav nav = {sizeof nav, 0, -1, 0, NULL};
        switch (out.event) {
        case GFXHOST_SCREEN_EV_ACTIVATE: nav.select = out.item, nav.activate = 1; break;
        case GFXHOST_SCREEN_EV_CHANGE: nav.select = out.item, nav.events = out.delta < 0 ? SYSHOST_SETUP_NAV_LEFT : SYSHOST_SETUP_NAV_RIGHT; break;
        case GFXHOST_SCREEN_EV_MOVE: nav.select = out.item; break;
        case GFXHOST_SCREEN_EV_BACK: nav.events = SYSHOST_SETUP_NAV_BACK; break;
        case GFXHOST_SCREEN_EV_DETAILS: nav.events = SYSHOST_SETUP_NAV_DETAILS; break;
        case GFXHOST_SCREEN_EV_X: nav.events = SYSHOST_SETUP_NAV_X; break;
        case GFXHOST_SCREEN_EV_Y: I.music_toggle = 1; break;   // (the pad's Y mutes)
        case GFXHOST_SCREEN_EV_HIDDEN: nav.events = SYSHOST_SETUP_NAV_HIDDEN; break;
        case GFXHOST_SCREEN_EV_QUIT: nav.events = SYSHOST_SETUP_NAV_QUIT; break;
        case GFXHOST_SCREEN_EV_TEXT: nav.path = out.text; break;
        default: break;
        }
        if (I.music_toggle) {
            music_on = !music_on;
            SDL_SetAtomicInt(&M.want_on, (int)music_on);
            if (r->music_changed) r->music_changed(r->user, music_on);
            nxglue_setup__log(r, "[setup] music %s", music_on ? "on" : "off");
        }
        if (nav.events || nav.select >= 0 || nav.path) syshost_setup_input(s, &nav);
        const uint64_t now = SDL_GetTicksNS();
        memset(&ev, 0, sizeof ev);
        ev.size = sizeof ev;
        t = syshost_setup_tick(s, 0, &ev);   // (0: the engine's own monotonic clock, which its open and worker use too)
        // (a new page or row, the cursor, the music hint; the bar, counts and timers every 250 ms)
        if (ev.seq != last_seq || ev.cursor != last_cursor || music_on != shown_music || now - last_show > 250000000ull) {
            nxglue_setup__copy(&S, &ev, music_on);
            gfxhost_screen_show(r->inst, &S.v);
            if (ev.seq != last_seq && (ev.page != last_page || ev.page == SYSHOST_SETUP_PG_PROBLEM || ev.page == SYSHOST_SETUP_PG_PICK)) shot_wait = shot_ticks;
            last_seq = ev.seq, last_cursor = ev.cursor, last_page = ev.page, shown_music = music_on, last_show = now;
        }
        const char *sp = NULL;
        if (shot_wait && !--shot_wait && r->shots) {
            if (ev.page == SYSHOST_SETUP_PG_PROBLEM)
                snprintf(shot, sizeof shot, "%s/%02u-%s-%u.png", r->shots, nshot++, nxglue_setup__page_name(ev.page), ev.problem);
            else snprintf(shot, sizeof shot, "%s/%02u-%s.png", r->shots, nshot++, nxglue_setup__page_name(ev.page));
            sp = shot;
            nxglue_setup__log(r, "[setup] shot %s", shot);
        }
        nxglue_setup__loop_tick(r, &loop);
        gfxhost_screen_frame(r->inst, sp);
        // (the done page stays up 1.5 s before the game starts: the player sees it worked; the engine says boot at once)
        if (t == SYSHOST_SETUP_T_BOOT && !linger) linger = done_ticks, shot_wait = shot_wait ? shot_wait : shot_ticks;
        if (t == SYSHOST_SETUP_T_QUIT || (linger && !--linger)) break;
        next += tick_ns;   // (the display's rate, or a whole fraction of it: see nxglue_setup__tick_ns)
        const uint64_t now2 = SDL_GetTicksNS();
        if (next > now2) SDL_DelayNS(next - now2);
        else next = now2;
    }
    nxglue_setup__loop_close(&loop);
    gfxhost_screen_end(r->inst);
    nxglue_setup__music_end(&M);
    for (int i = 0; i < 8; i++) if (I.pads[i]) SDL_CloseGamepad(I.pads[i]), I.pads[i] = NULL;
    syshost_setup_close(s);
    syshost_setup_assets_free();
    nxglue_setup__log(r, "[setup] screens done: %s", t == SYSHOST_SETUP_T_BOOT ? "boot" : "quit");
    return (int)t;
}

// ---- the port's side of setup in one call (dup-fix B2 row 3d, 11-21): its facts, the standard game code phase and
// the boot decision. This is the generic part of the first setup port's setup file (S4, 11-19; that file keeps its facts
// table); the builder folders follow setup S5b (one shared ports/.nxbuilder/ beside the port folders). A port fills
// NxglueSetupGame, its window / music / quit hooks in an NxglueSetupRun, and calls nxglue_setup_boot before it boots.
// The game code phase runs guest-lifter's tools/gamebuild from the builder (CONTRACTS r8): no port carries its own
// build code. Not on Windows yet: the engine and the builder are POSIX (v0.4.0).
#define NXGLUE_SETUP_MAX_PHASES 8u
typedef struct NxglueSetupGame {
    uint32_t size, flags;
    const char *game;                     // display name
    const char *app_version;              // shown on the details page (NULL: lib_id)
    const char *lib_id;                   // the GAMELIB_ID this exe needs
    SyshostDumpExpect expect;             // title id, build ids, exefs parts, romfs marker + floor
    const char *const *version_names;     // one label per expect.build_ids entry
    const char *data_dir;                 // the port's data folder (the library, the journal, the work folder)
    const char *lib_name;                 // the game library's file name in data_dir
    const char *profile;                  // gamebuild.profile (NULL or "": <exe folder>/gamebuild.profile)
    const char *builder;                  // a builder folder searched first (a dev tree: the port's NXGLUE_DEBUG_TEST=gamebuild.builder)
    SyshostSetupHints hints;              // size 0: the engine's defaults; .seconds: one entry per phase (extra first)
    const SyshostSetupPhase *extra;       // the port's own phases before the game code (CALL: e.g. a RomFS image)
    uint32_t n_extra;                     // at most NXGLUE_SETUP_MAX_PHASES - 1
    void *ctx;                            // SyshostSetupPort.ctx (what the extra phases get)
    const SetdescList *const *lists;      // the port's wrapped settings lists (SyshostSetupPort.lists)
    uint32_t n_lists;
} NxglueSetupGame;

typedef struct NxglueSetupBoot {
    char dump_dir[1200];                  // the game files to boot from
    char lib[1200];                       // the game library to load
    uint32_t screens;                     // 1: the screens ran (save the ini, re-read any settings snapshot)
} NxglueSetupBoot;

typedef struct NxglueSetupState {
    SyshostSetupPort port;
    SyshostSetupCfg cfg;
    SyshostSetupPhase phases[NXGLUE_SETUP_MAX_PHASES + 2];   // (+2: the movie transcode and graphics phases after the game code)
    const char *code_argv[20];
    const char *builder_dirs[5];
    char lib[1200], profile[1100], dirs[4][1100], dump[1100];
    void (*log)(void *user, const char *line);
    void *user;
    // the movie transcode phase: its cache folder, the dump its last plan was for and that plan's count
    char tc_out[1100], tc_dump[1100];
    int tc_plan;
    SyshostSetupHints hints;                         // the port's hints with one more seconds entry (the movie phase)
    uint32_t seconds[NXGLUE_SETUP_MAX_PHASES + 2];
} NxglueSetupState;
static inline NxglueSetupState *nxglue_setup__state(void) { static NxglueSetupState st; return &st; }
// The dump in use: the journal's before the screens, then each folder the player picks ("" unknown). For extra phases.
static inline const char *nxglue_setup_dump(void) { return nxglue_setup__state()->dump; }

static inline void nxglue_setup__cfg_log(void *user, const char *line);
// ---- the movie transcode phase. needed(): only while the dump is known (the setup screens: a first setup, an update, a
// rebuild), so a plain boot never probes FFmpeg; the plan is kept per dump. A game file read in place (no romfs/ folder)
// has nothing to scan: not needed.
static inline void nxglue_setup__tc_progress(void *u, uint64_t done, uint64_t total, const char *step) {
    const SyshostSetupIo *io = (const SyshostSetupIo *)u;
    if (io->progress) io->progress(io, done, total, step);
}
static inline int nxglue_setup__tc_cancelled(void *u) {
    const SyshostSetupIo *io = (const SyshostSetupIo *)u;
    return io->cancelled ? io->cancelled(io) : 0;
}
static inline void nxglue_setup__tc_log(void *u, const char *line) {
    const SyshostSetupIo *io = (const SyshostSetupIo *)u;
    if (io && io->log) io->log(io, line);
    else nxglue_setup__cfg_log(nxglue_setup__state(), line);
}
static inline int nxglue_setup__tc_romfs(const NxglueSetupState *st, char *out, size_t n) {
    if (!st->dump[0] || (size_t)snprintf(out, n, "%s/romfs", st->dump) >= n) return 0;
    struct stat sb;
    return stat(out, &sb) == 0 && S_ISDIR(sb.st_mode);
}
static inline int nxglue_setup__tc_needed(void *ctx) {
    (void)ctx;
    NxglueSetupState *st = nxglue_setup__state();
    char romfs[1200], why[256];
    if (!NXGLUE_SETUP__TC || !syshost_movie_transcode_plan || !nxglue_setup__tc_romfs(st, romfs, sizeof romfs)) return 0;
    if (strcmp(st->tc_dump, st->dump) != 0) {
        SyshostMovieTranscode t = {.size = sizeof t, .romfs_dir = romfs, .out_dir = st->tc_out, .log = nxglue_setup__tc_log};
        why[0] = 0;
        st->tc_plan = syshost_movie_transcode_plan(&t, why, sizeof why);
        snprintf(st->tc_dump, sizeof st->tc_dump, "%s", st->dump);
        char line[400];
        snprintf(line, sizeof line, "[setup] movies: %d to prepare for this PC%s%s", st->tc_plan, why[0] ? ": " : "", why);
        nxglue_setup__cfg_log(st, line);
    }
    return st->tc_plan > 0;
}
static inline uint32_t nxglue_setup__tc_run(void *ctx, const SyshostSetupIo *io, char *why, size_t n) {
    (void)ctx;
    NxglueSetupState *st = nxglue_setup__state();
    char romfs[1200];
    if (!NXGLUE_SETUP__TC || !syshost_movie_transcode_run || !nxglue_setup__tc_romfs(st, romfs, sizeof romfs)) return 0;
    SyshostMovieTranscode t = {.size = sizeof t, .romfs_dir = romfs, .out_dir = st->tc_out, .user = (void *)io,
                               .progress = nxglue_setup__tc_progress, .cancelled = nxglue_setup__tc_cancelled,
                               .log = nxglue_setup__tc_log};
    int rc = syshost_movie_transcode_run(&t, why, n);
    st->tc_dump[0] = 0;   // plan again (a cancelled run resumes from the manifest)
    if (rc >= 0) return SYSHOST_SETUP_OK;
    return (uint32_t)(rc == SYSHOST_MOVIE_TC_E_CANCELLED ? SYSHOST_SETUP_E_CANCELLED : SYSHOST_SETUP_E_FAILED);
}

// ---- the graphics phase (gfx-host CONTRACTS §1.31, owner 12-11): "Preparing graphics", after the game code (and the
// movies). Every pipeline of the port's shipped variant list and the player's own list, built with this box's driver
// into the pipeline cache from the player's game files. Skippable: the game then finishes it in the background at its
// first launch (with an on-screen line), as it does after a new GPU or driver. needed(): only while the dump is known
// (the setup screens), and only when gfx-host says this GPU and driver lack them (a port without a list and a new player:
// nothing to prepare, no step).
static inline int nxglue_setup__gfx_needed(void *ctx) {
    (void)ctx;
    NxglueSetupState *st = nxglue_setup__state();
    char romfs[1200];
    if (!nxglue_setup__tc_romfs(st, romfs, sizeof romfs)) return 0;
    uint32_t n = gfxhost_prepare_needed(NULL);
    return n != 0u;   // (1: work; GFXHOST_E_DEVICE, no device yet: the step runs and finds out)
}
static inline void nxglue_setup__gfx_status(void *user, const GfxhostPrepareStatus *g) {
    const SyshostSetupIo *io = (const SyshostSetupIo *)user;
    if (io->progress) io->progress(io, g->done, g->total, NULL);
    if (io->size < sizeof *io || !io->detail) return;
    char line[160];
    snprintf(line, sizeof line, "Pipelines: %u of %u prepared (%u build threads)", g->done, g->total, g->builders);
    io->detail(io, 0, line);
    snprintf(line, sizeof line, "Shaders from: %.100s", g->archive && g->archive[0] ? g->archive : "-");
    io->detail(io, 1, line);
    char extra[64] = "";
    if (g->missing || g->failed) snprintf(extra, sizeof extra, " (%u not in the game files, %u refused)", g->missing, g->failed);
    snprintf(line, sizeof line, "Pipeline cache: %.1f MB%s", (double)g->cache_bytes / 1048576.0, extra);
    io->detail(io, 2, line);
}
static inline uint32_t nxglue_setup__gfx_run(void *ctx, const SyshostSetupIo *io, char *why, size_t n) {
    (void)ctx, (void)why, (void)n;
    NxglueSetupState *st = nxglue_setup__state();
    char romfs[1200];
    if (!nxglue_setup__tc_romfs(st, romfs, sizeof romfs)) return SYSHOST_SETUP_OK;
    GfxhostPrepareReq q = {.size = sizeof q, .kind = GFXHOST_PREPARE_SHADERS, .romfs = romfs, .ctx = (void *)io,
                           .flags = GFXHOST_PREPARE_F_INSTALL, .status = nxglue_setup__gfx_status, .cancelled = nxglue_setup__tc_cancelled};
    uint32_t r = gfxhost_prepare_run(NULL, &q, NULL, NULL);
    // stopped (Cancel, or Skip: the engine counts a skipped phase done); the game's launch finishes it in the background
    if (r == 0u && nxglue_setup__tc_cancelled((void *)io)) return (uint32_t)SYSHOST_SETUP_E_CANCELLED;
    if (r != 0u) {   // (GFXHOST_E_DEVICE no device, GFXHOST_E_BUSY: never a failed setup; the game prepares them in the background)
        char line[96];
        snprintf(line, sizeof line, "graphics: not prepared now (gfx-host %#x): the game prepares them", r);
        nxglue_setup__tc_log((void *)io, line);
    }
    return SYSHOST_SETUP_OK;
}

static inline void nxglue_setup__cfg_log(void *user, const char *line) {
    NxglueSetupState *st = (NxglueSetupState *)user;
    if (st->log) st->log(st->user, line);
    else fprintf(stderr, "%s\n", line);
}
static inline void nxglue_setup__chosen(void *user, const char *path) {
    NxglueSetupState *st = (NxglueSetupState *)user;
    snprintf(st->dump, sizeof st->dump, "%s", path);
}
static inline void nxglue_setup__take(NxglueSetupState *st, const SyshostSetupReport *r, NxglueSetupBoot *out) {
    snprintf(out->dump_dir, sizeof out->dump_dir, "%s", r->dump_dir);
    snprintf(out->lib, sizeof out->lib, "%s", r->lib[0] ? r->lib : st->lib);
    char line[2600];
    snprintf(line, sizeof line, "[setup] ready: game files %s, game code %s", out->dump_dir, out->lib);
    nxglue_setup__cfg_log(st, line);
}

// Fills the engine's port + cfg from g (and the run's log hook). 0 ok, SYSHOST_SETUP_E_INVALID.
static inline int nxglue_setup_prepare(const NxglueSetupGame *g, const NxglueSetupRun *run, const char *dump_arg) {
    if (!g || g->size < sizeof *g || !g->data_dir || !g->lib_name || !g->lib_id || g->n_extra >= NXGLUE_SETUP_MAX_PHASES)
        return SYSHOST_SETUP_E_INVALID;
    NxglueSetupState *st = nxglue_setup__state();
    memset(st, 0, sizeof *st);
    st->log = run ? run->log : NULL, st->user = run ? run->user : NULL;
    snprintf(st->lib, sizeof st->lib, "%s/%s", g->data_dir, g->lib_name);
    const char *base = SDL_GetBasePath();   // (the exe's folder, with its separator; NULL: unknown)
    if (!base) base = "";
    if (g->profile && *g->profile) snprintf(st->profile, sizeof st->profile, "%s", g->profile);
    else snprintf(st->profile, sizeof st->profile, "%sgamebuild.profile", base);
    uint32_t nb = 0;
    if (g->builder && *g->builder) snprintf(st->dirs[nb], sizeof st->dirs[nb], "%s", g->builder), nb++;
    if (*base) {   // the app's own builder/, then the boards' shared ports/.nxbuilder/ (exe in ports/<port>/ or a bin*/ below it)
        static const char *const rel[3] = {"builder", "../.nxbuilder", "../../.nxbuilder"};
        for (int i = 0; i < 3; i++) snprintf(st->dirs[nb], sizeof st->dirs[nb], "%s%s", base, rel[i]), nb++;
    }
    for (uint32_t i = 0; i < nb; i++) st->builder_dirs[i] = st->dirs[i];
    st->builder_dirs[nb] = NULL;
    static const char *const argv_tmpl[] = {"{builder}/bin/gamebuild", "--profile", NULL, "--dump", "{dump}", "--work", "{work}",
                                            "--out", "{lib}", "--id", "{id}", "--jobs", "{jobs}", "{resume}", "--progress", "{progress}",
                                            "--builder", "{builder}", NULL};
    for (size_t i = 0; i < sizeof argv_tmpl / sizeof argv_tmpl[0]; i++) st->code_argv[i] = argv_tmpl[i];
    st->code_argv[2] = st->profile;
    for (uint32_t i = 0; i < g->n_extra; i++) st->phases[i] = g->extra[i];
    st->phases[g->n_extra] = (SyshostSetupPhase){sizeof(SyshostSetupPhase), SYSHOST_SETUP_EXEC, SYSHOST_SETUP_PH_CODE | SYSHOST_SETUP_PH_RESUMABLE,
                                                 "code", "Recompiling the game code", NULL, st->code_argv, NULL, NULL};
    uint32_t n_phases = g->n_extra + 1;
    snprintf(st->tc_out, sizeof st->tc_out, "%s/movie-transcode", g->data_dir);
    if (NXGLUE_SETUP__TC && syshost_movie_transcode_plan && syshost_movie_transcode_run) {
        st->phases[n_phases++] = (SyshostSetupPhase){sizeof(SyshostSetupPhase), SYSHOST_SETUP_CALL, 0, "movies",
                                                     "Preparing movies for this PC", NULL, NULL, nxglue_setup__tc_run,
                                                     nxglue_setup__tc_needed};
        if (syshost_movie_transcode_use) syshost_movie_transcode_use(st->tc_out);
    }
    st->phases[n_phases++] = (SyshostSetupPhase){sizeof(SyshostSetupPhase), SYSHOST_SETUP_CALL, SYSHOST_SETUP_PH_SKIPPABLE,
                                                 "graphics", "Preparing graphics", NULL, NULL, nxglue_setup__gfx_run,
                                                 nxglue_setup__gfx_needed};
    const SyshostSetupHints *hints = g->hints.size ? &g->hints : NULL;
    if (hints && hints->seconds && n_phases > g->n_extra + 1) {   // the port's table has one entry per phase it knows
        st->hints = *hints;
        for (uint32_t i = 0; i < n_phases; i++) st->seconds[i] = i <= g->n_extra ? hints->seconds[i] : 120u;
        st->hints.seconds = st->seconds;
        hints = &st->hints;
    }
    st->port = (SyshostSetupPort){.size = sizeof st->port, .game = g->game, .app_version = g->app_version ? g->app_version : g->lib_id,
                                  .expect = g->expect, .version_names = g->version_names, .data_dir = g->data_dir,
                                  .lib_path = st->lib, .lib_id = g->lib_id, .phases = st->phases, .n_phases = n_phases,
                                  .hints = hints, .ctx = g->ctx, .lists = g->lists, .n_lists = g->n_lists};
    st->cfg = (SyshostSetupCfg){.size = sizeof st->cfg, .dump_dir = dump_arg, .builder_dirs = st->builder_dirs,
                                .target = NXPLAT_ZIG_TARGET,   // (the platform's, shared/plat nxplat.h)
                                .log = nxglue_setup__cfg_log, .user = st, .dump_chosen = nxglue_setup__chosen};
    return SYSHOST_SETUP_OK;
}
static inline const SyshostSetupPort *nxglue_setup_port(void) { return &nxglue_setup__state()->port; }
static inline const SyshostSetupCfg *nxglue_setup_cfg(void) { return &nxglue_setup__state()->cfg; }

// The start check of a library built on this machine (guest-lifter CONTRACTS r14): with <lib>.cpu next to it (gamebuild
// wrote it: the CPU flags it was built for), run `{builder}/bin/gamebuild --check-cpu <lib>` from the first builder
// folder that has it. 0 ok (also: no <lib>.cpu = a make / older build, no builder); 10 this CPU maps to other
// flags now, 11 the library needs features this CPU lacks (a ports folder moved to another machine): both rebuild.
static inline int nxglue_setup__is_file(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0 && S_ISREG(sb.st_mode);
}
static inline int nxglue_setup__check_cpu(NxglueSetupState *st, const char *lib) {
    char cpu[1300], tool[1200];
    size_t ln = strlen(lib);
    if (ln + 5 > sizeof cpu) return 0;   // a path this long cannot be a library we wrote a .cpu next to
    memcpy(cpu, lib, ln), memcpy(cpu + ln, ".cpu", 5);
    if (!nxglue_setup__is_file(cpu)) return 0;
    tool[0] = 0;
    for (uint32_t i = 0; st->builder_dirs[i]; i++) {
        snprintf(tool, sizeof tool, "%s/bin/gamebuild" NXPLAT_EXE, st->builder_dirs[i]);
        if (nxglue_setup__is_file(tool)) break;
        tool[0] = 0;
    }
    if (!tool[0]) { nxglue_setup__cfg_log(st, "[setup] cpu check skipped: no builder with bin/gamebuild"); return 0; }
    const char *argv[] = {tool, "--check-cpu", lib, NULL};
    NxplatSpawn so = {.keep_stderr = true};   // (stdout to the null device, stderr stays ours)
    NxplatProc pid = nxplat_spawn(argv, &so);
    if (!pid) return 0;
    NxplatExit status = {0};
    nxplat_proc_wait(pid, true, &status);
    int ec = status.signal ? 0 : status.code;
    char line[8400];
    snprintf(line, sizeof line, "[setup] cpu check of %s: %s (gamebuild --check-cpu exit %d)", lib,
             ec == 0 ? "ok" : ec == 10 ? "built for other CPU flags: rebuild" : ec == 11 ? "needs features this CPU lacks: rebuild" : "unknown answer, booting", ec);
    nxglue_setup__cfg_log(st, line);
    return ec == 10 || ec == 11 ? ec : 0;
}

// 1: boot from out (no window when the check says READY); 0: the player quit, or setup ended not ready;
// SYSHOST_SETUP_E_INVALID: a bad g / run. run: inst, flags, window, music, quit and log hooks (its port / cfg are ignored).
static inline int nxglue_setup_boot(const NxglueSetupGame *g, const NxglueSetupRun *run, const char *dump_arg, NxglueSetupBoot *out) {
    if (!run || run->size < sizeof *run || !out) return SYSHOST_SETUP_E_INVALID;
    memset(out, 0, sizeof *out);
    int rc = nxglue_setup_prepare(g, run, dump_arg);
    if (rc != SYSHOST_SETUP_OK) return rc;
    NxglueSetupState *st = nxglue_setup__state();
    SyshostSetupReport r = {.size = sizeof r};
    rc = syshost_setup_check(&st->port, &r);
    if (rc == 0 && r.state == SYSHOST_SETUP_READY) {
        const char *lib = r.lib[0] ? r.lib : st->lib;
        if (!nxglue_setup__check_cpu(st, lib)) { nxglue_setup__take(st, &r, out); return 1; }
        char id[8200], keep[8220];   // (the commit mark goes: the setup's check sees the code as not built)
        snprintf(id, sizeof id, "%s.id", lib), snprintf(keep, sizeof keep, "%s.id.othercpu", lib);
        if (rename(id, keep) != 0) { nxglue_setup__take(st, &r, out); return 1; }
        snprintf(r.why, sizeof r.why, "the game code was built for another CPU");
        r.state = SYSHOST_SETUP_NEED_SETUP;
    }
    if (rc == 0) snprintf(st->dump, sizeof st->dump, "%s", r.dump_dir);
    nxglue_setup__log(run, "[setup] %s (state %u): the setup screens", rc == 0 ? r.why : "check failed", rc == 0 ? r.state : 0u);
    NxglueSetupRun rr = *run;
    rr.port = &st->port, rr.cfg = &st->cfg;
    int t = nxglue_setup_run(&rr);
    out->screens = 1;
    if (t != (int)SYSHOST_SETUP_T_BOOT) return 0;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    if (syshost_setup_check(&st->port, &r) != 0 || r.state != SYSHOST_SETUP_READY) {
        nxglue_setup__log(run, "[setup] setup finished but the check says %s (state %u)", r.why, r.state);
        return 0;
    }
    nxglue_setup__take(st, &r, out);
    return 1;
}

// ---- the game files check, with the setup screens or without a screen (H8, 11-22: a port that cannot find
// its game data does not exit 0). One call before the boot: 0 = boot from *out; anything else is the process exit code
// (syshost_setup.h SYSHOST_EXIT_*: 3 the game files are missing or wrong, 4 the game code is missing). The screens run
// when the port gave its window hooks (run->inst) and a display opens; otherwise (no display, NXGLUE_SETUP_HEADLESS=1,
// NXGLUE_GAMEDATA_F_NO_SCREENS) the problem page's own text goes to stderr ("[setup] | " lines) and the call returns
// the code. A player who quits the screens before the game can start gets the same text and code.
#define NXGLUE_GAMEDATA_F_NO_SCREENS 1u
typedef struct NxglueGamedata {
    uint32_t size, flags;
    const NxglueSetupGame *game;          // the facts (expect, names, data folder, game library)
    const NxglueSetupRun *run;            // the screens' hooks (NULL, or inst NULL: no screens)
    const char *dump_dir;                 // the folder to check: the port's game folder, or --dump (NULL: the journal's)
    const char *env_prefix;               // "MYPORT": the port has a data root setting: the hint names NXGLUE_DATA_ROOT (NULL: no such line)
    // ports whose game code is built with the app (make): 1 = the game code for dump_dir is there (why: what is
    // missing). NULL: the setup engine's own check (its journal and <lib>.id: the gamebuild ports)
    int (*code_ready)(void *user, const char *dump_dir, char *why, size_t n);
    void *user;
} NxglueGamedata;

static inline int nxglue_setup__display(char *why, size_t n) {
    const char *h = getenv("NXGLUE_SETUP_HEADLESS");
    if (h && *h && strcmp(h, "0")) { snprintf(why, n, "NXGLUE_SETUP_HEADLESS=%s", h); return 0; }
    if (SDL_WasInit(SDL_INIT_VIDEO)) return 1;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { snprintf(why, n, "no display: %s", SDL_GetError()); return 0; }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return 1;
}
// The text a run without a screen prints (stderr, so a launcher's log keeps it), and the exit code it ends with
static inline int nxglue_setup__no_screen(const NxglueGamedata *q, const char *dump, const char *code_why, const char *reason) {
    NxglueSetupState *st = nxglue_setup__state();
    static SyshostSetupView v;
    memset(&v, 0, sizeof v);
    v.size = sizeof v;
    int pr = syshost_setup_explain(&st->port, dump, &v);
    if (pr < 0) snprintf(v.title, sizeof v.title, "The game files could not be checked (%d)", pr);
    const int code = pr != 0 ? SYSHOST_EXIT_NO_GAMEDATA : SYSHOST_EXIT_NO_GAMECODE;
    const char *game = q->game->game ? q->game->game : "the game";
    if (code == SYSHOST_EXIT_NO_GAMECODE) snprintf(v.title, sizeof v.title, "The game code for %.60s is missing", game);
    fprintf(stderr, "[setup] %s cannot start: %s\n", game, v.title);
    for (uint32_t i = 0; pr != 0 && i < v.n_body && i < SYSHOST_SETUP_BODY; i++) fprintf(stderr, "[setup] | %s\n", v.body[i]);
    if (code == SYSHOST_EXIT_NO_GAMECODE) fprintf(stderr, "[setup] | %s\n", code_why && *code_why ? code_why : "build it, or run the setup with a display");
    fprintf(stderr, "[setup] | game files: %s\n", dump && *dump ? dump : "(none chosen)");
    fprintf(stderr, "[setup] | data folder: %s\n", q->game->data_dir);
    if (code == SYSHOST_EXIT_NO_GAMEDATA) {
        if (q->env_prefix && *q->env_prefix)
            fprintf(stderr, "[setup] | Put your extracted game files (exefs/ and romfs/) there, start with --dump <folder>, or set NXGLUE_DATA_ROOT.\n");
        else fprintf(stderr, "[setup] | Put your extracted game files (exefs/ and romfs/) there, or start with --dump <folder>.\n");
    }
    fprintf(stderr, "[setup] no setup screen (%s): exit %d\n", reason, code);
    return code;
}

static inline int nxglue_gamedata_require(const NxglueGamedata *q, NxglueSetupBoot *out) {
    if (!q || q->size < sizeof *q || !q->game || !out) return 1;
    memset(out, 0, sizeof *out);
    static const NxglueSetupRun no_run = {.size = sizeof(NxglueSetupRun)};
    const NxglueSetupRun *run = q->run ? q->run : &no_run;
    if (nxglue_setup_prepare(q->game, run, q->dump_dir) != SYSHOST_SETUP_OK) return 1;
    NxglueSetupState *st = nxglue_setup__state();
    char why[600] = "";
    if (q->code_ready) {   // (the files are checked where they are; the game code came with the app)
        static SyshostSetupView v;
        memset(&v, 0, sizeof v);
        v.size = sizeof v;
        if (syshost_setup_explain(&st->port, q->dump_dir, &v) == 0 && q->code_ready(q->user, q->dump_dir, why, sizeof why)) {
            snprintf(out->dump_dir, sizeof out->dump_dir, "%.1150s", q->dump_dir);
            snprintf(out->lib, sizeof out->lib, "%.1150s", st->lib);
            nxglue_setup__log(run, "[setup] ready: game files %s", out->dump_dir);
            return 0;
        }
    } else {
        SyshostSetupReport r = {.size = sizeof r};
        if (syshost_setup_check(&st->port, &r) == 0 && r.state == SYSHOST_SETUP_READY) { nxglue_setup__take(st, &r, out); return 0; }
        if (r.dump_dir[0]) snprintf(st->dump, sizeof st->dump, "%s", r.dump_dir);
    }
    char reason[300] = "NXGLUE_GAMEDATA_F_NO_SCREENS";
    int screens = !(q->flags & NXGLUE_GAMEDATA_F_NO_SCREENS);
    if (screens && !run->inst) screens = 0, snprintf(reason, sizeof reason, "this build has no setup screens");
    if (screens) screens = nxglue_setup__display(reason, sizeof reason);
    if (!screens) return nxglue_setup__no_screen(q, q->dump_dir && *q->dump_dir ? q->dump_dir : st->dump, why, reason);
    int b = nxglue_setup_boot(q->game, run, q->dump_dir, out);
    if (b == 1 && (!q->code_ready || q->code_ready(q->user, out->dump_dir, why, sizeof why))) return 0;
    const char *d = nxglue_setup_dump()[0] ? nxglue_setup_dump() : q->dump_dir;
    return nxglue_setup__no_screen(q, d, why, b == 1 ? "the setup finished without the game code" : "the setup screens ended");
}

// ---- the data root (H8): syshost_paths_init (sys-host CONTRACTS 4.16), and when the root cannot be used its text on
// stderr and in the port's message box (show: the port's syshost_plat show_fatal hook; NULL: stderr only). 0 = the root
// is set (and the working directory unless SYSHOST_PATHS_F_NO_CHDIR); else the process exit code: SYSHOST_EXIT_DATA_ROOT
// (5) when the root cannot be made, written or entered, 1 for a bad config. One call, first thing after syshost_plat_init.
static inline int nxglue_paths_require(const SyshostPathsConfig *c, void (*show)(const char *title, const char *text)) {
    char why[1400] = "";
    const int r = syshost_paths_init(c, why, sizeof why);
    if (r == SYSHOST_PATHS_OK) return 0;
    if (!why[0]) snprintf(why, sizeof why, "The data folder cannot be used (%d)", r);
    fprintf(stderr, "%s\n", why);
    if (show) show(c && c->app_name ? c->app_name : (c && c->data_dir_name ? c->data_dir_name : "Setup"), why);
    return r == SYSHOST_PATHS_E_ROOT ? SYSHOST_EXIT_DATA_ROOT : 1;
}
