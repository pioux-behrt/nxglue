#!/bin/sh
# tools/nm_check.sh <core archive> <front archive>: undefined symbols. The core archive needs libc / libm only (no
# threads, no device library); no archive needs another module of the framework. SPDX-License-Identifier: MIT
set -u
NM=${NM:-nm}
core=$1 front=$2 rc=0
other='^(hos|input|nvn|net)host_|^nxrt_|^nxglue_|^SDL_'
u=$($NM -u "$core" 2>/dev/null | awk '{print $NF}' | grep -v ':$' | sort -u)
bad=$(printf '%s\n' "$u" | grep -E "$other|^pthread_")
[ -n "$bad" ] && { echo "nm-check: $core needs: $(echo $bad)"; rc=1; }
u=$($NM -u "$front" 2>/dev/null | awk '{print $NF}' | grep -v ':$' | sort -u)
bad=$(printf '%s\n' "$u" | grep -E "$other")
[ -n "$bad" ] && { echo "nm-check: $front needs: $(echo $bad)"; rc=1; }
[ $rc = 0 ] && echo "nm-check: core needs libc / libm only; neither archive needs another module"
exit $rc
