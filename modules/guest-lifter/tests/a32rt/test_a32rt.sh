#!/bin/sh
# tests/a32rt/test_a32rt.sh: build rt/a32 (svc32, divide32, sjlj32) against the stub port in tests/a32rt/port, with the
# implementing file's flags (r21: guest-kind neutral, no GUESTLIFTER_A32), and run tests/a32rt/test_a32rt.c; the whole
# implementation (dispatch + fnprof + the A32 layer) against a real port's headers is `make contract-check PORT=<port>`.
# SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/../.." && pwd)
CC=${CC:-clang}
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
# the three parts under test, through their implementation headers (the umbrella would also pull dispatch, which needs a real port)
printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "svc32_impl.h"\n#include "divide32_impl.h"\n#include "sjlj32_impl.h"\n' > "$t/rt.c"
I="-I$here/tests/a32rt/port -I$here/include/guestlifter -I$here/include/guestlifter/a32 -I$here/include/guestlifter/rt/a32"
$CC -O1 -w $I "$here/tests/a32rt/test_a32rt.c" "$t/rt.c" \
    -lpthread -o "$t/a" || { echo "test_a32rt: build FAIL"; exit 1; }
"$t/a"
