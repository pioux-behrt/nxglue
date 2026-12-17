#!/bin/sh
# make symbol-audit: libnxglue.a references no module symbol (CONTRACTS 1: the core is link-independent).
#   1. nm -u over the archive, less what its own members define: no undefined symbol of a module (gfxhost_, syshost_,
#      inputhost_, nethost_, setdesc_) or of the runtime core (nxglue_rt_); every other one is printed.
#   2. The whole archive linked into a shared object with -Wl,--no-undefined against SDL3, libc and libpthread only:
#      nothing else is needed.
# Usage: symbol_audit.sh <libnxglue.a>   (SDL3_PREFIX for the link). SPDX-License-Identifier: MIT
set -u
lib=${1:-build/libnxglue.a}
[ -f "$lib" ] || { echo "symbol-audit: $lib missing"; exit 1; }
t=${TMPDIR:-/tmp}/nxglue-audit.$$
nm --defined-only "$lib" | awk 'NF==3 {print $3}' | sort -u > "$t.def"
nm -u "$lib" | awk 'NF==2 && $1=="U" {print $2}' | sort -u | comm -23 - "$t.def" > "$t.u"
fail=0
bad=$(grep -E '^_?(gfxhost_|syshost_|inputhost_|nethost_|setdesc_|nxglue_rt_)' "$t.u" || true)
[ -n "$bad" ] && { echo "symbol-audit: module symbols referenced:"; printf '  %s\n' $bad; fail=1; }
echo "symbol-audit: nm -u $lib: $(grep -c . "$t.u") undefined outside the archive: $(grep -c '^SDL_' "$t.u") SDL_*; others: $(grep -v '^SDL_' "$t.u" | tr '\n' ' ')"
if ${CC:-cc} -shared -o "$t.so" -Wl,--whole-archive "$lib" -Wl,--no-whole-archive -Wl,--no-undefined \
        -L"${SDL3_PREFIX:-$HOME/nxglue-deps/x86_64}/lib" -lSDL3 -lpthread; then
    echo "symbol-audit: whole-archive link with SDL3 + libc + libpthread only: ok"
else echo "symbol-audit: the archive needs more than SDL3 + libc + libpthread"; fail=1; fi
rm -f "$t.def" "$t.u" "$t.so"
[ $fail = 0 ] && echo "symbol-audit: ok (no module symbol)"
exit $fail
