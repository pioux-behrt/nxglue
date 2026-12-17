#!/usr/bin/env bash
# wine-unit.sh <wine> <prefix dir> <test.exe>...: the G0 row wine-unit (windows-android plan W3, 5.4). Runs each
# Windows test executable under Wine in its own scratch prefix, headless, and fails if any fails. Wine is a black-box
# runner here: a PASS says the Windows build behaves under Wine, never that it runs on Windows (that is G1-win).
# Last line: "wine-unit: PASS n=<N>" or "wine-unit: FAIL <names>". Exit 0 / 1; 2 = no runner (infra).
# SPDX-License-Identifier: MIT
set -u
wine=${1:?wine binary}; pfx=${2:?prefix dir}; shift 2
if [ ! -x "$wine" ]; then
    echo "wine-unit: FAIL no wine at $wine (the pinned build lives in ~/nxglue-deps/wine; name it in BUILDSLOT_SYNC)"
    exit 2
fi
bin=$(dirname "$wine")
export WINEPREFIX=$pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" TH_TIMEOUT=${TH_TIMEOUT:-120}
unset DISPLAY WAYLAND_DISPLAY TMPDIR   # (headless; th.h takes the prefix's own temp folder)
mkdir -p "$pfx"
"$bin/wineboot" -i >"$pfx.boot.log" 2>&1 || { echo "wine-unit: FAIL wineboot (log $pfx.boot.log)"; exit 2; }
rc=0 failed= n=0
for t in "$@"; do
    n=$((n + 1))
    echo "== wine $t"
    if ! timeout 900 "$wine" "$t"; then rc=1; failed="$failed $(basename "$t")"; fi
done
"$bin/wineserver" -k 2>/dev/null
"$bin/wineserver" -w 2>/dev/null
if [ $rc = 0 ]; then echo "wine-unit: PASS n=$n"; else echo "wine-unit: FAIL$failed"; fi
exit $rc
