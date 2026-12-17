// tools/sdkbind/tests/fake_tables.c: two fake libraries for the sdkbind tests (our own names, not a game's):
// an L0 family, an L1 family with a closure type, two L2 families (one on its verified build list), a blocking row. SPDX-License-Identifier: MIT
#include "sdkbind.h"

static void nop(void) {}
static const NxSdkRow rows_a[] = {
    {"zz.pure", NX_SDK_L0, 0, "_ZN2zz4pure3addEii", "ii>i", nop, 0},
    {"zz.pure", NX_SDK_L0, 0, "_ZN2zz4pure4halfEf", "f>f", nop, 0},
    {"zz.pure", NX_SDK_L0, 0, "_ZN2zz4pure6absentEv", ">i", nop, 0},
    {"zz.wait", NX_SDK_L0, 0, "_ZN2zz4wait5sleepEl", "Bl", nop, 0},
};
static const NxSdkFamily fams_a[] = { {"zz.pure", NX_SDK_L0, 0, 0}, {"zz.wait", NX_SDK_L0, 0, 0} };
static const NxSdkRow rows_b[] = {
    {"zz.file", NX_SDK_L1, 0, "_ZN2zz4file4OpenEPNS_10FileHandleEPKc", "pp>i", nop, 0},
    {"zz.file", NX_SDK_L1, 0, "_ZN2zz4file5CloseENS_10FileHandleE", "p", nop, 0},
    {"zz.lock", NX_SDK_L2, 0, "_ZN2zz4lock4LockEPNS_8LockTypeE", "p", nop, "v1"},
    {"zz.dir", NX_SDK_L1, 0, "_ZN2zz3dir4OpenEPNS_9DirHandleE", "p>i", nop, 0},
    {"zz.ev", NX_SDK_L2, 0, "_ZN2zz2ev4WaitEPNS_6EvTypeE", "Bp", nop, "v1:00aa,5db1fa"},
};
static const NxSdkFamily fams_b[] = {
    {"zz.file", NX_SDK_L1, 0, "NS_10FileHandleE"}, {"zz.lock", NX_SDK_L2, 0, "NS_8LockTypeE"}, {"zz.dir", NX_SDK_L1, 0, "NS_9DirHandleE"},
    {"zz.ev", NX_SDK_L2, 0, "NS_6EvTypeE"},
};
static const NxSdkRow *ra(uint32_t *n) { *n = 4; return rows_a; }
static const NxSdkFamily *fa(uint32_t *n) { *n = 2; return fams_a; }
static const NxSdkRow *rb(uint32_t *n) { *n = 5; return rows_b; }
static const NxSdkFamily *fb(uint32_t *n) { *n = 4; return fams_b; }
const SdkbindLib sdkbind_libs[] = { {"lib-a", ra, fa}, {"lib-b", rb, fb} };
const uint32_t sdkbind_nlibs = 2;
