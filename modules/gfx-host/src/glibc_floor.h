// gfx-host internal: the release floor (README, "Release floor"), included ahead of every library source file
// (-include in the Makefile). glibc 2.38 and later headers redirect strtol / strtoll / strtoul / strtoull and the
// scanf family to __isoc23_* names (C23 0b / 0B prefixes) whenever _GNU_SOURCE or C23 is on; those names are not in
// glibc 2.35. The library never parses binary prefixes, so it keeps the old names on every glibc. _GNU_SOURCE is
// set here because features.h is read once: a file that defines it again after this header gets the same features.
// SPDX-License-Identifier: MIT
#pragma once
#ifdef __linux__
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#  endif
#  include <features.h>
#  ifdef __GLIBC_USE_C2X_STRTOL
#    undef __GLIBC_USE_C2X_STRTOL
#    define __GLIBC_USE_C2X_STRTOL 0
#  endif
#  ifdef __GLIBC_USE_C23_STRTOL
#    undef __GLIBC_USE_C23_STRTOL
#    define __GLIBC_USE_C23_STRTOL 0
#  endif
#endif
