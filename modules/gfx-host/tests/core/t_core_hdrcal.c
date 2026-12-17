// HDR output stage 2 (src/nvn/hdr_cal.h): the calibration screen's steps (10-bit PQ codes), its input rules (golden
// traces: choose, adjust, held repeats speed up, shoulders, reset, next / back / save / cancel), the displays.ini
// round trip per monitor, the per-port override's precedence, and the menu row: "Calibrate HDR..." on the Display tab only
// while the output is HDR, the screen opened from it, the chord closing it without a save. No GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "host.h"
#include "hdr_cal.h"
#include "display_line.h"
#include "menu.h"
#include "gfxhost_menu.h"
#include "gfxhost_settings.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char ini_path[256];
static const char *f_setting(void *ctx, const char *k) { (void)ctx; return !strcmp(k, "NXGLUE_DEBUG_FACT:hdr_displays_file") ? ini_path : NULL; }
void gfxhost__sv_hdr_offered(bool offered);   // (settings_video.c: the HDR rows show)

#define MS 1000000ull
static uint64_t now_ms = 1000;
static GfxhostMenuOut feed(uint32_t b) {
    GfxhostPadState in = {.size = sizeof in, .buttons = b, .t_ns = now_ms * MS};
    GfxhostMenuOut o = {.size = sizeof o};
    CHECK(gfxhost_menu_pad(NULL, &in, &o) == 0);
    return o;
}
static GfxhostMenuOut tap(uint32_t b) { GfxhostMenuOut o = feed(b); now_ms += 16; feed(0); now_ms += 16; return o; }
static bool text_has(const char *s) {
    MenuText t;
    if (!gfxhost__menu_text(&t)) return false;
    for (int r = 0; r < t.nrows; r++) if (strstr(t.rows[r], s)) return true;
    return false;
}
static bool hi_has(const char *s) {
    MenuText t;
    return gfxhost__menu_text(&t) && t.highlight >= 0 && strstr(t.rows[t.highlight], s) != NULL;
}
static void dump(const char *why) {
    MenuText t;
    if (!gfxhost__menu_text(&t)) { fprintf(stderr, "(%s: menu closed)\n", why); return; }
    fprintf(stderr, "---- %s\n", why);
    for (int r = 0; r < t.nrows; r++) fprintf(stderr, "%c%s\n", r == t.highlight ? '>' : ' ', t.rows[r]);
}
static bool cursor_to(const char *s) {   // Down until the highlighted row has s
    for (int i = 0; i < 40; i++) { if (hi_has(s)) return true; tap(GFXHOST_PAD_DPAD_DOWN); }
    return false;
}
static char *slurp(const char *p) {
    static char b[8192];
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return b;
}

static void steps(void) {
    // the design's codes: 1 nit = 153, 400 nits = 668, 4000 nits = 923 (ST 2084)
    CHECK(gfxhost__hdr_cal_code(1.0) == 153 && gfxhost__hdr_cal_code(400.0) == 668 && gfxhost__hdr_cal_code(4000.0) == 923);
    CHECK(gfxhost__hdr_cal_code(0.0) == 0 && gfxhost__hdr_cal_code(10000.0) == 1023);
    for (int c = 0; c <= 1023; c += 7) CHECK(gfxhost__hdr_cal_code(gfxhost__hdr_cal_nits(c)) == c);   // (round trip)
    // start: no entry -> 0 / 1000 / 203; the OS values when known; a saved entry wins; a skipped entry does not
    GfxhostHdrCalState s;
    gfxhost__hdr_cal_begin(&s, "Mon A", NULL, 0, 0);
    CHECK(s.screen == HDR_CAL_RANGE && s.sel == HDR_CAL_SEL_BLACK && s.black_code == 0 && !strcmp(s.src, "default"));
    CHECK(fabs(gfxhost__hdr_cal_nits(s.peak_code) - 1000) < 15 && s.paper == 200 && (s.peak_code - HDR_CAL_PEAK_MIN) % 2 == 0);
    gfxhost__hdr_cal_begin(&s, "Mon A", NULL, 600, 250);
    CHECK(fabs(gfxhost__hdr_cal_nits(s.peak_code) - 600) < 10 && s.paper == 250 && !strcmp(s.src, "os"));
    GfxhostHdrCal sv = {.have = true, .peak_nits = 1015, .black_mnits = 20, .paper_white = 160};
    snprintf(sv.state, sizeof sv.state, "calibrated");
    gfxhost__hdr_cal_begin(&s, "Mon A", &sv, 600, 250);
    CHECK(fabs(gfxhost__hdr_cal_nits(s.peak_code) - 1015) < 15 && fabs(gfxhost__hdr_cal_nits(s.black_code) - 0.020) < 0.003 &&
          s.paper == 160 && !strcmp(s.src, "cal"));
    CHECK(fabs(gfxhost__hdr_cal_nits(s.def_peak_code) - 600) < 10 && s.def_black_code == 0 && s.def_paper == 250);   // (Y: the display's own)
    snprintf(sv.state, sizeof sv.state, "skipped");
    gfxhost__hdr_cal_begin(&s, "Mon A", &sv, 0, 0);
    CHECK(s.black_code == 0 && !strcmp(s.src, "default"));
    // the monitor's EDID (owner 12-07 playtest: KTC peak 1015, black 0.19): start values, Y's reset, src "edid"
    char edid_src[8] = "edid";
    gfxhost__hdr_cal_begin_os(&s, "Mon A", NULL, 1015, 0.19f, 0, edid_src);
    edid_src[0] = 0;   // (the state keeps no pointer into the caller's text)
    CHECK(fabs(gfxhost__hdr_cal_nits(s.peak_code) - 1015) < 20 && fabs(gfxhost__hdr_cal_nits(s.black_code) - 0.19) < 0.01 &&
          s.def_black_code == s.black_code && s.paper == 200 && !strcmp(s.src, "edid"));
    gfxhost__hdr_cal_begin_os(&s, "Mon A", &sv, 1015, 0.19f, 0, "edid");   // (a skipped entry: the EDID values still)
    CHECK(s.black_code == s.def_black_code && s.black_code > 0 && !strcmp(s.src, "edid"));
    gfxhost__hdr_cal_begin_os(&s, "Mon A", NULL, 0, 5.0f, 0, NULL);   // (a black above the screen's range: clamped to 1 nit)
    CHECK(s.black_code == HDR_CAL_BLACK_MAX && !strcmp(s.src, "os"));
    char t[32];
    gfxhost__hdr_cal_begin(&s, "Mon A", NULL, 0, 0);
    gfxhost__hdr_cal_text(&s, 0, t, sizeof t);
    CHECK(!strcmp(t, "0.00 nits"));
    s.black_code = 30, gfxhost__hdr_cal_text(&s, 0, t, sizeof t);
    CHECK(strstr(t, "nits") && atof(t) > 0.01 && atof(t) < 0.03);
    s.black_code = 0;
}

static void trace(void) {   // the input rules, one golden trace (press = new buttons, fire = directions, as nav_fire)
    const uint32_t U = GFXHOST_PAD_DPAD_UP, D = GFXHOST_PAD_DPAD_DOWN, L = GFXHOST_PAD_DPAD_LEFT, R = GFXHOST_PAD_DPAD_RIGHT;
    GfxhostHdrCalState s;
    gfxhost__hdr_cal_begin(&s, "Mon A", NULL, 0, 0);
    int p0 = s.peak_code;
    CHECK(gfxhost__hdr_cal_input(&s, U, U) == HDR_CAL_STAY && s.black_code == 1);        // black up one code
    CHECK(gfxhost__hdr_cal_input(&s, D, D) == HDR_CAL_STAY && s.black_code == 0);
    CHECK(gfxhost__hdr_cal_input(&s, D, D) == HDR_CAL_STAY && s.black_code == 0);        // (clamped at 0)
    gfxhost__hdr_cal_input(&s, GFXHOST_PAD_RSHOULDER, 0);
    CHECK(s.black_code == HDR_CAL_COARSE);                                              // RB: ten steps
    for (int i = 0; i < 30; i++) gfxhost__hdr_cal_input(&s, GFXHOST_PAD_RSHOULDER, 0);
    CHECK(s.black_code == HDR_CAL_BLACK_MAX);                                           // (clamped at 1 nit)
    gfxhost__hdr_cal_input(&s, R, R);
    CHECK(s.sel == HDR_CAL_SEL_PEAK && s.black_code == HDR_CAL_BLACK_MAX);               // Right: the peak card
    gfxhost__hdr_cal_input(&s, U, U);
    CHECK(s.peak_code == p0 + 2);                                                       // peak: two codes a step
    // held Up: the first 6 repeats one step, then 3 steps, from the 16th 8 steps
    int c = s.peak_code;
    for (int i = 1; i <= 5; i++) gfxhost__hdr_cal_input(&s, 0, U);
    CHECK(s.peak_code == c + 10);
    gfxhost__hdr_cal_input(&s, 0, U);
    CHECK(s.peak_code == c + 16);
    for (int i = 0; i < 40; i++) gfxhost__hdr_cal_input(&s, 0, U);
    CHECK(s.peak_code == HDR_CAL_PEAK_MAX);                                             // (clamped at 4000 nits)
    gfxhost__hdr_cal_input(&s, GFXHOST_PAD_NORTH, 0);
    CHECK(s.peak_code == p0 && s.black_code == 0);                                      // Y: the display's own values
    gfxhost__hdr_cal_input(&s, L, L);
    CHECK(s.sel == HDR_CAL_SEL_BLACK);
    for (int i = 0; i < 20; i++) gfxhost__hdr_cal_input(&s, 0, 0);
    gfxhost__hdr_cal_input(&s, GFXHOST_PAD_LSHOULDER, 0);
    CHECK(s.black_code == 0);
    for (int i = 0; i < 5; i++) gfxhost__hdr_cal_input(&s, U, U), gfxhost__hdr_cal_input(&s, 0, 0);
    CHECK(s.black_code == 5);
    // the pattern: the dark card at 0 with its logo at the black code; the light logo 8 codes under its card
    GfxhostHdrCalPattern pt;
    gfxhost__hdr_cal_pattern(&s, &pt);
    CHECK(pt.screen == HDR_CAL_RANGE && pt.card[0] == 0.0f && fabsf(pt.logo[0] * 1023.0f - 5) < 1e-3f);
    CHECK(fabsf(pt.card[1] * 1023.0f - (float)s.peak_code) < 1e-3f && fabsf((pt.card[1] - pt.logo[1]) * 1023.0f - HDR_CAL_LOGO_CODES) < 1e-3f);
    // A: paper white; Up 10 nits, RB +100, B back to the first page with the values kept, A A: save
    CHECK(gfxhost__hdr_cal_input(&s, GFXHOST_PAD_EAST, 0) == HDR_CAL_STAY && s.screen == HDR_CAL_PAPER);
    gfxhost__hdr_cal_input(&s, U, U);
    CHECK(s.paper == 210);
    gfxhost__hdr_cal_input(&s, GFXHOST_PAD_RSHOULDER, 0);
    CHECK(s.paper == 310);
    for (int i = 0; i < 30; i++) gfxhost__hdr_cal_input(&s, GFXHOST_PAD_RSHOULDER, 0);
    CHECK(s.paper == HDR_CAL_PAPER_MAX);
    gfxhost__hdr_cal_input(&s, GFXHOST_PAD_NORTH, 0);
    CHECK(s.paper == 200);
    gfxhost__hdr_cal_input(&s, D, D);
    CHECK(s.paper == 190);
    CHECK(gfxhost__hdr_cal_input(&s, GFXHOST_PAD_SOUTH, 0) == HDR_CAL_STAY && s.screen == HDR_CAL_RANGE && s.black_code == 5 && s.paper == 190);
    CHECK(gfxhost__hdr_cal_input(&s, GFXHOST_PAD_EAST, 0) == HDR_CAL_STAY);
    GfxhostHdrCalState keep = s;
    CHECK(gfxhost__hdr_cal_input(&s, GFXHOST_PAD_EAST, 0) == HDR_CAL_SAVE && s.screen == HDR_CAL_CLOSED);
    GfxhostHdrCal r;
    gfxhost__hdr_cal_result(&keep, &r);
    CHECK(r.have && r.paper_white == 190 && r.black_mnits == (int)lround(gfxhost__hdr_cal_nits(5) * 1000) && !strcmp(r.state, "calibrated"));
    CHECK(r.peak_nits == (int)lround(gfxhost__hdr_cal_nits(p0)));
    // B on the first page: cancel
    gfxhost__hdr_cal_begin(&s, "Mon A", NULL, 0, 0);
    CHECK(gfxhost__hdr_cal_input(&s, GFXHOST_PAD_SOUTH, 0) == HDR_CAL_CANCEL && s.screen == HDR_CAL_CLOSED);
    // the cards: about 8 % of the window each, apart, inside it, the same at 4K scaled
    HdrCalRect cr[2];
    int W[] = {1920, 1280, 3840, 2560, 800}, H[] = {1080, 720, 2160, 1080, 1280};
    for (int k = 0; k < 5; k++) {
        gfxhost__hdr_cal_cards(W[k], H[k], cr);
        double a = (double)cr[0].w * cr[0].h / ((double)W[k] * H[k]);
        CHECK(a > 0.04 && a < 0.085);
        CHECK(cr[0].x >= 0 && cr[1].x + cr[1].w <= W[k] && cr[0].y > 0 && cr[0].y + cr[0].h < H[k] && cr[0].x + cr[0].w < cr[1].x);
    }
    gfxhost__hdr_cal_cards(1920, 1080, cr);
    CHECK(cr[0].y == cr[1].y && cr[0].w == cr[1].w && cr[1].x - (cr[0].x + cr[0].w) > 400);
}

static void store(void) {   // displays.ini: round trip, one section per monitor, odd names, other lines kept, precedence
    snprintf(ini_path, sizeof ini_path, "/tmp/t_core_hdrcal_%d/nxglue/displays.ini", (int)getpid());
    gfxhost__host.setting = f_setting;
    unlink(ini_path);
    GfxhostHdrCalState a, b;
    gfxhost__hdr_cal_begin(&a, "DELL U2723QE (DP-1)", NULL, 0, 0);
    a.black_code = 40, a.peak_code = 780, a.paper = 220;
    CHECK(gfxhost__hdr_cal_store(&a) == 0);
    char key[160];
    gfxhost__hdr_display_key("LG [OLED] 42\t(HDMI-A-1)", key, sizeof key);
    gfxhost__hdr_cal_begin(&b, key, NULL, 0, 0);
    b.black_code = 3, b.peak_code = 700, b.paper = 120;
    CHECK(gfxhost__hdr_cal_store(&b) == 0);
    GfxhostHdrCal ca, cb, ex;
    gfxhost__hdr_cal_result(&a, &ex);
    CHECK(gfxhost__hdr_cal_load(ini_path, "DELL U2723QE (DP-1)", &ca) && ca.peak_nits == ex.peak_nits && ca.black_mnits == ex.black_mnits &&
          ca.paper_white == 220 && !strcmp(ca.state, "calibrated"));
    CHECK(gfxhost__hdr_cal_load(ini_path, key, &cb) && cb.paper_white == 120 && cb.peak_nits != ca.peak_nits);
    CHECK(!gfxhost__hdr_cal_load(ini_path, "Unknown monitor", &cb));
    // a second save of one monitor replaces its section (one section, the other kept)
    a.paper = 300;
    CHECK(gfxhost__hdr_cal_store(&a) == 0);
    const char *txt = slurp(ini_path);
    CHECK(txt && strstr(txt, "[DELL U2723QE (DP-1)]") && strstr(strstr(txt, "[DELL U2723QE (DP-1)]") + 1, "[DELL U2723QE (DP-1)]") == NULL);
    CHECK(gfxhost__hdr_cal_load(ini_path, "DELL U2723QE (DP-1)", &ca) && ca.paper_white == 300);
    CHECK(gfxhost__hdr_cal_load(ini_path, key, &cb) && cb.paper_white == 120);
    // the reopened screen starts at the saved values (within one step)
    GfxhostHdrCalState c;
    gfxhost__hdr_cal_begin(&c, "DELL U2723QE (DP-1)", &ca, 0, 0);
    CHECK(abs(c.black_code - 40) <= 1 && abs(c.peak_code - 780) <= 2 && c.paper == 300);
    // precedence (gfxhost__hdr_resolve): the port's non-Auto rows (its ini, or the environment) > the calibration > the default
    GfxhostHdrValues v;
    gfxhost__hdr_resolve(0, -1, 0, &ca, 0, 0, &v);
    CHECK(v.peak == (float)ca.peak_nits && fabsf(v.black - ca.black_mnits / 1000.0f) < 1e-6f && v.paper == 300 && !strcmp(v.src, "cal"));
    gfxhost__hdr_resolve(1500, -1, 0, &ca, 0, 0, &v);
    CHECK(v.peak == 1500 && v.paper == 300);                     // (a per-port peak overrides; the rest stays calibrated)
    gfxhost__hdr_resolve(0, 0, 160, &ca, 0, 0, &v);
    CHECK(v.black == 0 && v.paper == 160 && v.peak == (float)ca.peak_nits);
    gfxhost__hdr_resolve(0, -1, 0, NULL, 0, 0, &v);
    CHECK(v.peak == 1000 && v.black == 0 && v.paper == 203 && !strcmp(v.src, "default"));
}

static void menu_row(void) {   // the Display tab's row and the screen in the menu
    gfxhost__menu_test_reset();
    gfxhost__hdr_cal_test_reset();
    unlink(ini_path);
    static const GfxhostMenuPageSpec pages[] = {{.size = sizeof(GfxhostMenuPageSpec), .page = "display", .title = "Display"}};
    CHECK(gfxhost_menu_set_pages(NULL, pages, 1) == 0);
    const SetdescList *video[1];
    uint32_t nl = 0;
    CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
    CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
    gfxhost__sv_hdr_offered(true);
    // SDR output (every board): the row is not there
    tap(GFXHOST_PAD_GUIDE);
    CHECK(text_has("[Display]") && text_has("HDR output") && !text_has("Calibrate HDR"));
    tap(GFXHOST_PAD_START);
    // a HDR swapchain: the row shows under the HDR rows
    GfxhostHdrNow n = {.kind = GFXHOST_HDR_OUT_HDR10, .rows = {2, 0, -1, 0}};
    snprintf(n.display, sizeof n.display, "Test Monitor");
    gfxhost__hdr_now_set(&n);
    tap(GFXHOST_PAD_GUIDE);
    CHECK(text_has("Calibrate HDR"));
    CHECK(cursor_to("Calibrate HDR"));
    uint32_t g0 = gfxhost__hdr_cal_gen();
    GfxhostMenuOut o = tap(GFXHOST_PAD_EAST);
    CHECK(o.open && o.mask_game);
    CHECK(text_has("HDR calibration (1/2)") && text_has("[Test Monitor]") && hi_has("Black") && gfxhost__hdr_cal_gen() != g0);
    GfxhostHdrCalPattern p;
    gfxhost__hdr_cal_get(&p);
    CHECK(p.screen == HDR_CAL_RANGE);
    tap(GFXHOST_PAD_DPAD_RIGHT);
    CHECK(hi_has("Peak"));
    tap(GFXHOST_PAD_SOUTH);   // B: back to the tab, nothing saved
    CHECK(text_has("[Display]") && hi_has("Calibrate HDR") && access(ini_path, F_OK) != 0);
    gfxhost__hdr_cal_get(&p);
    CHECK(p.screen == HDR_CAL_CLOSED);
    // again: Up three times on black, A (paper), Up, A: saved for this monitor
    tap(GFXHOST_PAD_EAST);
    for (int i = 0; i < 12; i++) tap(GFXHOST_PAD_DPAD_UP);   // (code 12, 0.003 nits: displays.ini keeps thousandths)
    tap(GFXHOST_PAD_EAST);
    CHECK(text_has("HDR calibration (2/2)") && hi_has("Paper white"));
    tap(GFXHOST_PAD_DPAD_UP);
    dump("paper page");
    tap(GFXHOST_PAD_EAST);
    GfxhostHdrCal c;
    CHECK(gfxhost__hdr_cal_load(ini_path, "Test Monitor", &c) && c.paper_white == 210 && c.black_mnits == (int)lround(gfxhost__hdr_cal_nits(12) * 1000) && c.black_mnits > 0);
    CHECK(text_has("[Display]"));
    // the chord (Start) closes the screen and the menu, nothing saved; a per-port row shows the override note
    unlink(ini_path);
    n.rows[3] = 250;
    gfxhost__hdr_now_set(&n);
    tap(GFXHOST_PAD_EAST);
    CHECK(text_has("HDR calibration (1/2)") && text_has("A marked value is set in this game"));
    tap(GFXHOST_PAD_DPAD_UP);
    o = tap(GFXHOST_PAD_START);
    CHECK(!o.open && access(ini_path, F_OK) != 0);
    gfxhost__hdr_cal_get(&p);
    CHECK(p.screen == HDR_CAL_CLOSED);
    // back to SDR: the row hides again
    GfxhostHdrNow sdr = {.kind = GFXHOST_HDR_OUT_SDR};
    gfxhost__hdr_now_set(&sdr);
    now_ms += 1000;
    tap(GFXHOST_PAD_GUIDE);
    CHECK(text_has("[Display]") && !text_has("Calibrate HDR"));
    CHECK(!text_has("-- Now"));   // (no swapchain yet: no Now block)
    tap(GFXHOST_PAD_START);
}

static void now_block(void) {   // the Display tab's Now block (owner 12-07): read only, last on the tab
    gfxhost__menu_test_reset();
    gfxhost__hdr_cal_test_reset();
    gfxhost__display_now_reset();
    static const GfxhostMenuPageSpec pages[] = {{.size = sizeof(GfxhostMenuPageSpec), .page = "display", .title = "Display"}};
    CHECK(gfxhost_menu_set_pages(NULL, pages, 1) == 0);
    const SetdescList *video[1];
    uint32_t nl = 0;
    CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
    CHECK(gfxhost_menu_add_settings(NULL, video[0]) == 0);
    GfxhostDisplay d = {.target = "monitor", .mode_w = 2560, .mode_h = 1440, .mode_hz = 119.99, .mode_src = "kms", .sc_w = 2560,
                        .sc_h = 1440, .render_w = 1280, .render_h = 720, .scale = 0.5, .upscaler = "fsr1", .present = "mailbox"};
    snprintf(d.monitor, sizeof d.monitor, "Test Mon (DP-3)");
    gfxhost__display_now_set(&d);
    GfxhostHdrNow n = {.kind = GFXHOST_HDR_OUT_HDR10, .rows = {2, 0, -1, 0}};
    gfxhost__hdr_resolve_os(0, -1, 0, NULL, 1015, 0, "edid", &n.vals);
    gfxhost__hdr_now_set(&n);
    tap(GFXHOST_PAD_GUIDE);
    CHECK(cursor_to("Swapchain"));
    for (int i = 0; i < 6; i++) tap(GFXHOST_PAD_DPAD_DOWN);   // (the block's last line: the whole block is in view)
    dump("now block");
    CHECK(hi_has("HDR paper white") && hi_has("203 nits (default)"));
    CHECK(text_has("-- Now") && text_has("Test Mon (DP-3)") && text_has("2560x1440 at 120 Hz") && text_has("1280x720 x0.50 FSR 1"));
    CHECK(text_has("HDR10") && text_has("1015 nits (EDID)") && text_has("0.000 nits (default)"));
    // read only: A and Left / Right on a Now line change nothing (the menu stays on the line)
    CHECK(cursor_to("Swapchain"));
    tap(GFXHOST_PAD_EAST), tap(GFXHOST_PAD_DPAD_RIGHT);
    CHECK(hi_has("Swapchain") && hi_has("2560x1440"));
    // SDR: the HDR line says off
    GfxhostHdrNow sdr = {.kind = GFXHOST_HDR_OUT_SDR};
    gfxhost__hdr_now_set(&sdr);
    now_ms += 1000;
    tap(GFXHOST_PAD_START);
    tap(GFXHOST_PAD_GUIDE);
    CHECK(cursor_to("VRR"));
    tap(GFXHOST_PAD_DPAD_DOWN);
    CHECK(hi_has("HDR") && hi_has("off") && !text_has("1015 nits") && !text_has("nits (default)"));
    tap(GFXHOST_PAD_START);
    gfxhost__display_now_reset();
}

int main(void) {
    steps();
    trace();
    store();
    menu_row();
    now_block();
    unlink(ini_path);
    if (fails) { fprintf(stderr, "t_core_hdrcal: %d FAIL\n", fails); return 1; }
    printf("t_core_hdrcal: PASS\n");
    return 0;
}
