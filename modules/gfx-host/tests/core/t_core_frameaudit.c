// SPDX-License-Identifier: MIT
// The frame audit's classifier (frame_audit.c): made-up frames of the shapes in research/no-fixed-frames-20261202.md
// section 1-2 (sizes only, no game data). No GPU.
#include <stdio.h>
#include <string.h>
#include "frame_audit.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static FaFrame F;
static void frame(uint32_t dw, uint32_t dh, uint32_t aw, uint32_t ah, uint32_t pw, uint32_t ph, bool ps) {
    memset(&F, 0, sizeof F);
    F.dw = dw, F.dh = dh, F.aw = aw, F.ah = ah, F.pw = pw, F.ph = ph, F.p_scalable = ps, F.post = FA_K_LINEAR, F.inframe = -1;
}
static void tgt(uint32_t w, uint32_t h, bool s, bool ui) { F.t[F.nt++] = (FaTarget){w, h, s, ui}; }
static char L[640];
static FaResult R;
static void run(void) { fa_classify(&F, &R); fa_format(&F, &R, L, sizeof L); printf("  %s\n", L); }

int main(void) {
    // A-shape at 720p: everything scalable, presented 1280x720 = A: nothing resampled
    frame(1280, 720, 1280, 720, 1280, 720, true);
    tgt(1280, 720, true, false); tgt(640, 360, true, false);
    run();
    CHECK(R.resamples == 0 && R.present_1to1 && R.nfixed == 0 && R.pct == 100);
    CHECK(strstr(L, "upscale=none kind=- resamples=0 present=1:1 fixed=0 targets=1280x720s,640x360s"));
    // class C at 720p (fixed chain): scene 1280x720 scalable, UI base + presented 1920x1080 not scalable
    frame(1280, 720, 1280, 720, 1920, 1080, false);
    tgt(1280, 720, true, false); tgt(1920, 1080, false, false); tgt(960, 540, false, false);
    run();
    CHECK(R.resamples == 2 && !R.present_1to1 && R.nfixed == 2);
    CHECK(strstr(L, "upscale=game+present") && strstr(L, "present=1920x1080->1280x720") && strstr(L, "fixed_sizes=1920x1080,960x540"));
    CHECK(strstr(L, "targets=1920x1080F,1280x720s,960x540F"));
    // the same game at 1080: the fixed chain equals A, not counted; scene 1920x1080 too: nothing
    frame(1920, 1080, 1920, 1080, 1920, 1080, false);
    tgt(1920, 1080, true, false); tgt(1920, 1080, false, false); tgt(960, 540, false, false);
    run();
    CHECK(R.resamples == 0 && R.nfixed == 0 && strstr(L, "1920x1080f"));
    // 800p (16:10): A = the fitted 1280x720 box, UI group at A, in-frame up from a 67% scene
    frame(1280, 800, 1280, 720, 1280, 720, true);
    tgt(1280, 720, true, true); tgt(853, 480, true, false); tgt(427, 240, true, false);
    F.inframe = FA_K_AA_FSR1, F.isw = 853, F.ish = 480, F.idw = 1280, F.idh = 720;
    run();
    CHECK(R.resamples == 1 && R.present_1to1 && R.nfixed == 0 && R.pct == 67);
    CHECK(strstr(L, "drawable=1280x800 A=1280x720 ui=1280x720 scene=853x480 pct=67 upscale=in-frame kind=aa+fsr1 resamples=1"));
    CHECK(strstr(L, "targets=1280x720u,853x480s,427x240s"));
    // Console x window scale (900-line game in a 720p window): scene + presented 1067x600, present upscales (fsr1)
    frame(1280, 720, 1280, 720, 1067, 600, true);
    tgt(1067, 600, true, false);
    F.post = FA_K_FSR1;
    run();
    CHECK(R.resamples == 1 && !R.present_1to1 && R.pct == 83 && R.nfixed == 0 && strstr(L, "upscale=present kind=fsr1"));
    // the in-frame step at 100% (same size): no resample
    frame(1280, 720, 1280, 720, 1280, 720, true);
    tgt(1280, 720, true, true);
    F.inframe = FA_K_AA_LINEAR, F.isw = 1280, F.ish = 720, F.idw = 1280, F.idh = 720;
    run();
    CHECK(R.resamples == 0 && strstr(L, "upscale=none"));
    // fractions of A are not fixed (1 pixel slack, both roundings); other sizes are
    CHECK(fa_size_fits(1280, 720, 1280, 720) && fa_size_fits(640, 360, 1280, 720) && fa_size_fits(427, 240, 1280, 720));
    CHECK(fa_size_fits(426, 240, 1280, 720) && !fa_size_fits(1920, 1080, 1280, 720) && !fa_size_fits(1600, 900, 1280, 720));
    CHECK(!fa_size_fits(100, 100, 0, 0));
    // collector: nothing noted -> no judgement (no crash), a frame noted -> classified
    fa_test_reset();
    fa_present(1, 1280, 720, 1280, 720, 1280, 720, true, FA_K_LINEAR);
    for (int i = 0; i < 31; i++) { fa_note_target(1280, 720, true, false); fa_present(2 + i, 1280, 720, 1280, 720, 1280, 720, true, FA_K_LINEAR); }
    printf("t_core_frameaudit: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
