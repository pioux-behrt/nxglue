#!/bin/sh
# tools/glgen-demangle-census.sh <glgen> [census dir]: the demangler census (G0 row of proposal
# guest-lifter/20261215-glgen-demangler): <glgen> --cxxfilt over every name of the box-local list <dir>/names.txt must
# print <dir>/gnu.txt byte for byte (the GNU text, made once by a libstdc++ build of glgen before the demangler change).
# The lists are game-derived (the ports' *_guest_syms.tsv names): they stay on the build box, never in a repository.
# Census dir: GLGEN_CENSUS_DIR, default ~/glgen-census. Exit 0 = PASS (0 differ), 1 = FAIL (diff rows in
# <dir>/last-diff.tsv: mangled, GNU, ours), 2 = no lists (infra: never a PASS). SPDX-License-Identifier: MIT
set -u
g=${1:?usage: glgen-demangle-census.sh <glgen> [census dir]}
d=${2:-${GLGEN_CENSUS_DIR:-$HOME/glgen-census}}
[ -s "$d/names.txt" ] && [ -s "$d/gnu.txt" ] || { echo "census: NOLIST (no $d/names.txt + gnu.txt)"; exit 2; }
o=$(mktemp "$d/out.XXXXXX") || exit 2
trap 'rm -f "$o"' EXIT
"$g" --cxxfilt < "$d/names.txt" > "$o" || { echo "census: FAIL ($g --cxxfilt rc $?)"; exit 1; }
n=$(wc -l < "$d/names.txt")
if cmp -s "$o" "$d/gnu.txt"; then echo "census: PASS $n names, 0 differ ($(sha256sum < "$d/names.txt" | cut -c1-12))"; exit 0; fi
paste "$d/names.txt" "$d/gnu.txt" "$o" | awk -F'\t' '$2 != $3' > "$d/last-diff.tsv"
echo "census: FAIL $n names, $(wc -l < "$d/last-diff.tsv") differ ($d/last-diff.tsv)"
exit 1
