#!/bin/sh
# tools/glgen-shipped.sh [glgen dir]: the glgen files a bundle or a vendored copy ships (paths relative to the glgen dir;
# they land in <guest-lifter dir>/glgen/). Default dir: modules/guest-lifter/glgen of this checkout. SPDX-License-Identifier: MIT
d=${1:-$(cd "$(dirname "$0")/../glgen" && pwd)}
# + the vendored capstone 5.0.9 (third_party/capstone, glgen a32: a32/vfp32.cpp) and LLVM's demangler with glgen's GNU-text
# patches (third_party/llvm-demangle, glgen/demangle.cpp)
cd "$d" && { ls *.cpp *.hpp */*.cpp */*.hpp NOTICE 2>/dev/null; find third_party/capstone third_party/llvm-demangle -type f | LC_ALL=C sort; }
