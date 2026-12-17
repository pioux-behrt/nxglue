// The software keyboard rows' pure part (binders/nxglue_rt_swkbd.h, NXRT_SWKBD_CORE_ONLY): the ShowKeyboardArg fields
// (title, lengths and their clamps, mode and password flags, the answer's form, the initial text from the work buffer),
// UTF-16 <-> UTF-8 (surrogate pairs, lone surrogates, cut at the buffer), and the answer written to the game's String
// buffer in either form. A made-up arg block; no guest. (make binders-swkbd, part of make test)
// SPDX-License-Identifier: MIT
#include <stdio.h>
#define NXRT_SWKBD_CORE_ONLY 1
#include "nxglue_rt_swkbd.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t arg[0x4d8], wb[0x400];
static void put32(size_t off, uint32_t v) { memcpy(arg + off, &v, 4); }
static void put16s(uint8_t *b, size_t off, const char *ascii) { for (size_t i = 0; ascii[i]; i++) { uint16_t u = (uint8_t)ascii[i]; memcpy(b + off + 2 * i, &u, 2); } }

int main(void) {
    NxrtSwkbdArg a;
    // a name entry as the probed games make it: max 10, min 1, UTF-8 answer, header "Name", initial "Link" at 0x20
    memset(arg, 0, sizeof arg), memset(wb, 0, sizeof wb);
    put32(NXRT_SWKBD_OFF_MAX, 10), put32(NXRT_SWKBD_OFF_MIN, 1);
    arg[NXRT_SWKBD_OFF_UTF8] = 1;
    put16s(arg, NXRT_SWKBD_OFF_HEADER, "Name");
    put32(NXRT_SWKBD_OFF_INIT_OFF, 0x20), put32(NXRT_SWKBD_OFF_INIT_LEN, 4);
    put16s(wb, 0x20, "Link");
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(a.max == 10 && a.min == 1 && a.utf8 && !strcmp(a.title, "Name") && !strcmp(a.initial, "Link") && a.flags == 0);
    // no work buffer: no initial text; an empty name capitalises its first letter
    nxrt_swkbd_parse(arg, NULL, &a);
    CHECK(!strcmp(a.initial, "") && a.flags == NXRT_SWKBD_F_UPPER_FIRST);
    // the guide text when the header is empty; non-ASCII titles get '?'; no text: "Name"
    memset(arg + NXRT_SWKBD_OFF_HEADER, 0, 130);
    put16s(arg, NXRT_SWKBD_OFF_GUIDE, "Enter a name");
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(!strcmp(a.title, "Enter a name"));
    uint16_t jp[3] = {0x540D, 0x524D, 0};   // (two CJK characters)
    memcpy(arg + NXRT_SWKBD_OFF_HEADER, jp, 6);
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(!strcmp(a.title, "??"));
    memset(arg + NXRT_SWKBD_OFF_HEADER, 0, 130), memset(arg + NXRT_SWKBD_OFF_GUIDE, 0, 514);
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(!strcmp(a.title, "Name"));
    // lengths: 0 / negative max = 64; past 255 = 255; min above max = max; negative min = 0
    put32(NXRT_SWKBD_OFF_MAX, 0), put32(NXRT_SWKBD_OFF_MIN, 0xFFFFFFFFu);
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(a.max == 64 && a.min == 0);
    put32(NXRT_SWKBD_OFF_MAX, 500), put32(NXRT_SWKBD_OFF_MIN, 600);
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(a.max == 255 && a.min == 255);
    // mode 1 numeric, 2 ASCII; password mode 1; UTF-16 answer
    put32(NXRT_SWKBD_OFF_MODE, 1), put32(NXRT_SWKBD_OFF_PASSWORD, 1), arg[NXRT_SWKBD_OFF_UTF8] = 0;
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(a.flags == (NXRT_SWKBD_F_DIGITS | NXRT_SWKBD_F_SECRET) && !a.utf8);
    put32(NXRT_SWKBD_OFF_MODE, 2), put32(NXRT_SWKBD_OFF_PASSWORD, 0);
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(a.flags == NXRT_SWKBD_F_ASCII);
    // the initial text in UTF-16 with a surrogate pair and a lone surrogate
    uint16_t init[5] = {'A', 0xD83D, 0xDE00, 0xDC00, 'z'};
    memcpy(wb + 0x100, init, sizeof init);
    put32(NXRT_SWKBD_OFF_INIT_OFF, 0x100), put32(NXRT_SWKBD_OFF_INIT_LEN, 5);
    nxrt_swkbd_parse(arg, wb, &a);
    CHECK(!strcmp(a.initial, "A\xf0\x9f\x98\x80\xef\xbf\xbdz"));   // (A, U+1F600, U+FFFD, z)
    // UTF-8 -> UTF-16 and back, cut at the buffer
    uint16_t u[8];
    CHECK(nxrt_swkbd_u8_to_u16("A\xc3\xa9\xf0\x9f\x98\x80", u, 8) == 4 && u[0] == 'A' && u[1] == 0xE9 && u[2] == 0xD83D && u[3] == 0xDE00 && u[4] == 0);
    CHECK(nxrt_swkbd_u8_to_u16("A\xc3\xa9\xf0\x9f\x98\x80", u, 4) == 2 && u[2] == 0);   // (the pair does not fit with the 0)
    char s8[8];
    CHECK(nxrt_swkbd_u16_to_u8(init, 5, s8, sizeof s8) == 5 && !strcmp(s8, "A\xf0\x9f\x98\x80"));   // (U+FFFD does not fit)
    // the answer: UTF-8 zero-filled and cut at a code point; UTF-16 with its terminator
    uint8_t dst[16];
    memset(dst, 0xAA, sizeof dst);
    nxrt_swkbd_answer(dst, 8, "Akira", true);
    CHECK(!strcmp((char *)dst, "Akira") && dst[7] == 0 && dst[8] == 0xAA);
    nxrt_swkbd_answer(dst, 4, "a\xc3\xa9\xc3\xa9", true);   // (4 bytes: "a" + one é + NUL)
    CHECK(!strcmp((char *)dst, "a\xc3\xa9"));
    nxrt_swkbd_answer(dst, 16, "Mio", false);
    uint16_t w[4];
    memcpy(w, dst, 8);
    CHECK(w[0] == 'M' && w[1] == 'i' && w[2] == 'o' && w[3] == 0);
    nxrt_swkbd_answer(dst, 5, "Akira", false);   // (5 bytes: 2 units, the last the 0)
    memcpy(w, dst, 4);
    CHECK(w[0] == 'A' && w[1] == 0 && dst[4] == 0);
    if (fails) { fprintf(stderr, "t_swkbd: %d failure(s)\n", fails); return 1; }
    printf("t_swkbd: ok\n");
    return 0;
}
