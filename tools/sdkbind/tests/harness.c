// tools/sdkbind/tests/harness.c: the generated thunks against sys-host's real rows: the slots are filled as core/rt
// would (name hash -> row), then the thunk of nn::util::ConvertCharacterUtf8ToUtf32 runs on a Cpu. With
// -DKEEP the thunks come from sdkbind --keep and SDKBIND_SKIP routes to the __lifted twin. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "cpu.h"
#include "nxglue_rt.h"
#include "syshost_sdk.h"
#include "sdkbind.h"

extern NxrtSdkPlan nxglue_sdk_plan;
void hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(Cpu *c);
void hle__ZN2nn4util11ReferSymbolEPKv(Cpu *c);
void hle__ZN2nn4util15RelocationTable8RelocateEv(Cpu *c);
static void *g2h(void *ctx, uint64_t a, uint64_t n, int w);
static NxSdkEnv env = {sizeof env, NULL, g2h, NULL, NULL};
#ifdef KEEP
// The "lifted" twin: 0 = wrong result (77); 1 = the row itself on real memory (agrees); 2 = agrees, but also writes
// the byte after *out (a write the row does not make: the mode-F margin check must see it)
static int lifted_calls, twin_mode;
static NxSdkFn utf32_row;
void hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc__lifted(Cpu *c) {
    lifted_calls++;
    if (!twin_mode) { c->x[0] = 77; return; }
    uint64_t out = c->x[0];
    c->x[0] = (uint32_t)((int32_t (*)(const NxSdkEnv *, uint64_t, uint64_t))utf32_row)(&env, c->x[0], c->x[1]);
    if (twin_mode == 2) ((uint8_t *)(uintptr_t)out)[4] ^= 0xFF;
}
void hle__ZN2nn4util11ReferSymbolEPKv__lifted(Cpu *c) { (void)c; lifted_calls++; }
// RelocationTable::Relocate's twin = the row itself on real memory: every synthetic input must agree and be
// comparable (overlapping struct ranges are the case the shadow must merge, not drop)
static NxSdkFn reloc_row;
void hle__ZN2nn4util15RelocationTable8RelocateEv__lifted(Cpu *c) { ((void (*)(const NxSdkEnv *, uint64_t))reloc_row)(&env, c->x[0]); }
#endif
static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx, (void)n, (void)w; return (void *)(uintptr_t)a; }

int main(void) {
    int bad = 0;
    uint32_t n;
    const NxSdkRow *rows = syshost_sdk_table(&n);
    if (nxglue_sdk_plan.abi != NXRT_SDK_PLAN_ABI || nxglue_sdk_plan.n != 3) { printf("harness: plan abi %u n %u\n", nxglue_sdk_plan.abi, nxglue_sdk_plan.n); return 1; }
    for (uint32_t i = 0; i < nxglue_sdk_plan.n; i++) {
        const NxrtSdkPlanEntry *e = &nxglue_sdk_plan.entries[i];
        for (uint32_t k = 0; k < n; k++)
            if (sb_hash(rows[k].mangled) == e->name_hash && sb_hash(rows[k].sig) == e->sig_hash && rows[k].tier == e->tier)
                nxglue_sdk_plan.slots[i].fn = (NxrtSdkFn)rows[k].fn, nxglue_sdk_plan.slots[i].env = &env;
        if (!nxglue_sdk_plan.slots[i].fn) { printf("harness: plan entry %u has no row\n", i); bad++; }
    }
    static Cpu c;
    uint32_t out = 0;
    const char *in = "\xC3\xA9";
    c.x[0] = (uint64_t)(uintptr_t)&out, c.x[1] = (uint64_t)(uintptr_t)in, c.x[2] = 0xAAAA;
    hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(&c);
    if (c.x[0] != 0 || out != 0xE9) { printf("harness: utf8 thunk x0=%llx out=%x\n", (unsigned long long)c.x[0], out); bad++; }
    c.x[1] = (uint64_t)(uintptr_t)"\x80";
    hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(&c);
    if (c.x[0] != 2) { printf("harness: invalid input gives %llx, not 2\n", (unsigned long long)c.x[0]); bad++; }
    c.x[0] = 0x1234;
    hle__ZN2nn4util11ReferSymbolEPKv(&c);
    if (c.x[0] != 0x1234) { printf("harness: a void row changed x0\n"); bad++; }
#ifdef KEEP
    for (uint32_t i = 0; i < nxglue_sdk_plan.n; i++) nxglue_sdk_plan.slots[i].skip = 1;
    hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(&c);
    if (lifted_calls != 1 || c.x[0] != 77) { printf("harness: skip did not run the lifted twin\n"); bad++; }
    // mode F (SDKDIFF): the first call also runs 50 synthetic inputs; the game keeps the twin's result and memory
    // (the first compared call of any row fuzzes every row: 50 inputs each, Relocate 3000)
    for (uint32_t i = 0; i < n; i++) if (!strcmp(rows[i].mangled, "_ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc")) utf32_row = rows[i].fn;
    for (uint32_t i = 0; i < n; i++) if (!strcmp(rows[i].mangled, "_ZN2nn4util15RelocationTable8RelocateEv")) reloc_row = rows[i].fn;
    for (uint32_t i = 0; i < nxglue_sdk_plan.n; i++)
        nxglue_sdk_plan.slots[i].skip = (int32_t)(NXRT_SDK_DIFF | (nxglue_sdk_plan.entries[i].name_hash == sb_hash("_ZN2nn4util15RelocationTable8RelocateEv") ? 3000u : 50u) << 16 | 1u);
    static uint8_t ob[16];
    twin_mode = 1;
    c.x[0] = (uint64_t)(uintptr_t)ob, c.x[1] = (uint64_t)(uintptr_t)"\xE3\x81\x82";
    hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(&c);
    uint32_t v; memcpy(&v, ob, 4);
    if (c.x[0] != 0 || v != 0x3042) { printf("harness: mode F (agreeing twin) x0=%llx out=%x\n", (unsigned long long)c.x[0], v); bad++; }
    twin_mode = 0;
    memset(ob, 0, sizeof ob);
    c.x[0] = (uint64_t)(uintptr_t)ob, c.x[1] = (uint64_t)(uintptr_t)"A";
    hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(&c);
    if (c.x[0] != 77 || ob[0] != 0) { printf("harness: mode F did not keep the twin's result and memory (x0=%llx ob0=%x)\n", (unsigned long long)c.x[0], ob[0]); bad++; }
    twin_mode = 2;
    c.x[0] = (uint64_t)(uintptr_t)ob, c.x[1] = (uint64_t)(uintptr_t)"A";
    hle__ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc(&c);
    static uint8_t tb[0x40];   // (a table with no sections at the file start: the call only sets the header flag)
    c.x[0] = (uint64_t)(uintptr_t)tb;
    hle__ZN2nn4util15RelocationTable8RelocateEv(&c);
    if (!(tb[0x14] & 1)) { printf("harness: Relocate (mode F) did not set the relocated flag\n"); bad++; }
#endif
    printf("harness: %s\n", bad ? "FAIL" : "ok");
    return bad != 0;
}
