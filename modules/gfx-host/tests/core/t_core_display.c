// The "[display]" line (src/nvn/display_line.c): the field order and spelling the status parser reads, quoting, "-" for what is not known yet,
// the source tags, and requested / mismatch. Made-up values; no GPU, no window.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "display_line.h"
#include "vrr.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define EQ(d, want) do { char b[400]; gfxhost__display_format(&(d), b, sizeof b); if (strcmp(b, want)) { printf("FAIL line %d:\n got  %s\n want %s\n", __LINE__, b, want); fails++; } } while (0)

int main(void) {
    GfxhostDisplay d = {0};
    d.target = "monitor"; snprintf(d.monitor, sizeof d.monitor, "KTC H27T22 (HDMI-A-1)");
    d.mode_w = 1920, d.mode_h = 1080, d.mode_hz = 60.0, d.mode_src = "kms";
    d.sc_w = 1920, d.sc_h = 1080, d.render_w = 1280, d.render_h = 720, d.scale = 0.667, d.upscaler = "fsr1", d.present = "fifo";
    EQ(d, "[display] target=monitor monitor=\"KTC H27T22 (HDMI-A-1)\" mode=1920x1080@60(kms) swapchain=1920x1080(vk) render=1280x720(game) scale=0.667 upscaler=fsr1 present=fifo");
    d.req_w = 1280, d.req_h = 720;   // asked for 720p, got the monitor's 1080p
    EQ(d, "[display] target=monitor monitor=\"KTC H27T22 (HDMI-A-1)\" mode=1920x1080@60(kms) swapchain=1920x1080(vk) render=1280x720(game) scale=0.667 upscaler=fsr1 present=fifo requested=1280x720 mismatch=1");
    d.sc_w = 1280, d.sc_h = 720;     // got what was asked: no mismatch flag
    char b[400]; gfxhost__display_format(&d, b, sizeof b);
    CHECK(strstr(b, "requested=1280x720") && !strstr(b, "mismatch"));
    GfxhostDisplay v = {0};          // virtual output, nothing known yet (just after the swapchain)
    v.target = "virtual"; v.mode_hz = 60, v.mode_src = "sdl"; v.sc_w = 1278, v.sc_h = 692; v.upscaler = ""; v.present = "mailbox";
    EQ(v, "[display] target=virtual monitor=- mode=-@60(sdl) swapchain=1278x692(vk) render=- scale=- upscaler=- present=mailbox");
    GfxhostDisplay h = {0};
    h.target = "headless";
    EQ(h, "[display] target=headless monitor=- mode=- swapchain=- render=- scale=- upscaler=- present=-");
    GfxhostDisplay q = d; snprintf(q.monitor, sizeof q.monitor, "Bad \"name\"\n");   // quotes and control characters never break the line
    gfxhost__display_format(&q, b, sizeof b);
    CHECK(strstr(b, "monitor=\"Bad 'name'") && !strchr(b, '\n'));
    char s[16]; int n = gfxhost__display_format(&d, s, sizeof s);                      // truncation: snprintf semantics, still terminated
    CHECK(n > 100 && s[15] == 0 && strlen(s) == 15);
    uint8_t e[128] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};            // EDID monitor name: descriptor 0xFC, else maker id + product code
    e[8] = 0x2D, e[9] = 0x28, e[10] = 0x34, e[11] = 0x12;                    // (maker "KTC"-like id: 0x2D28 = 'K','T','H'... any 3 letters)
    char nm[32];
    CHECK(gfxhost__vrr_edid_name(e, sizeof e, nm, sizeof nm) && strlen(nm) == 8 && nm[3] == ' ' && !strcmp(nm + 4, "1234"));
    uint8_t *dd = e + 54 + 18 * 2;
    dd[3] = 0xFC; memcpy(dd + 5, "H27T22\n      ", 13);
    CHECK(gfxhost__vrr_edid_name(e, sizeof e, nm, sizeof nm) && !strcmp(nm, "H27T22"));
    CHECK(!gfxhost__vrr_edid_name(e, 64, nm, sizeof nm) && !*nm);
    if (!fails) printf("PASS: [display] line - field order, sources, quoting, unknown fields, requested / mismatch, truncation\n");
    return fails != 0;
}
