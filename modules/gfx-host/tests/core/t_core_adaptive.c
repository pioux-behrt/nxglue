// Adaptive performance (src/nvn/adaptive.c, CONTRACTS §1.33): the arbiter with both levers against a simulated plant.
// No GPU, no clock: each frame the game thread's pacer (fps_target.c) and the render thread's scale lever
// (output_scale.c) run in turn on simulated time. The plant: the game's GPU time G = a + b x factor^2, the window
// step W constant, the CPU's own time per frame; a frame takes max(CPU, G + W) (the game thread waits on the GPU).
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "adaptive.h"
#include "fps_target.h"
#include "output_scale.h"
#include "aspect_layout.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

typedef struct { double a, b, w, cpu; double spike_every_s, spike_ms; double wobble; } Plant;
static uint64_t T;
static int scale_moves, rate_moves;
static double last_f, last_r;

static void start(int mode, uint32_t levers, uint32_t cls, uint32_t flags) {
    gfxhost__fr_reset();
    GfxhostFrameRate d = {sizeof d, cls, flags | GFXHOST_FR_LIBRARY_PACES, 0};
    gfxhost__fr_declare(&d);
    adaptive_test_reset();
    adaptive_test_mode(mode);
    adaptive_test_levers(levers);
    output_scale_test_reset();
    T += 100000000000ull;   // (a fresh stretch of time: nothing recent)
    scale_moves = rate_moves = 0, last_f = 1.0, last_r = 0;
}

// s seconds of frames on a 60 Hz display, Frame rate = Auto
static void run(const Plant *p, double s) {
    uint64_t end = T + (uint64_t)(s * 1e9);
    double next_spike = T / 1e9 + p->spike_every_s;
    while (T < end) {
        double f = output_scale_dynamic_factor();
        double t = T / 1e9;
        double G = p->a + p->b * f * f;
        if (p->wobble) G *= 1 + p->wobble * (fmod(t, 4.0) < 2.0 ? 1 : -1);   // (±wobble every 2 s)
        uint64_t until = gfxhost__fr_frame(T, 60, false, 1, GFXHOST_FPS_AUTO);
        if (until > T) T = until;
        gfxhost__fr_waited(T);
        OutScale o;
        output_scale_set_repeat(false);
        output_scale(1920, 1080, ASPECT_FILL, T / 1e9, G, p->w, &o);
        double work = fmax(p->cpu, G + p->w);
        if (p->spike_every_s > 0 && t >= next_spike) work += p->spike_ms, next_spike += p->spike_every_s;
        T += (uint64_t)(work * 1e6);
        double nf = output_scale_dynamic_factor(), nr = gfxhost__fr_rate_now();
        if (fabs(nf - last_f) > 1e-9) scale_moves++;
        if (last_r > 0 && fabs(nr - last_r) > 0.01) rate_moves++;
        last_f = nf, last_r = nr;
    }
}
static double rate(void) { return gfxhost__fr_rate_now(); }
static double fac(void) { return output_scale_dynamic_factor(); }
#define BOTH (ADAPTIVE_LEVER_SCALE | ADAPTIVE_LEVER_FPS)

int main(void) {
    // 1. GPU-bound, fits at a lower factor (G + W 21 ms at 1.0): Favor frame rate lowers the scale, keeps 60
    Plant p1 = {.a = 2, .b = 18, .w = 1, .cpu = 4};
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p1, 30);
    CHECK(fabs(rate() - 60) < 0.01);
    CHECK(fac() < 0.85 && fac() > 0.5);
    CHECK(scale_moves <= 3 && rate_moves == 0);
    printf("  FR fits: factor %.2f, %.0f fps, %d scale / %d rate moves\n", fac(), rate(), scale_moves, rate_moves);
    // ... Favor resolution: one rung down (30), the scale stays at 1
    start(ADAPTIVE_RESOLUTION, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p1, 30);
    CHECK(fabs(rate() - 30) < 0.01 && fabs(fac() - 1.0) < 1e-6);
    CHECK(rate_moves == 1 && scale_moves == 0);
    printf("  RES fits: factor %.2f, %.0f fps, %d scale / %d rate moves\n", fac(), rate(), scale_moves, rate_moves);

    // 2. GPU-bound, the floor does not fit 60 (G 16 + 8 f^2: 19 ms at the floor 0.5): Favor frame rate takes the scale
    // to its floor, then one rung (30), and the scale climbs back as far as it fits; few moves
    Plant p2 = {.a = 16, .b = 8, .w = 1, .cpu = 4};
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p2, 90);
    CHECK(fabs(rate() - 30) < 0.01);
    CHECK(fac() >= 0.75 - 1e-6);   // (G 16 + 8 f^2 at 30 fps: 0.8 fits the 29 ms budget with the raise's room, 0.9 not)
    CHECK(scale_moves + rate_moves <= 8);
    printf("  FR floor: factor %.2f, %.0f fps, %d scale / %d rate moves\n", fac(), rate(), scale_moves, rate_moves);

    // 3. CPU-bound (25 ms of CPU, the GPU 5 ms): both modes lower the rate one rung, the scale untouched
    Plant p3 = {.a = 2, .b = 2, .w = 1, .cpu = 25};
    for (int m = ADAPTIVE_RESOLUTION; m <= ADAPTIVE_FRAMERATE; m++) {
        start(m, BOTH, GFXHOST_TIMING_TIME, 0);
        run(&p3, 30);
        CHECK(fabs(rate() - 30) < 0.01 && fabs(fac() - 1.0) < 1e-6 && rate_moves == 1 && scale_moves == 0);
    }
    // ... a fixed-step port without a catch-up clock: no rung to go to, nothing moves
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_FIXED, 0);
    run(&p3, 30);
    CHECK(fabs(rate() - 60) < 0.01 && fabs(fac() - 1.0) < 1e-6 && scale_moves == 0);

    // 4. Off: nothing moves, whatever the load (the pacer holds Auto's top rung)
    start(ADAPTIVE_OFF, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p1, 20);
    run(&p3, 20);
    CHECK(fabs(rate() - 60) < 0.01 && fabs(fac() - 1.0) < 1e-6 && scale_moves == 0 && rate_moves == 0);

    // 5. The scale lever not enabled (library default: fps only): GPU-bound frames move the rate only
    start(ADAPTIVE_FRAMERATE, ADAPTIVE_LEVER_FPS, GFXHOST_TIMING_TIME, 0);
    run(&p1, 30);
    CHECK(fabs(fac() - 1.0) < 1e-6 && fabs(rate() - 30) < 0.01);

    // 6. 150 ms spikes every 5 s on a light scene: no move
    Plant p6 = {.a = 3, .b = 4, .w = 1, .cpu = 5, .spike_every_s = 5, .spike_ms = 150};
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p6, 60);
    CHECK(scale_moves == 0 && rate_moves == 0);

    // 7. A load at the threshold (G + W 14.5 ms ±5% every 2 s) for 5 minutes: few moves, no pumping
    Plant p7 = {.a = 3, .b = 10.5, .w = 1, .cpu = 4, .wobble = 0.05};
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p7, 300);
    CHECK(scale_moves + rate_moves <= 6);
    printf("  threshold 5 min: %d scale / %d rate moves, factor %.2f, %.0f fps\n", scale_moves, rate_moves, fac(), rate());

    // 8. Recovery: the heavy scene of case 2 ends; Favor frame rate brings the rate back first, then the scale holds
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);
    run(&p2, 60);
    CHECK(fabs(rate() - 30) < 0.01);
    Plant p8 = {.a = 2, .b = 6, .w = 1, .cpu = 4};
    run(&p8, 90);
    CHECK(fabs(rate() - 60) < 0.01 && fac() > 0.95);
    printf("  recovery: factor %.2f, %.0f fps\n", fac(), rate());

    // 9. (HOST_ABI 46) an outside renderer without GFXHOST_VK_EXTERNAL_F_SCALES: the scale lever held, the rate moves
    // as in case 5; released (F_SCALES), case 1 again
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);
    adaptive_ext_hold(true);
    CHECK(!adaptive_scale_lever() && adaptive_fps_lever());
    run(&p1, 30);
    CHECK(fabs(fac() - 1.0) < 1e-6 && scale_moves == 0 && fabs(rate() - 30) < 0.01);
    start(ADAPTIVE_FRAMERATE, BOTH, GFXHOST_TIMING_TIME, 0);   // (the reset releases it)
    CHECK(adaptive_scale_lever());
    adaptive_ext_hold(false);
    run(&p1, 30);
    CHECK(fac() < 0.85 && fabs(rate() - 60) < 0.01);
    printf("  outside renderer: held factor 1.00 (rate moves); with F_SCALES factor %.2f\n", fac());

    if (!fails) printf("PASS: adaptive performance - Favor frame rate / resolution orders, hand-over at the floor, CPU-bound to the rate only, Off moves nothing, lever enablement, spikes, threshold without pumping, recovery, an outside renderer's held lever\n");
    return fails != 0;
}
