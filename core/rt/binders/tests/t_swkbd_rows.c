// The software keyboard rows in table mode (binders/nxglue_rt_swkbd.h, NXRT_SWKBD_ROWS_TABLE) on a made-up register
// file, built twice: AArch64 (T_SWKBD_A32 unset) and AArch32 (T_SWKBD_A32=1: ILP32 manglings, 4-byte String fields and
// size queries). Lookup by name (the other ABI's manglings miss), ShowKeyboard answers the scripted text into the game's
// String buffer, the InlineKeyboard size queries. No guest, no keyboard. (make binders-swkbd, part of make test)
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../nxglue_debug.h"
static uint8_t mem[0x2000];   // (the guest window: guest address = offset)
static unsigned entries;
#define LOG(...) ((void)0)
#define NXRT_SWKBD_BLOCK_BEGIN() ((void)0)
#define NXRT_SWKBD_BLOCK_END() ((void)0)
#define NXRT_SWKBD_ENTRY(title, initial, min, max, flags, out, cap) (entries++, snprintf(out, cap, "Mario"), 1u)
#define NXRT_SWKBD_ROWS_TABLE 1
#ifdef T_SWKBD_A32
#define GUESTLIFTER_A32 1
typedef struct { uint32_t r[16]; } Cpu32;
#define G2H(a) ((void *)(mem + (a)))
#define REG(c, i) ((c)->r[i])
#define ADDR(a) ((uint32_t)(a))
#define SZ "j"
#define PTRSZ 4
typedef Cpu32 TCpu;
#else
typedef struct { uint64_t x[31]; } Cpu;
#define REG(c, i) ((c)->x[i])
#define ADDR(a) ((uint64_t)(uintptr_t)(mem + (a)))
#define SZ "m"
#define PTRSZ 8
typedef Cpu TCpu;
#endif
#include "nxglue_rt_swkbd.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define I(x) "_ZN2nn5swkbd14InlineKeyboard" x
static void putp(size_t off, uint64_t v) { memcpy(mem + off, &v, PTRSZ); }

int main(void) {
    static const char *names[] = {"_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", I("10InitializeEPv"),
        I("8FinalizeEv"), I("4CalcEv"), I("6AppearERKNS0_9AppearArgE"), I("9DisappearEv"), I("12SetInputTextERKNS0_9InputTextE"),
        I("12SetCursorPosEi"), I("8GetImageEPv" SZ), "_ZNK2nn5swkbd14InlineKeyboard13GetWindowSizeEPiS2_",
        I("25GetImageMemoryRequirementEP" SZ "S2_")};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) CHECK(nxrt_swkbd__symbol(names[i]) != NULL);
#ifdef T_SWKBD_A32
    CHECK(!nxrt_swkbd__symbol(I("8GetImageEPvm")) && !nxrt_swkbd__symbol(I("25GetImageMemoryRequirementEPmS2_")));
#else
    CHECK(!nxrt_swkbd__symbol(I("8GetImageEPvj")) && !nxrt_swkbd__symbol(I("25GetImageMemoryRequirementEPjS2_")));
#endif
    CHECK(!nxrt_swkbd__symbol("_ZN2nn5swkbd5OtherEv"));

    // ShowKeyboard(String *out @0x100 = {ptr 0x200, size 32}, arg @0x400): UTF-8 answer, max 10 (no keyboard: scripted)
    TCpu c;
    memset(&c, 0, sizeof c), memset(mem, 0, sizeof mem);
    putp(0x100, ADDR(0x200)), putp(0x100 + PTRSZ, 32);
    uint32_t mx = 10;
    memcpy(mem + 0x400 + NXRT_SWKBD_OFF_MAX, &mx, 4);
    mem[0x400 + NXRT_SWKBD_OFF_UTF8] = 1;
    REG(&c, 0) = ADDR(0x100), REG(&c, 1) = ADDR(0x400);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:swkbd_text", NULL);
    nxrt_swkbd__symbol(names[0])(&c);
    CHECK(REG(&c, 0) == 0 && entries == 1 && !strcmp((const char *)mem + 0x200, "Mario"));
    // a null arg: success, nothing asked
    REG(&c, 0) = ADDR(0x100), REG(&c, 1) = 0;
    nxrt_swkbd__symbol(names[0])(&c);
    CHECK(REG(&c, 0) == 0 && entries == 1);
    // Initialize: true; the window and image size queries
    nxrt_swkbd__symbol(names[1])(&c);
    CHECK(REG(&c, 0) == 1);
    REG(&c, 1) = ADDR(0x600), REG(&c, 2) = ADDR(0x608);
    nxrt_swkbd__symbol(names[9])(&c);
    int32_t w, h;
    memcpy(&w, mem + 0x600, 4), memcpy(&h, mem + 0x608, 4);
    CHECK(w == 1280 && h == 720);
    memset(mem + 0x600, 0xee, 32);
    REG(&c, 2) = ADDR(0x610);
    nxrt_swkbd__symbol(names[10])(&c);
    uint64_t size = 0, align = 0;
    memcpy(&size, mem + 0x600, PTRSZ), memcpy(&align, mem + 0x610, PTRSZ);
    CHECK(size == 1280u * 720u * 4u && align == 0x1000);
    CHECK(mem[0x600 + PTRSZ] == 0xee);   // (nothing written past a size_t)
    if (fails) { fprintf(stderr, "t_swkbd_rows%s: %d failure(s)\n", PTRSZ == 4 ? "32" : "", fails); return 1; }
    printf("t_swkbd_rows%s: ok\n", PTRSZ == 4 ? "32" : "");
    return 0;
}
