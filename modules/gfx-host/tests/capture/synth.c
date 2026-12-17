// tests/capture/synth.c: a tiny synthetic "game" for the capture tests (docs/CAPTURE.md "Tests"). It plays the
// port (an identity-mapped guest heap, an GfxhostHost) and the game (NVN calls by name through gfxhost_proc, on a
// thread of its own while the main thread runs the core's window loop, as LASRecomp does). No game data: the
// shaders are hand-encoded Maxwell words (mx.h), the texture a generated pattern.
//
// Each frame: a clear (its colour changes per frame); a compute dispatch that writes the triangle's texture
// coordinates into its vertex buffer (STG to pool memory, bound as a storage buffer); a triangle that moves every
// frame (positions rewritten by the CPU in pool memory, texture coordinates zeroed by it: only the compute pass puts
// them there) sampling a 64x64 texture (uploaded with nvnTextureWriteTexels, bound through texture and sampler pools).
// Run with GFXHOST_CAPTURE=<dir> to capture it; tools/replay replays the capture.
//   synth [frames]    (default 4)
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "gfxhost_hud.h"
#include "gfxhost_menu.h"
#include "gfxhost_settings.h"
#include "gfxhost_toast.h"
#include "gfxhost_text.h"
#include <unistd.h>
#include "mx.h"

#define HEAP_BASE_ADDR 0x2000000000ull  // (any free address: the replayer maps the heap at the same place)
#define HEAP_LEN (64ull << 20)
#define W 320
#define H 180

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;

// SYNTH_MENU_SEQ (menu v2 shots): the menu gets the library's [video] list, standard pages and a small port page; the
// sequence is one letter a frame from frame 4, each followed by a frame with nothing held: G Guide, L / R shoulders,
// U / D up / down, < / > left / right, A east, B south, N north, Z / X triggers, W hold WEST (peek, until the end).
static int32_t sy_skip = 1, sy_diff = 1, sy_vol = 70;
static void sy_act(void *c, int32_t id, int32_t v) { (void)c, (void)id, (void)v; }
// The Audio tab's rows as sys-host gives them to a port's menu (page "audio": Volume, Audio output); the synth has no
// sys-host, so the shots show the tab from this stand-in list.
enum { SA_VOLUME = 1, SA_OUTPUT, SA_N };
static const char *const sa_dev[] = {"Speakers", "USB headset"};
static int32_t sa_vol = 100, sa_out = 0;
static const SetdescItem sa_items[] = {
    {.size = sizeof(SetdescItem), .id = SA_VOLUME, .type = SETDESC_INT, .audience = SETDESC_AUD_PLAYER, .order = 1,
     .key = "volume", .env = "VOLUME", .label = "Volume", .page = "audio", .unit = "%", .min = 0, .max = 200, .step = 5,
     .def = 100, .help = "Master volume (100% = the game's own level)",
     .player_help = "The game's overall loudness. 100% is the level the game was made for."},
    {.size = sizeof(SetdescItem), .id = SA_OUTPUT, .type = SETDESC_DYNENUM, .audience = SETDESC_AUD_PLAYER, .order = 2,
     .key = "audio_device", .env = "AUDIO_DEVICE", .label = "Audio output", .page = "audio", .def_text = "",
     .help = "The playback device by name", .player_help = "Where the sound plays. System default follows the OS."},
};
static int32_t sa_get(void *c, uint32_t id, int32_t *v) {
    (void)c;
    if (!v) return SETDESC_E_INVALID;
    if (id == SA_VOLUME) return *v = sa_vol, SETDESC_OK;
    if (id == SA_OUTPUT) return *v = sa_out, SETDESC_OK;
    return SETDESC_E_INVALID;
}
static int32_t sa_set(void *c, uint32_t id, int32_t v, uint32_t o) {
    (void)c, (void)o;
    if (id == SA_VOLUME && v >= 0 && v <= 200) return sa_vol = v, SETDESC_OK;
    if (id == SA_OUTPUT && v >= 0 && v <= 2) return sa_out = v, SETDESC_OK;
    return SETDESC_E_RANGE;
}
static int32_t sa_get_text(void *c, uint32_t id, char *b, uint32_t n) {
    (void)c;
    const char *s = id == SA_OUTPUT && sa_out ? sa_dev[sa_out - 1] : "";
    if (n) snprintf(b, n, "%s", s);
    return (int32_t)strlen(s);
}
static int32_t sa_set_text(void *c, uint32_t id, const char *t, uint32_t o) { (void)c, (void)id, (void)t, (void)o; return SETDESC_E_RANGE; }
static int32_t sa_state(void *c, uint32_t id, SetdescState *s) {
    (void)c;
    if (id < 1 || id >= SA_N || !s || s->size < SETDESC_STATE_V1_SIZE) return SETDESC_E_INVALID;
    s->origin = SETDESC_ORIGIN_INI, s->locked = 0, s->pending = 0, s->available = 1, s->reserved = 0;
    return SETDESC_OK;
}
static int32_t sa_choices(void *c, uint32_t id, SetdescDynChoice *out, uint32_t cap, uint32_t *n) {
    (void)c;
    if (id != SA_OUTPUT || !n) return SETDESC_E_INVALID;
    for (uint32_t k = 0; k < 3 && k < cap; k++) {
        memset(&out[k], 0, sizeof out[k]);
        out[k].value = (int32_t)k;
        snprintf(out[k].label, sizeof out[k].label, "%s", k ? sa_dev[k - 1] : "System default");
        snprintf(out[k].text, sizeof out[k].text, "%s", k ? sa_dev[k - 1] : "");
    }
    *n = 3;
    return SETDESC_OK;
}
static uint32_t sa_generation(void *c) { (void)c; return 1; }
static const SetdescList sa_list = {.size = sizeof(SetdescList), .version = NXGLUE_ABI, .owner = "syshost", .section = "audio",
                                    .items = sa_items, .count = SA_N - 1, .item_stride = sizeof(SetdescItem), .get = sa_get,
                                    .set = sa_set, .get_text = sa_get_text, .set_text = sa_set_text, .state = sa_state,
                                    .choices = sa_choices, .generation = sa_generation};
static void synth_menu_setup(void) {
    static const char *const diff[] = {"Casual", "Normal", "Hard"};
    static const GfxhostMenuRow rows[] = {
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_TOGGLE, .id = 1, .label = "Skip intro logos", .value = &sy_skip, .apply = sy_act},
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_CHOICE, .flags = GFXHOST_MENU_RESTART, .id = 2, .label = "Difficulty",
         .choices = diff, .choice_count = 3, .value = &sy_diff, .apply = sy_act},
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_RANGE, .id = 3, .label = "Music volume", .min = 0, .max = 100, .step = 10,
         .unit = "%", .value = &sy_vol, .apply = sy_act},
        {.size = sizeof(GfxhostMenuRow), .type = GFXHOST_MENU_ACTION, .flags = GFXHOST_MENU_CONFIRM, .id = 4, .label = "Reset camera",
         .apply = sy_act},
    };
    gfxhost_menu_add_page(inst, "Game", rows, 4);
    static const GfxhostMenuPageSpec pages[] = {
        {.size = sizeof(GfxhostMenuPageSpec), .page = "display", .title = "Display", .flags = GFXHOST_MENU_PAGE_RESTORE},
        {.size = sizeof(GfxhostMenuPageSpec), .page = "audio", .title = "Audio"},
        {.size = sizeof(GfxhostMenuPageSpec), .page = "debug", .title = "Debug"},
    };
    gfxhost_menu_set_pages(inst, pages, 3);
    const SetdescList *l[2];
    uint32_t n = 0;
    if (gfxhost_settings_lists(inst, l, 2, &n) == 0)
        for (uint32_t i = 0; i < n; i++) gfxhost_menu_add_settings(inst, l[i]);
    gfxhost_menu_add_settings(inst, &sa_list);
}
static uint32_t synth_menu_btn(char c) {
    switch (c) {
    case 'G': return GFXHOST_PAD_GUIDE; case 'L': return GFXHOST_PAD_LSHOULDER; case 'R': return GFXHOST_PAD_RSHOULDER;
    case 'U': return GFXHOST_PAD_DPAD_UP; case 'D': return GFXHOST_PAD_DPAD_DOWN; case '<': return GFXHOST_PAD_DPAD_LEFT;
    case '>': return GFXHOST_PAD_DPAD_RIGHT; case 'A': return GFXHOST_PAD_EAST; case 'B': return GFXHOST_PAD_SOUTH;
    case 'N': return GFXHOST_PAD_NORTH; case 'Z': return GFXHOST_PAD_LTRIGGER; case 'X': return GFXHOST_PAD_RTRIGGER;
    case 'W': return GFXHOST_PAD_WEST; default: return 0;
    }
}
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int frames = 4;
static uint64_t cprog;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "synth: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

// an NVN call: integer arguments in x0..; returns x0
static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "synth: no entry point %s\n", name); exit(1); }
    uint64_t x[31] = {0};
    static __thread uint8_t v[8 * 16];
    memset(v, 0, sizeof v);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .inst = inst};
    f(&a);
    return x[0];
}
#define N(name, ...) nvn(#name, NARGS(__VA_ARGS__), __VA_ARGS__)
#define NARGS(...) NARGS_(__VA_ARGS__, 8, 7, 6, 5, 4, 3, 2, 1)
#define NARGS_(a, b, c, d, e, f, g, h, n, ...) n
#define U(v) ((uint64_t)(v))

static uint64_t poff;  // the next free offset in the one memory pool
static uint64_t palloc(uint64_t n, uint64_t align) {
    poff = (poff + align - 1) & ~(align - 1);
    poff += n;
    return poff - n;
}

static uint64_t obj(void) { return galloc(0x200, 64); }  // NVN objects: big enough for any of ours


// SYNTH_HUD=1: the HUD layers (gfxhost_hud.h) drawn over the frames in a real window: a 128x64 atlas (cell A, a
// radial blob with alpha, an F mark in its corner; cell B, an opaque checker with a border) on three layers, one fading
// in over 1.5 s. Frames are paced (16 ms) so the fade is seen; shots with NXGLUE_DEBUG_SHOT=window_shot.
static void hud_demo_setup(void) {
    static uint8_t px[128 * 64 * 4];
    for (int y = 0; y < 64; y++) for (int x = 0; x < 128; x++) {
        uint8_t *p = px + (y * 128 + x) * 4;
        if (x < 64) {   // A: radial, red to yellow, alpha falls off to 0 at the rim; a white F in the top-left
            float dx = x - 31.5f, dy = y - 31.5f, d = sqrtf(dx * dx + dy * dy) / 32.f;
            float a = d >= 1 ? 0 : 1 - d * d;
            p[0] = 255, p[1] = (uint8_t)(d * 255), p[2] = 40, p[3] = (uint8_t)(a * 255);
            if ((x >= 20 && x < 24 && y >= 16 && y < 48) || (y >= 16 && y < 20 && x >= 20 && x < 44) || (y >= 30 && y < 33 && x >= 20 && x < 38))
                p[0] = p[1] = p[2] = 255, p[3] = 255;
        } else {        // B: opaque checker (blue / white), 2 px dark-green border
            int bx = x - 64;
            if (bx < 2 || bx >= 62 || y < 2 || y >= 62) p[0] = 0, p[1] = 90, p[2] = 0;
            else if (((bx >> 3) + (y >> 3)) & 1) p[0] = p[1] = p[2] = 240;
            else p[0] = 30, p[1] = 60, p[2] = 220;
            p[3] = 255;
        }
    }
    uint32_t img = 0;
    uint32_t r = gfxhost_hud_image(inst, px, 128, 64, &img);
    fprintf(stderr, "synth-hud: image %u -> %u\n", img, r);
    GfxhostHudSprite s0 = {.size = sizeof s0, .image = img, .anchor = GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT | GFXHOST_HUD_ANCHOR_SCALED,
                           .x = -16, .y = -16, .scale = 1.5f, .alpha = 1, .src_x = 64, .src_y = 0, .src_w = 64, .src_h = 64};
    GfxhostHudSprite s1 = {.size = sizeof s1, .image = img, .anchor = GFXHOST_HUD_ANCHOR_CENTRE | GFXHOST_HUD_ANCHOR_SCALED,
                           .scale = 3, .alpha = 1, .src_x = 0, .src_y = 0, .src_w = 64, .src_h = 64};
    GfxhostHudSprite s2 = {.size = sizeof s2, .image = img, .anchor = GFXHOST_HUD_ANCHOR_TOP_LEFT, .x = 20, .y = 20,
                           .scale = 1, .alpha = 0.5f, .src_x = 0, .src_y = 0, .src_w = 64, .src_h = 64};
    r = gfxhost_hud_layer_set(inst, 0, &s0, 1);
    r |= gfxhost_hud_layer_set(inst, 1, &s1, 1);
    r |= gfxhost_hud_layer_set(inst, 2, &s2, 1);
    r |= gfxhost_hud_layer_fade(inst, 1, 0, 0);
    r |= gfxhost_hud_layer_fade(inst, 1, 1, 1500);
    fprintf(stderr, "synth-hud: layers set, result %u\n", r);
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "synth: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);

    // one pool: render targets, vertices, shaders, command memory
    const uint64_t pool_size = 16ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);

    // window: two 320x180 RGBA8 textures
    uint64_t wtex[2], wtexp = galloc(16, 8);
    for (int i = 0; i < 2; i++) {
        uint64_t tb = obj();
        wtex[i] = obj();
        N(nvnTextureBuilderSetDevice, tb, dev);
        N(nvnTextureBuilderSetDefaults, tb);
        N(nvnTextureBuilderSetFlags, tb, U(1));  // display
        N(nvnTextureBuilderSetSize2D, tb, U(W), U(H));
        N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
        uint64_t sz = N(nvnTextureBuilderGetStorageSize, tb);
        N(nvnTextureBuilderSetStorage, tb, pool, palloc(sz, 0x1000));
        N(nvnTextureInitialize, wtex[i], tb);
        ((uint64_t *)P(wtexp))[i] = wtex[i];
    }
    uint64_t wb = obj(), win = obj();
    N(nvnWindowBuilderSetDevice, wb, dev);
    N(nvnWindowBuilderSetDefaults, wb);
    N(nvnWindowBuilderSetTextures, wb, U(2), wtexp);
    N(nvnWindowInitialize, win, wb);

    // shaders: VS passes position (a0) and texture coordinates (a1) on; FS samples texture slot 0 there
    uint64_t vs_i[] = {mx_ald(0, 0x80, 4), mx_ald(4, 0x90, 4), mx_ast(0, 0x70, 4), mx_ast(4, 0x80, 4), mx_exit()};
    uint64_t fs_i[] = {mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_texs_2d(0, 2, 4, 5, 8), mx_exit()};
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_stage_blob(P(vs), MX_VERTEX, vs_i, 5, 0), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, 4, 0xF);
    uint64_t vctl = galloc(0x800, 16), fctl = galloc(0x800, 16);
    *(uint32_t *)P(vctl + 0x700) = vs_n, *(uint32_t *)P(vctl + 0x6FC) = 0;
    *(uint32_t *)P(fctl + 0x700) = fs_n, *(uint32_t *)P(fctl + 0x6FC) = 0;
    uint64_t sd = galloc(32, 16);
    ((uint64_t *)P(sd))[0] = vs, ((uint64_t *)P(sd))[1] = vctl, ((uint64_t *)P(sd))[2] = fs, ((uint64_t *)P(sd))[3] = fctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(2), sd);

    // compute: one thread stores the three vertices' texture coordinates (and a per-slot scale: the two vertex
    // buffer slots get different patterns) into both vertex buffer slots; r0/r1 the 64-bit address, r2 the value
    uint64_t vslots = pmem + palloc(512, 256);  // (vbuf[0], vbuf[1] below: 256 bytes apart)
    {
        const float uv[2][3][2] = {{{0, 0}, {2, 0}, {1, 2}}, {{0, 0}, {3, 0}, {1.5f, 3}}};
        uint64_t cs_i[2 + 12 * 2 + 1];
        int n = 0;
        cs_i[n++] = mx_mov32i(0, (uint32_t)vslots);
        cs_i[n++] = mx_mov32i(1, (uint32_t)(vslots >> 32));
        for (int s = 0; s < 2; s++)
            for (int k = 0; k < 3; k++)
                for (int j = 0; j < 2; j++) {
                    uint32_t bitsf;
                    memcpy(&bitsf, &uv[s][k][j], 4);
                    cs_i[n++] = mx_mov32i(2, bitsf);
                    cs_i[n++] = mx_stg32(2, 0, s * 256 + k * 32 + 16 + j * 4);
                }
        cs_i[n++] = mx_exit();
        uint64_t cs = pmem + palloc(0x400, 0x100), cctl = galloc(0x800, 16);
        uint32_t cs_n = mx_compute_blob(P(cs), cs_i, n);
        *(uint32_t *)P(cctl + 0x700) = cs_n, *(uint32_t *)P(cctl + 0x6FC) = 0;
        uint32_t *local = P(cctl + 0x748);
        local[0] = local[1] = local[2] = 1;
        uint64_t csd = galloc(16, 16);
        ((uint64_t *)P(csd))[0] = cs, ((uint64_t *)P(csd))[1] = cctl;
        cprog = obj();
        N(nvnProgramInitialize, cprog, dev);
        N(nvnProgramSetShaders, cprog, U(1), csd);
    }

    // vertex state: a0 = RGBA32F at 0, a1 = RGBA32F at 16, stream 0 stride 32
    uint64_t attrs = galloc(8, 8), streams = galloc(8, 8);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexAttribStateSetFormat, attrs, U(0x2E), U(0));
    N(nvnVertexAttribStateSetStreamIndex, attrs, U(0));
    N(nvnVertexAttribStateSetDefaults, attrs + 4);
    N(nvnVertexAttribStateSetFormat, attrs + 4, U(0x2E), U(16));
    N(nvnVertexAttribStateSetStreamIndex, attrs + 4, U(0));
    N(nvnVertexStreamStateSetDefaults, streams);
    N(nvnVertexStreamStateSetStride, streams, U(32));
    uint64_t vbuf[2] = {vslots, vslots + 256};

    // a 64x64 RGBA8 texture, a checkerboard written by the CPU (nvnTextureWriteTexels: the library swizzles it)
    uint64_t ttb = obj(), tex = obj();
    N(nvnTextureBuilderSetDevice, ttb, dev);
    N(nvnTextureBuilderSetDefaults, ttb);
    N(nvnTextureBuilderSetSize2D, ttb, U(64), U(64));
    N(nvnTextureBuilderSetFormat, ttb, U(0x25));
    N(nvnTextureBuilderSetStorage, ttb, pool, palloc(N(nvnTextureBuilderGetStorageSize, ttb), 0x1000));
    N(nvnTextureInitialize, tex, ttb);
    uint64_t texels = galloc(64 * 64 * 4, 16), region = galloc(24, 8);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            uint8_t *t = (uint8_t *)P(texels) + (y * 64 + x) * 4;
            int on = ((x >> 3) ^ (y >> 3)) & 1;
            t[0] = on ? 240 : (uint8_t)(x * 4), t[1] = on ? 220 : 40, t[2] = on ? 60 : (uint8_t)(y * 4), t[3] = 255;
        }
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = 64, rg[4] = 64, rg[5] = 1;
    N(nvnTextureWriteTexels, tex, U(0), region, texels);
    // texture and sampler pools (descriptor memory in the pool), id 300 in each
    uint64_t tpool = obj(), spool = obj(), sb = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    N(nvnTexturePoolRegisterTexture, tpool, U(300), tex, U(0));
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(300), sb);
    uint64_t thandle = N(nvnDeviceGetTextureHandle, dev, U(300), U(300));

    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    const uint64_t cmd_slice = 0x40000;
    uint64_t cmd_off = palloc(4 * cmd_slice, 0x1000);
    uint64_t idx = galloc(8, 8), handles = galloc(8, 8), rtp = galloc(8, 8), clear = galloc(16, 16);

    const int hud = getenv("SYNTH_HUD") != NULL;
    // SYNTH_UI: the library's own UI over the triangle, for screenshots of the text paths (run with NXGLUE_HUD=full):
    // two notices at frame 3 (a warning, an info), the in-game menu opened with Guide at frame 4 and moved down one row
    const int ui = getenv("SYNTH_UI") != NULL;
    const char *mseq = getenv("SYNTH_MENU_SEQ");
    if (mseq) synth_menu_setup();
    // SYNTH_OSK: the on-screen keyboard (gfxhost_text.h) over the triangle, for screenshots: opened at frame 4 on "Link",
    // then the pad moves right once and types (w) and moves right again; it stays up (NXGLUE_DEBUG_SHOT=window_shot after frame 12)
    const int osk = getenv("SYNTH_OSK") != NULL;
    for (int f = 0; f < frames; f++) {
        if (hud && f == 2) hud_demo_setup();
        if (hud || ui || osk) usleep(16000);
        if (osk && f == 4) {
            GfxhostTextEntry e = {.size = sizeof e, .title = "Name", .initial = "Link", .max_chars = 10};
            fprintf(stderr, "synth-osk: open %u\n", gfxhost_text_open(inst, &e));
        }
        if (osk && f >= 5 && f <= 11) {
            static const uint32_t seq[7] = {0, GFXHOST_PAD_DPAD_RIGHT, 0, GFXHOST_PAD_EAST, 0, GFXHOST_PAD_DPAD_RIGHT, 0};
            GfxhostPadState in = {.size = sizeof in, .buttons = seq[f - 5]};
            GfxhostMenuOut out = {.size = sizeof out};
            uint32_t r = gfxhost_menu_pad(inst, &in, &out);
            if (f == 11) {
                GfxhostTextResult t = {.size = sizeof t};
                fprintf(stderr, "synth-osk: pad %u masked %u state %u text \"%s\"\n", r, out.mask_game, gfxhost_text_poll(inst, &t), t.text);
            }
        }
        if (ui && f == 3) {
            HostNotice w = {.size = sizeof w, .severity = HOSTNOTICE_WARN, .duration_ms = 60000, .key = "synth.warn", .text = "CPU-limited: 41 fps of 60"};
            HostNotice n = {.size = sizeof n, .severity = HOSTNOTICE_INFO, .duration_ms = 60000, .key = "synth.info", .text = "Controller connected", .detail = "8BitDo Pro 2 (player 1)"};
            fprintf(stderr, "synth-ui: toasts %u %u\n", gfxhost_toast_post(inst, &w), gfxhost_toast_post(inst, &n));
        }
        if (mseq && f >= 4) {   // (one letter, then a release frame; W stays held to the end)
            int i = (f - 4) / 2;
            size_t len = strlen(mseq);
            uint32_t b = (size_t)i < len && !((f - 4) & 1) ? synth_menu_btn(mseq[i]) : 0;
            if (len && mseq[len - 1] == 'W' && (size_t)i >= len - 1) b = GFXHOST_PAD_WEST;
            GfxhostPadState in = {.size = sizeof in, .buttons = b};
            GfxhostMenuOut out = {.size = sizeof out};
            gfxhost_menu_pad(inst, &in, &out);
            if ((size_t)i == len) fprintf(stderr, "synth-ui: menu seq %s open %u\n", mseq, out.open);
        } else if (ui && f >= 4 && f <= 9) {
            static const uint32_t seq[6] = {GFXHOST_PAD_GUIDE, 0, GFXHOST_PAD_DPAD_DOWN, 0, GFXHOST_PAD_DPAD_DOWN, 0};
            GfxhostPadState in = {.size = sizeof in, .buttons = seq[f - 4]};
            GfxhostMenuOut out = {.size = sizeof out};
            uint32_t r = gfxhost_menu_pad(inst, &in, &out);
            if (f == 9) fprintf(stderr, "synth-ui: menu %u open %u\n", r, out.open);
        }
        // the CPU moves the triangle: this frame's vertices into this frame's slot (pool memory the GPU reads)
        float *v = P(vbuf[f & 1]);
        float t = (float)f * 0.35f;
        const float base[3][2] = {{-0.6f, -0.5f}, {0.6f, -0.5f}, {0.0f, 0.6f}};
        for (int k = 0; k < 3; k++) {
            float x = base[k][0], y = base[k][1];
            v[k * 8 + 0] = x * cosf(t) - y * sinf(t) * 0.6f;
            v[k * 8 + 1] = x * sinf(t) * 1.6f + y * cosf(t);
            v[k * 8 + 2] = 0.5f, v[k * 8 + 3] = 1.0f;
            v[k * 8 + 4] = v[k * 8 + 5] = 0, v[k * 8 + 6] = 0, v[k * 8 + 7] = 1;  // (texture coordinates: the compute pass)
        }
        float *cc = P(clear);
        cc[0] = 0.05f + 0.1f * f, cc[1] = 0.05f, cc[2] = 0.15f, cc[3] = 1;

        N(nvnWindowAcquireTexture, win, U(0), idx);
        int32_t i = *(int32_t *)P(idx);
        *(uint64_t *)P(rtp) = wtex[i];
        N(nvnCommandBufferAddCommandMemory, cb, pool, cmd_off + (f % 4) * cmd_slice, cmd_slice);
        N(nvnCommandBufferBeginRecording, cb);
        N(nvnCommandBufferBindProgram, cb, cprog, U(0x20));  // compute stage
        N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), vslots, U(512));
        N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));
        N(nvnCommandBufferBarrier, cb, U(0x1F));  // (order primitives / indirect, invalidate textures / shaders / L2)
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(W), U(H));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(W), U(H));
        N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        N(nvnCommandBufferSetTexturePool, cb, tpool);
        N(nvnCommandBufferSetSamplerPool, cb, spool);
        N(nvnCommandBufferBindTexture, cb, U(1), U(0), thandle);  // fragment stage, slot 0
        N(nvnCommandBufferBindProgram, cb, prog, U(3));
        N(nvnCommandBufferBindVertexAttribState, cb, U(2), attrs);
        N(nvnCommandBufferBindVertexStreamState, cb, U(1), streams);
        N(nvnCommandBufferBindVertexBuffer, cb, U(0), vbuf[f & 1], U(96));
        N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
        *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
        N(nvnQueueSubmitCommands, q, U(1), handles);
        N(nvnQueuePresentTexture, q, win, U(i));
    }
    N(nvnQueueFinish, q);
    if (getenv("SYNTH_DEBUG")) {
        const float *u = P(vbuf[(frames - 1) & 1]);
        fprintf(stderr, "synth: last slot uv %g,%g %g,%g %g,%g\n", u[4], u[5], u[12], u[13], u[20], u[21]);
    }
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }  // (in use: the core imports it for shader global memory)
static void logm(void *hc, int level, const char *m) { (void)hc; if (level <= 2 || getenv("SYNTH_DEBUG")) fputs(m, stderr); }

int main(int argc, char **argv) {
    if (argc > 1) frames = atoi(argv[1]);
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("synth: heap"); return 1; }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = HEAP_BASE_ADDR,
                          .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = p};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    pthread_t t;
    pthread_create(&t, NULL, game, NULL);
    null_port_run();
    pthread_join(t, NULL);
    return 0;
}
