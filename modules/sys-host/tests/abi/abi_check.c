// tests/abi/abi_check.c: the public header compiles as C11 and C++17 with every warning as an error, and every field
// of every public struct sits where the committed layout file says (make abi-check). SPDX-License-Identifier: MIT
#include <stddef.h>
#include "syshost.h"
#include "syshost_plat.h"
#ifdef __cplusplus
#  define HH_ASSERT(c, m) static_assert(c, m)
#else
#  define HH_ASSERT(c, m) _Static_assert(c, m)
#endif
#define HH_SIZE(T, n) HH_ASSERT(sizeof(T) == (n), "sizeof " #T " changed: NXGLUE_ABI (a real break) + make abi-layout");
#define HH_LAYOUT(T, f, off, n) \
    HH_ASSERT(offsetof(T, f) == (off) && sizeof(((T *)0)->f) == (n), #T "." #f " moved: NXGLUE_ABI (a real break) + make abi-layout");
#if defined(HH_ILP32)
#  include "layout_ilp32.h"
#else
#  include "layout_lp64.h"
#endif
// every call has a C prototype (a C++ caller links them unmangled)
typedef int (*hh_create_fn)(const SyshostConfig *, SyshostInstance **);
static const hh_create_fn hh_create_ref = syshost_create;
typedef int (*hh_plat_init_fn)(const SyshostPlatConfig *);
static const hh_plat_init_fn hh_plat_init_ref = syshost_plat_init;
int hh_abi_check_dummy(void);
int hh_abi_check_dummy(void) { return hh_create_ref(NULL, NULL) + hh_plat_init_ref(NULL); }
