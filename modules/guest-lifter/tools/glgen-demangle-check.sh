#!/bin/bash
# tools/glgen-demangle-check.sh [FILE...]: glgen's in-process demangler (glgen --cxxfilt, glgen/names.cpp) against GNU
# c++filt on a built-in list plus each FILE (a name list, or a .tsv whose 3rd column holds names; local only).
# Kept from tools/gen-cpp-cmp.sh demangle when the gen.py comparison scripts were deleted (11-25). No Python.
# GLGEN_CPP: the glgen binary (default build/glgen-cpp). SPDX-License-Identifier: MIT
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
CPP=${GLGEN_CPP:-$HERE/build/glgen-cpp}
fail=0
command -v c++filt > /dev/null || { echo "glgen-demangle-check: no c++filt (GNU binutils) here"; exit 2; }
W=$(mktemp -d); f=$W/builtin.txt
printf '%s\n' _Z1fSs _ZNSsC1Ev _ZNSsD2Ev _Z1fSi _Z1fSo _Z1fSd _Z1fSaIcE _Z1fSbIwE f i main _ZTV1A _ZTI1A _ZTS1A \
    '.$_Z3foov@plt x._Z3barv $_Z3bazv ._Z3quxv' _GLOBAL__sub_I_a.cpp _GLOBAL__I_a _GLOBAL__D_b _Z3foov.cold _Z3foov.isra.0 \
    _ZN3foo3barEPKc _ZN12_GLOBAL__N_11fEv _ZZ4mainENKUlvE_clEv _ZN1AIiE1fIcEEvT_ _ZN3foo17h0123456789abcdefE \
    _ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2ERKS5_ _ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv \
    '_Z1f((' _Zbad _Z _ZN "$(printf 'a b\tc\rd')" > $f
for x in "$f" "$@"; do
    case $x in *.tsv) awk -F'\t' 'NR > 1 && $3 != "" {print $3}' "$x" > $W/in.txt ;; *) cp "$x" $W/in.txt ;; esac
    c++filt < $W/in.txt > $W/a.txt; "$CPP" --cxxfilt < $W/in.txt > $W/b.txt
    if cmp -s $W/a.txt $W/b.txt; then echo "demangle $(basename "$x"): ok ($(wc -l < $W/in.txt) lines = c++filt)"
    else echo "demangle $(basename "$x"): DIFF"; diff $W/a.txt $W/b.txt | head -6; fail=1; fi
done
rm -rf "$W"
exit $fail
