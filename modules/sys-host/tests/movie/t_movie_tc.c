// tests/movie/t_movie_tc.c: the per-box movie transcode through its public calls (include/syshost_movie_transcode.h,
// CONTRACTS 4.14.2), no FFmpeg linked (the dispatcher opens one, like t_movie_loop). Forced (MOVIE_TRANSCODE=vp9) on
// tests/movie/data: the plan finds the one H.264 clip; with an FFmpeg that has a VP9 encoder the run writes it (12
// frames, manifest line), a second plan finds nothing left; with none the result is E_NOTOOL with the reason.
// Also a tool: t_movie_tc <romfs dir> <out dir> [plan] runs it on a game's romfs (measurements).
// SPDX-License-Identifier: MIT
#include "th.h"
#include "syshost_movie_transcode.h"
#include "../../src/movie/movie_tcman.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../../src/front/nxglue_debug.h"

static void t_log(void *u, const char *line) { (void)u; fprintf(stderr, "%s\n", line); }
static void t_progress(void *u, uint64_t done, uint64_t total, const char *step) {
    static time_t last;
    (void)u;
    if (time(NULL) != last) last = time(NULL), fprintf(stderr, "progress %llu / %llu us (%s)\n", (unsigned long long)done, (unsigned long long)total, step ? step : "");
}

static void t_forced_vp9(void) {
    char dir[] = "/tmp/t_movie_tc.XXXXXX", why[600], cmd[600];
    CHECK(mkdtemp(dir) != NULL);
    const char *fd = getenv("T_FFMPEG_DIR");
    if (fd && *fd) setenv("SYSHOST_MOVIE_FFMPEG", "bundled", 1), setenv("NXGLUE_FFMPEG_DIR", fd, 1);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec", "off");
    const char *data = getenv("T_MOVIE_DATA");
    SyshostMovieTranscode t = {sizeof t, data && *data ? data : "tests/movie/data", dir, NULL, t_progress, NULL, t_log};
    setenv("SYSHOST_MOVIE_TRANSCODE", "vp9", 1);
    int plan = syshost_movie_transcode_plan(&t, why, sizeof why);
    fprintf(stderr, "plan: %d (%s)\n", plan, why);
    if (plan == SYSHOST_MOVIE_TC_E_NOTOOL) {
        EXPECT(strstr(why, "encoder") || strstr(why, "decoder") || strstr(why, "muxer"));
        printf("SKIP t_forced_vp9_run: no FFmpeg here with a VP9 encoder (%s)\n", why);
    } else {
        EXPECT_EQ(plan, 1);
        int run = syshost_movie_transcode_run(&t, why, sizeof why);
        fprintf(stderr, "run: %d (%s)\n", run, why);
        EXPECT_EQ(run, 1);
        MovieTcEntry e;
        CHECK(movie_tc_find(dir, "clip-h264.mp4", &e));
        EXPECT_EQ(e.frames, 12);
        EXPECT(!strcmp(e.src, "h264") && !strcmp(e.dst, "vp9"));
        EXPECT_EQ(syshost_movie_transcode_plan(&t, why, sizeof why), 0);   // cached now
    }
    setenv("SYSHOST_MOVIE_TRANSCODE", "off", 1);
    EXPECT_EQ(syshost_movie_transcode_plan(&t, why, sizeof why), 0);
    unsetenv("SYSHOST_MOVIE_TRANSCODE");
    SyshostMovieTranscode bad = {sizeof bad, NULL, dir, NULL, NULL, NULL, t_log};
    EXPECT_EQ(syshost_movie_transcode_run(&bad, why, sizeof why), SYSHOST_MOVIE_TC_E_INVALID);
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    CHECK(system(cmd) == 0);
}

static const th_case cases[] = {
    TH_CASE(t_forced_vp9, "CONTRACTS 4.14.2"),
};
int main(int argc, char **argv) {
    if (argc >= 3) {   // the tool
        char why[600];
        SyshostMovieTranscode t = {sizeof t, argv[1], argv[2], NULL, t_progress, NULL, t_log};
        bool plan = argc > 3 && !strcmp(argv[3], "plan");
        int rc = plan ? syshost_movie_transcode_plan(&t, why, sizeof why) : syshost_movie_transcode_run(&t, why, sizeof why);
        printf("%s: %d %s\n", plan ? "plan" : "run", rc, why);
        return rc < 0 ? 1 : 0;
    }
    return th_main(argc, argv, cases, sizeof(cases) / sizeof(cases[0]), __FILE__);
}
