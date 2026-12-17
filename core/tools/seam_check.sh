#!/bin/sh
# make seam-check: the dependency rule of CONTRACTS 1.
#   - The library core (src/, include/) includes SDL3 and the C library only: no module header, no binder.
#   - The binders (binders/nxglue_<x>.h) are header-only: every function in them is static inline, and no .c file sits
#     beside them (binders/tests/ aside). Each names only its own module(s): gfxhost -> gfx-host, syshost -> sys-host,
#     inputhost -> input-host, menu -> input-host (through nxglue_inputhost.h) + gfx-host (+ nxglue_text.h),
#     text -> input-host (through nxglue_inputhost.h) + gfx-host (gfxhost_menu.h, gfxhost_text.h).
#     setup -> sys-host (syshost_setup.h, syshost_paths.h, syshost_movie_loop.h, syshost_movie_transcode.h) + gfx-host (gfxhost_screen.h) + the shared settings_desc.h.
#   - nxglue installs no signal or atexit handler and reads no environment variable (src/).
# SPDX-License-Identifier: MIT
fail=0
mods='gfxhost|syshost|inputhost|nethost|settings_desc|setdesc'
if grep -n -E "#include *[<\"](sdl/)?($mods|nxglue_(gfxhost|syshost|inputhost|menu|buttons|setup))" src/*.c src/*.h include/*.h; then
    echo "seam-check: a module header or a binder included by the core"; fail=1; fi
ls binders/*.c binders/*.cpp 2>/dev/null && { echo "seam-check: a source file among the binders"; fail=1; }
# (every binder may also include shared/plat nxplat_*.h: the OS primitives, header-only, in the SDK bundle; winand P2)
allowed() {   # binder -> include stems it may name
    case $1 in gfxhost) echo 'gfxhost[_.]';; syshost) echo 'syshost_';; inputhost) echo 'inputhost|sdl/inputhost_';;
               menu) echo 'nxglue_inputhost|gfxhost_menu|nxglue_text';; text) echo 'nxglue_inputhost|gfxhost_menu|gfxhost_text';; buttons) echo 'syshost\.h|inputhost\.h';;
               setup) echo 'syshost_setup\.h|syshost_paths\.h|syshost_movie_loop\.h|syshost_movie_transcode\.h|gfxhost_screen\.h|settings_desc\.h';;
               *) echo '@none@';; esac; }
for f in binders/nxglue_*.h; do
    b=$(basename "$f" .h); b=${b#nxglue_}
    ok=$(allowed "$b")
    grep -n -E '^#include *"' "$f" | grep -v -E "\"(nxglue\.h|nxplat_[a-z]+\.h|$ok)" | sed "s|^|seam-check: $f names a header outside its module(s): |" | grep . && fail=1
    # a function definition at file scope that is not static inline would be compiled into every including file
    awk -v F="$f" '/^[A-Za-z_].*\(.*\)[^;]*\{/ && !/^static inline / && !/^typedef/ { print "seam-check: " F ":" NR ": not static inline: " $0; bad=1 } END { exit bad }' "$f" || fail=1
done
if grep -n -E 'signal\(|sigaction\(|atexit\(|getenv\(|SDL_getenv' src/*.c; then
    echo "seam-check: nxglue installs no signal / atexit handler and reads no environment (CONTRACTS 0)"; fail=1; fi
[ $fail = 0 ] && echo "seam-check: ok (core: SDL3 + libc only; binders: header-only, static inline, own module(s) only; no handlers, no environment)"
exit $fail
