#!/bin/sh
# tests/oracle/broken_gen.sh: a deliberately broken generator (self-test of the behaviour oracle, tools/oracle).
# SPDX-License-Identifier: MIT
#
#   broken_gen.sh <glgen arguments>            (GL_GUEST_ARCH=a32: glgen a32's arguments)
#
# Runs this tree's glgen (build/glgen-cpp, made first; `glgen a32` for GL_GUEST_ARCH=a32) with the breaks named in
# GL_BROKEN (comma separated; default ge-gt,jt-drop):
#   ge-gt    every GE condition emitted as GT (COND_GE( / LCOND_GE( -> *_GT( in the written .c files): a behaviour
#            break the difftests and a whole-module run must catch
#   jt-drop  (a64) no jump table is found (--jt-window 0: every BR falls back to the `all` form or rt_dispatch): the code
#            still works, only slower, so only the decisions compare can catch it
#   none     no break (a pass-through, to check the wrapper itself)
# Every generator option passes through, --decisions included (the dump then shows the broken analysis).
# Never a default of anything; it exists so `tools/oracle selftest` and tests/test_oracle.sh can show that each layer
# fails on a broken generator. A shell driver: no Python generator code runs.
D=$(cd "$(dirname "$0")/../.." && pwd) || exit 2
make -s -C "$D" build/glgen-cpp >&2 || { echo "broken_gen: build/glgen-cpp does not build" >&2; exit 2; }
B=${GL_BROKEN-ge-gt,jt-drop}
A=; X=
[ "$GL_GUEST_ARCH" = a32 ] && A=a32
case ",$B," in *,jt-drop,*) [ -z "$A" ] && X="--jt-window 0";; esac
"$D/build/glgen-cpp" $A "$@" $X || exit $?
case ",$B," in *,ge-gt,*)
  out=$4  # (name nso base outdir come first)
  n=0
  for f in "$out"/*.c; do
    [ -f "$f" ] || continue
    if grep -q 'COND_GE(' "$f"; then sed -i -E 's/\b(L?)COND_GE\(/\1COND_GT(/g' "$f"; n=$((n + 1)); fi
  done
  echo "broken_gen: ge-gt in $n file(s)" >&2;;
esac
exit 0
