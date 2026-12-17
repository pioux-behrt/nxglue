// The movie binder's player input (binders/nxglue_rt_movie.h, shape entry-defaults e): without the port's
// NXRT_MOVIE_BUTTONS / _PRESS_PLUS / _AUDIO the host table sys-host's movie player gets answers from the bridge's
// NxrtMovieInput (nothing registered: no buttons, no press, audio on; a fake registration: its values, read at each
// call); built with -DTST_OVERRIDE the port's macros win over a registration. A fake sys-host movie init captures the
// table; no guest, no FFmpeg. (make binders-movie, part of make test) SPDX-License-Identifier: MIT
#include <stddef.h>
#include "hle.h"
#ifdef TST_OVERRIDE
static int tst_ovr_plus;
#define NXRT_MOVIE_BUTTONS() (0x400u)
#define NXRT_MOVIE_PRESS_PLUS() (tst_ovr_plus++)
#define NXRT_MOVIE_AUDIO() (0)
#endif
#include "nxglue_rt_movie.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- fakes: the runtime names the binder calls, sys-host's movie entry points
const char *g_romfs_dir = "/romfs";
uint64_t hle_register(const char *name, HostFn fn) { (void)name, (void)fn; return 0; }
void guest_call(Cpu *c, uint64_t addr) { (void)c, (void)addr; }
uint64_t guest_sym(const char *name) { (void)name; return 0; }
void *hle_alloc(uint64_t size) { (void)size; return NULL; }
void kernel_gate_reenter(void) {}
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    (void)t, (void)rgba, (void)w, (void)h, (void)stride;
}
bool renderer_upload_nv12(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off) {
    (void)t, (void)nv12, (void)w, (void)h, (void)stride, (void)uv_off;
    return false;
}
bool renderer_upload_nv12_cs(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                             uint32_t colour) {
    (void)t, (void)nv12, (void)w, (void)h, (void)stride, (void)uv_off, (void)colour;
    return false;
}
static SyshostMovieHost g_h;
static int g_inits;
int syshost_movie_init(const SyshostMovieHost *h) { g_h = *h, g_inits++; return 0; }
void syshost_movie_entry(uint32_t entry, const SyshostMovieCall *k) { (void)entry, (void)k; }
void syshost_movie_reset(void) {}

// ---- a fake registration (what the core/port entry fills)
static int f_plus, f_audio = 1;
static uint64_t f_buttons;
static void *f_ctx_seen;
static uint64_t f_btn(void *ctx) { f_ctx_seen = ctx; return f_buttons; }
static void f_press(void *ctx) { f_ctx_seen = ctx; f_plus++; }
static int f_aud(void *ctx) { f_ctx_seen = ctx; return f_audio; }

int main(void) {
    nxrt_movie__init();
    CHECK(g_inits == 1);
    CHECK(g_h.buttons && g_h.press_plus && g_h.movie_audio);   // (always set: the registration may come later)
    int ctx_obj;
    NxrtMovieInput in = {.size = sizeof in, .ctx = &ctx_obj, .buttons = f_btn, .press_plus = f_press, .movie_audio = f_aud};
#ifndef TST_OVERRIDE
    // nothing registered: no buttons, no press, movie audio on
    CHECK(nxrt_bridge_movie_input() == NULL);
    CHECK(g_h.buttons(g_h.ctx) == 0);
    g_h.press_plus(g_h.ctx);
    CHECK(g_h.movie_audio(g_h.ctx) == 1);
    // registered after the init: its values at each call
    CHECK(nxrt_bridge_movie_input_set(&in) == NXRT_OK);
    f_buttons = (1u << 0) | (1u << 10);   // A + Plus
    CHECK(g_h.buttons(g_h.ctx) == ((1u << 0) | (1u << 10)));
    CHECK(f_ctx_seen == &ctx_obj);
    g_h.press_plus(g_h.ctx);
    CHECK(f_plus == 1);
    f_audio = 0;
    CHECK(g_h.movie_audio(g_h.ctx) == 0);
    f_audio = 7;
    CHECK(g_h.movie_audio(g_h.ctx) == 1);
    // a shorter struct (only the buttons): no press, audio on
    NxrtMovieInput short_in = {.size = offsetof(NxrtMovieInput, press_plus), .buttons = f_btn};
    CHECK(nxrt_bridge_movie_input_set(&short_in) == NXRT_OK);
    g_h.press_plus(g_h.ctx);
    CHECK(f_plus == 1);
    CHECK(g_h.movie_audio(g_h.ctx) == 1);
    CHECK(g_h.buttons(g_h.ctx) == ((1u << 0) | (1u << 10)));
    // bad size refused (the last one stays); NULL clears
    NxrtMovieInput bad = {.size = 0};
    CHECK(nxrt_bridge_movie_input_set(&bad) == NXRT_E_ARG);
    CHECK(nxrt_bridge_movie_input() != NULL);
    CHECK(nxrt_bridge_movie_input_set(NULL) == NXRT_OK);
    CHECK(g_h.buttons(g_h.ctx) == 0);
    printf("t_movie (registration): %s\n", fails ? "FAIL" : "ok");
#else
    // the port's macros win over a registration
    CHECK(nxrt_bridge_movie_input_set(&in) == NXRT_OK);
    f_buttons = 1, f_audio = 1;
    CHECK(g_h.buttons(g_h.ctx) == 0x400u);
    g_h.press_plus(g_h.ctx);
    CHECK(tst_ovr_plus == 1 && f_plus == 0);
    CHECK(g_h.movie_audio(g_h.ctx) == 0);
    printf("t_movie (port override): %s\n", fails ? "FAIL" : "ok");
#endif
    return fails ? 1 : 0;
}
