#!/bin/sh
# tests/test_demangle.sh <glgen>: glgen's demangler (glgen --cxxfilt: glgen/names.cpp + glgen/demangle.cpp) prints the
# GNU c++filt text for hand-written names (tests/fixtures/demangle.txt; expected text demangle.gnu, made with the GNU
# demangler of libstdc++ 13). Covers every "glgen: GNU" patch of glgen/third_party/llvm-demangle. No c++filt needed.
# SPDX-License-Identifier: MIT
set -u
g=${1:?usage: test_demangle.sh <glgen>}
here=$(cd "$(dirname "$0")" && pwd)
out=$("$g" --cxxfilt < "$here/fixtures/demangle.txt" | cmp - "$here/fixtures/demangle.gnu" 2>&1) && {
    echo "test_demangle: $(wc -l < "$here/fixtures/demangle.txt") names = GNU text ok"; exit 0; }
echo "test_demangle: FAIL ($out)"
"$g" --cxxfilt < "$here/fixtures/demangle.txt" | diff "$here/fixtures/demangle.gnu" - | head -20
exit 1
