// The run-ident line (core/rt src/ident.c): the executable's path and build id, the libraries' "nxglue" notes, the
// port commit of the FDO package note, the game code id. SPDX-License-Identifier: MIT
#include "tk.h"
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

#include "nxglue_ident.h"

void nxrt_ident_log(void);   // (src/kernel/internal.h: not part of the ABI)

// Two notes as a linked library and the link step would write them (one value with a blank).
#define NOTE(sym, nm, type, str) \
    __attribute__((section(".note.nxglue"), used, aligned(4))) static const struct { \
        uint32_t namesz, descsz, t; char name[(sizeof nm + 3) & ~3u]; char desc[(sizeof str + 3) & ~3u]; \
    } sym = {sizeof nm, sizeof str, type, nm, str}
NOTE(note_lib, "nxglue", 1, "test-lib=1.2.3+gabc");
NOTE(note_sp, "nxglue", 1, "test-two=a b");
NOTE(note_pkg, "FDO", 0xcafe1a7eu, "{\"nxglue_port\":\"0123456789ab.dirty\"}");

static void t_line(void) {
    tk_boot(0);
    nxrt_ident_log();
    nxrt_ident_log();   // (once per process)
    const char *l = strstr(W->log, "[run-ident] v1 ");
    CHECK(l != NULL);
    CHECK(strstr(l + 1, "[run-ident]") == NULL);
    const char *e = strchr(l, '\n');
    CHECK(e != NULL);
    char line[4096];
    size_t n = (size_t)(e - l);
    CHECK(n < sizeof line);
    memcpy(line, l, n), line[n] = 0;
    CHECK(strstr(line, " gamelib=- ") != NULL);   // (no game code library in the test world)
    CHECK(strstr(line, " port=0123456789ab.dirty ") != NULL);
    CHECK(strstr(line, " test-lib=1.2.3+gabc ") != NULL);
    CHECK(strstr(line, " test-two=a%20b ") != NULL);
    char exe[PATH_MAX], want[PATH_MAX + 8];
    CHECK(realpath("/proc/self/exe", exe) != NULL);
    snprintf(want, sizeof want, " exe=%s ", exe);
    CHECK(strstr(line, want) != NULL);
    const char *b = strstr(line, " exe_bid=");
    CHECK(b != NULL);
    CHECK(b[9] != '-' && b[9] != 0);   // (the test links with a GNU build id)
}


// (NXGLUE_RT_ABI 7) the kernel's line went through the kernel-free call: a later standalone call writes nothing
static void t_line_once(void) {
    tk_boot(0);
    nxrt_ident_log();
    CHECK(nxrt_ident_line(1, "x", NULL, NULL) == 0);
    char line[NXGLUE_IDENT_LINE_MAX];
    CHECK(nxrt_ident_format(line, sizeof line, 0x0100ABCD00001000ull, "gl") > 0);
    CHECK(strstr(line, " title=0100abcd00001000 gamelib=gl port=0123456789ab.dirty ") != NULL);
}

static const th_case cases[] = {
    TH_CASE(t_line, "run-ident"),
    TH_CASE(t_line_once, "run-ident: the kernel-free call shares the once"),
};
TH_MAIN(cases)
