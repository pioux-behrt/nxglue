// t_port_units' rows (compiled once per fake unit, -DNXGLUE_UNIT=ua / ub, as the port skeleton compiles a unit's files):
// HLE_FUNC and RT_ON_RESET rows land in the unit's own sections (compat/hle.h), read back here by the unit's bounds.
// SPDX-License-Identifier: MIT
#include "hle.h"

#define UR_CAT2(a, b) a##b
#define UR_CAT(a, b) UR_CAT2(a, b)
#define UR_STR2(a) #a
#define UR_STR(a) UR_STR2(a)
extern const HleImplEntry UR_CAT(__start_hle_impls_, NXGLUE_UNIT)[] __attribute__((weak));
extern const HleImplEntry UR_CAT(__stop_hle_impls_, NXGLUE_UNIT)[] __attribute__((weak));
extern const ResetFn UR_CAT(__start_resets_, NXGLUE_UNIT)[] __attribute__((weak));
extern const ResetFn UR_CAT(__stop_resets_, NXGLUE_UNIT)[] __attribute__((weak));

HLE_FUNC("row_of_" UR_STR(NXGLUE_UNIT), ur_row) { (void)c; }
#if UNIT_ROWS_TWO
HLE_FUNC("row_of_" UR_STR(NXGLUE_UNIT), ur_row2) { (void)c; }
#else
RT_ON_RESET(ur_reset) {}
#endif

uint32_t UR_CAT(unit_rows_, NXGLUE_UNIT)(const char **name, int *reset_count);
uint32_t UR_CAT(unit_rows_, NXGLUE_UNIT)(const char **name, int *reset_count) {
    const HleImplEntry *a = UR_CAT(__start_hle_impls_, NXGLUE_UNIT), *b = UR_CAT(__stop_hle_impls_, NXGLUE_UNIT);
    const ResetFn *r = UR_CAT(__start_resets_, NXGLUE_UNIT), *s = UR_CAT(__stop_resets_, NXGLUE_UNIT);
    __asm__("" : "+r"(a), "+r"(b), "+r"(r), "+r"(s));
    *name = a && b > a ? a->name : NULL;
    *reset_count = r && s > r ? (int)(s - r) : 0;
    return a && b > a ? (uint32_t)(b - a) : 0;
}
