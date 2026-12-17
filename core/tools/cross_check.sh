#!/bin/sh
# make cross-check: compile-only checks.
#   core      src/*.c for aarch64 Linux (aarch64-linux-gnu-gcc, where installed) and Windows (NXGLUE_WINCC: the tree's zig,
#             zig cc -target x86_64-windows-gnu from shared/toolchain.mk, given by make cross-check);
#             macOS is not checked (no SDK on the build boxes; the sources use SDL3 and C11 only, sync() aside)
#   binders   every binder against the modules' own headers (GFXHOST_INC, INPUTHOST_INC, SYSHOST_INC; in the monorepo
#             the defaults are ../modules/<m>/include), as C11 with the host compiler, aarch64 and Windows, and as C++17
#             with the host c++: each binder alone, then all of them in one file. A module whose header is missing is
#             reported as skipped, with the reason.
# Nothing here runs on those systems. SPDX-License-Identifier: MIT
set -u
sdl="-I${SDL3_PREFIX:-$HOME/nxglue-deps/x86_64}/include"
inc="-Iinclude $sdl"
fail=0; did=""; skipped=""
a64=$(command -v aarch64-linux-gnu-gcc || true)
win=${NXGLUE_WINCC:-}   # "<zig-cc> <zig> cc -target x86_64-windows-gnu ..." (the zig binary is its second word)
[ -n "$win" ] && [ -x "$(echo "$win" | cut -d" " -f2)" ] || win=""
for f in src/*.c; do
    [ -n "$a64" ] && { $a64 -std=c11 -Wall -Wextra -Wpedantic -Werror -D_DEFAULT_SOURCE $inc -fsyntax-only "$f" || { echo "cross-check: $f failed for aarch64"; fail=1; }; }
    [ -n "$win" ] && { $win -std=c11 -Wall -Wextra -Wpedantic -Werror $inc -fsyntax-only "$f" || { echo "cross-check: $f failed for x86_64-windows-gnu"; fail=1; }; }
done
[ -n "$a64" ] && did="$did core-aarch64" || echo "cross-check: aarch64-linux-gnu-gcc not found: core aarch64 skipped"
[ -n "$win" ] && did="$did core-windows" || echo "cross-check: no zig for Windows (NXGLUE_WINCC unset or its zig missing): core Windows skipped"

NV=${GFXHOST_INC:-../modules/gfx-host/include}; IH=${INPUTHOST_INC:-../modules/input-host/include}; HH=${SYSHOST_INC:-../modules/sys-host/include}
binc="-Iinclude -Ibinders -I../shared/plat $sdl -I$NV -I$IH -I$HH"
src_gfxhost='#include "nxglue_gfxhost.h"
GfxhostWindow f(void); GfxhostWindow f(void) { NxglueHooks h; memset(&h, 0, sizeof h); nxglue_gfxhost_bind(&h); return nxglue_gfxhost_window(0); }'
src_inputhost='#include "nxglue_inputhost.h"
void f(NxglueHooks *h); void f(NxglueHooks *h) { nxglue_inputhost_bind(h); nxglue_inputhost_set(0); (void)nxglue_inputhost_sdl(); }'
src_menu='#include "nxglue_menu.h"
bool f(NxglueHooks *h); bool f(NxglueHooks *h) { nxglue_inputhost_bind(h); nxglue_menu_set(0); nxglue_menu_feed(0); return nxglue_menu_bind(h, 0) && nxglue_menu_open(); }'
src_syshost='#include "nxglue_syshost.h"
void f(NxglueHooks *h); void f(NxglueHooks *h) { nxglue_syshost_bind(h); }'
src_buttons='#include "nxglue_buttons.h"
int f(void); int f(void) { SyshostButtonFacts b; return nxglue_buttons_facts(0, 0, &b) + nxglue_buttons_push(0, 0, 0); }'
have() {   # binder -> its module headers exist
    case $1 in gfxhost) [ -f "$NV/gfxhost.h" ] && [ -f "$NV/gfxhost_entry.h" ];; inputhost) [ -f "$IH/sdl/inputhost_sdl.h" ];;
               menu) [ -f "$IH/sdl/inputhost_sdl.h" ] && [ -f "$NV/gfxhost_menu.h" ];; syshost) [ -f "$HH/syshost_plat.h" ];;
               buttons) [ -f "$HH/syshost.h" ] && [ -f "$IH/inputhost.h" ] && grep -q syshost_pl_buttons "$HH/syshost.h";; esac; }
all=""
for b in gfxhost inputhost menu syshost buttons; do
    if ! have $b; then skipped="$skipped $b"; echo "cross-check: binder $b skipped: its module header is not in this tree"; continue; fi
    eval "src=\$src_$b"
    all="$all
$(printf '%s\n' "$src" | sed "s/\bf(/f_$b(/g")"
    printf '%s\n' "$src" | ${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror $binc -fsyntax-only -x c - || { echo "cross-check: binder $b failed (C11, host)"; fail=1; }
    [ -n "$a64" ] && { printf '%s\n' "$src" | $a64 -std=c11 -Wall -Wextra -Werror $binc -fsyntax-only -x c - || { echo "cross-check: binder $b failed (aarch64)"; fail=1; }; }
    [ -n "$win" ] && { printf '%s\n' "$src" | $win -std=c11 -Wall -Wextra -Werror $binc -fsyntax-only -x c - || { echo "cross-check: binder $b failed (x86_64-windows-gnu)"; fail=1; }; }
    printf '%s\n' "$src" | ${CXX:-c++} -std=c++17 -Wall -Wextra -Werror $binc -fsyntax-only -x c++ - || { echo "cross-check: binder $b failed (C++17)"; fail=1; }
    did="$did binder-$b"
done
if [ -n "$all" ]; then   # (every binder in one file: no clash between their names or states)
    printf '%s\n' "$all" | ${CC:-cc} -std=c11 -Wall -Wextra -Werror $binc -fsyntax-only -x c - || { echo "cross-check: the binders together failed"; fail=1; }
    did="$did binders-together"
fi
echo "cross-check: macOS not checked (no SDK here)"
[ -n "$skipped" ] && echo "cross-check: skipped binders:$skipped"
[ $fail = 0 ] && echo "cross-check: ok ($did )"
exit $fail
