#!/bin/sh
# tools/one_setdesc_check.sh (make check row settings-one; shape settings-desc-one): the settings format has ONE copy.
# Exactly one tracked file is named settings_desc.h and exactly one setdesc_conformance.h (both in shared/settings,
# framework CONTRACTS.md 5). A second copy anywhere (a module include/, a port, an alias or forwarding header) fails.
# No build; runs in milliseconds. SPDX-License-Identifier: MIT
set -u
cd "$(dirname "$0")/.."
rc=0
for n in settings_desc.h setdesc_conformance.h; do
    c=$(git ls-files | grep -cE "(^|/)$(echo "$n" | sed 's/\./\\./g')\$")
    if [ "$c" = 1 ] && [ -f "shared/settings/$n" ]; then echo "settings-one: $n: 1 file (shared/settings/$n)"
    else echo "settings-one: FAIL $n: $c tracked files, want exactly 1 at shared/settings/$n:"; git ls-files | grep -E "(^|/)$n\$" | sed 's/^/  /'; rc=1; fi
done
exit $rc
