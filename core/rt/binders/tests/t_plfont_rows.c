// nxglue_rt_plfont.h (the port entry's nn::pl::GetSharedFont row, shape sdk-rows-3 j) against the compat headers with a
// fake syshost_pl_font (make binders-plfont): a guest buffer gets the six fonts in type order as SharedFontData
// {u32 type, u32 pad, u64 address, u64 size}, *count = 6, the row returns true; `max` bounds what is written; a type
// sys-host does not have is skipped. SPDX-License-Identifier: MIT
#include "hle.h"
static struct SyshostInstance *t_inst = (struct SyshostInstance *)0x5150;
#define NXRT_PLFONT_INST t_inst
#include "nxglue_rt_plfont.h"

static int t_missing = -1;   // a type the fake does not have (-1: none)
static int t_bad_inst;
int syshost_pl_font(SyshostInstance *inst, uint32_t type, uint64_t *guest_addr, uint64_t *size) {
    if (inst != t_inst) t_bad_inst++;
    if (type > 5 || (int)type == t_missing) return -1;
    *guest_addr = 0x7200000000ull + 0x100000ull * type, *size = 0x1000 + type;
    return SYSHOST_OK;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t t_out[8 * 0x18];
static int32_t t_count;
static int t_call(int32_t max) {
    memset(t_out, 0xEE, sizeof t_out);
    t_count = -1;
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)&t_count, c.x[1] = (uint64_t)(uintptr_t)t_out, c.x[2] = (uint64_t)(uint32_t)max;
    c.x[3] = 1;   // (LanguageCode: does not reorder)
    nxrt_plfont__get_shared_font(&c);
    return (int)c.x[0];
}
static void t_entry(int i, uint32_t type) {
    const uint8_t *d = t_out + 0x18 * i;
    uint32_t ty, pad;
    uint64_t a, s;
    memcpy(&ty, d, 4), memcpy(&pad, d + 4, 4), memcpy(&a, d + 8, 8), memcpy(&s, d + 16, 8);
    CHECK(ty == type && pad == 0 && a == 0x7200000000ull + 0x100000ull * type && s == 0x1000 + type);
}

int main(void) {
    HostFn f = NULL;
#define T_ROW(name, fn) if (!strcmp(name, "_ZN2nn2pl13GetSharedFontEPiPNS0_14SharedFontDataEiNS_8settings12LanguageCodeE")) f = fn;
    NXRT_PLFONT_ROWS(T_ROW)
#undef T_ROW
    CHECK(f == nxrt_plfont__get_shared_font);           // the row's name is the 4-argument GetSharedFont
    CHECK(t_call(6) == 1 && t_count == 6);              // six entries in type order, true
    for (int i = 0; i < 6; i++) t_entry(i, (uint32_t)i);
    CHECK(t_out[6 * 0x18] == 0xEE);                     // nothing past them
    CHECK(t_call(8) == 1 && t_count == 6);              // a bigger buffer: still the six
    CHECK(t_call(2) == 1 && t_count == 2);              // max bounds the entries written
    t_entry(0, 0), t_entry(1, 1);
    CHECK(t_out[2 * 0x18] == 0xEE);
    t_missing = 3;                                      // a type sys-host does not have: skipped, the order kept
    CHECK(t_call(6) == 1 && t_count == 5);
    t_entry(0, 0), t_entry(1, 1), t_entry(2, 2), t_entry(3, 4), t_entry(4, 5);
    t_missing = -1;
    CHECK(t_call(0) == 1 && t_count == 0);
    CHECK(t_bad_inst == 0);                             // the instance expression reaches sys-host
    if (fails) { fprintf(stderr, "t_plfont_rows: %d failure(s)\n", fails); return 1; }
    printf("t_plfont_rows: ok (6 entries in type order, max, a missing type)\n");
    return 0;
}
