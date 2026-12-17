#!/bin/sh
# tools/ports-tools-selftest.sh: G0 test of vendor-vs-main.sh and port-stamp.sh (no build, no network). SPDX-License-Identifier: MIT
set -u; D=$(cd "$(dirname "$0")" && pwd); M=$D/..; T=${TMPDIR:-/tmp}/pts.$$; fail=0; ok() { echo "ok   $1"; }; bad() { echo "FAIL $1"; fail=1; }
mkdir -p "$T/p/runtime/config" "$T/p/third_party/imgui" "$T/p/tools"
cp "$M/core/port/config/config.c" "$M/core/port/config/config.h" "$T/p/runtime/config/"
cp "$M/modules/gfx-host/third_party/imgui/imgui.h" "$T/p/third_party/imgui/"
sh "$D/vendor-vs-main.sh" "$T/p" "$M" > "$T/o" 2>&1 && ok "identical copies pass" || bad "identical copies pass"
echo "/* local edit */" >> "$T/p/runtime/config/config.c"
sh "$D/vendor-vs-main.sh" "$T/p" "$M" > "$T/o" 2>&1; [ $? = 1 ] && grep -q '^DIFF MUST runtime/config/config.c' "$T/o" && ok "edited config.c fails" || bad "edited config.c fails"
printf 'x\0gfx-host 0.2.3-dev.7+gdeadbeef1234.dirty\0' > "$T/bin"
[ "$(NXGLUE_REPO=$M sh "$D/port-stamp.sh" "$T/bin" | cut -f2,3,5)" = "$(printf '0.2.3-dev.7+gdeadbeef1234.dirty\tdeadbeef1234\tdirty')" ] && ok "stamp read" || bad "stamp read"
NXGLUE_REPO=$M sh "$D/port-stamp.sh" "$T/p/runtime/config/config.h" | grep -q 'no stamp' && ok "no stamp reported" || bad "no stamp reported"
rm -rf "$T"; [ $fail = 0 ] && echo "ports-tools-selftest: all ok"; exit $fail
