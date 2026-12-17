// The kernel-free run-ident line (src/ident_line.c, nxglue_ident.h, NXGLUE_RT_ABI 7), linked with ident_line.o alone:
// no kernel symbol (a port without the core/rt kernel links only this object). SPDX-License-Identifier: MIT
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_ident.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef PATH_MAX
#define PATH_MAX MAX_PATH
#endif
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

__attribute__((section(".note.nxglue"), used, aligned(4))) static const struct {
    uint32_t namesz, descsz, t; char name[8]; char desc[16];
} note_lib = {7, 16, 1, "nxglue", "alone-lib=4.5.6"};

static char got[NXGLUE_IDENT_LINE_MAX];
static int calls;
static void logf_(void *ctx, const char *line) { CHECK(ctx == &calls); calls++; snprintf(got, sizeof got, "%s", line); }

int main(void) {
    char line[NXGLUE_IDENT_LINE_MAX], exe[PATH_MAX], want[PATH_MAX + 8];
    size_t n = nxrt_ident_format(line, sizeof line, 0x0004000000AB0100ull, "zk 1");
    CHECK(n > 0 && n == strlen(line) && line[n - 1] == '\n');
    CHECK(!strncmp(line, "[run-ident] v1 rt=", 18));
    CHECK(strstr(line, " title=0004000000ab0100 gamelib=zk%201 port=- ") != NULL);   // (no FDO note: port=-)
    CHECK(strstr(line, " alone-lib=4.5.6 ") != NULL);
#ifdef _WIN32
    // (Windows, plan W3: the PE image's path and its CodeView build id, 16 bytes hex)
    DWORD el = GetModuleFileNameA(NULL, exe, sizeof exe);
    CHECK(el > 0 && el < sizeof exe && !strchr(exe, ' '));   // (put_word spells a blank %20: the test paths have none)
    snprintf(want, sizeof want, " exe=%s ", exe);
    CHECK(strstr(line, want) != NULL);
    const char *bid = strstr(line, " exe_bid=");
    CHECK(bid && strspn(bid + 9, "0123456789abcdef") == 32);
#else
    CHECK(realpath("/proc/self/exe", exe) != NULL);
    snprintf(want, sizeof want, " exe=%s ", exe);
    CHECK(strstr(line, want) != NULL);
#endif
    CHECK(nxrt_ident_format(line, sizeof line, 0, NULL) > 0 && strstr(line, " gamelib=- ") != NULL);
    char small[40];
    n = nxrt_ident_format(small, sizeof small, 1, "x");
    CHECK(n == sizeof small - 1 && small[n - 1] == '\n' && small[n] == 0);   // (cut short: still one line)
    CHECK(nxrt_ident_format(NULL, 8, 1, "x") == 0 && nxrt_ident_format(small, 0, 1, "x") == 0);
    CHECK(nxrt_ident_line(0x0004000000AB0100ull, "zk", logf_, &calls) == 1);
    CHECK(nxrt_ident_line(0x0004000000AB0100ull, "zk", logf_, &calls) == 0);   // (once per process)
    CHECK(calls == 1 && strstr(got, " gamelib=zk port=") != NULL);
    if (!fails) fprintf(stderr, "ok: t_ident_alone: the line without the kernel, once per process\n");
    return fails ? 1 : 0;
}
