#!/bin/bash
# tools/sdk/sdk_headers_check.sh <bundle dir> [port tree...]: every library header a port reaches is in the SDK bundle (ports link
# the bundle only, owner 11-21). Two checks:
#   1. the bundle is closed: each #include "x.h" in a bundle header that names a library file resolves inside the bundle's include/
#      (a binder that includes a module header the install list forgot fails here, with no port needed);
#   0. the settings format ships once: exactly one settings_desc.h and one setdesc_conformance.h, in include/settings/;
#   2. each port tree given: each #include in its tracked sources (.c .h .cc .cpp .mm .inc) that the port tree does not hold itself
#      and that names a library file (any tracked file of this checkout ending in that path) must be in the bundle's include/.
# System and dependency headers (vulkan/, SDL3/, stdio.h ...) name no library file and are skipped. A library header the bundle
# lacks prints "MISSING ..." and the exit code is 1. Run by tools/sdk/test_sdk.sh; a gate may run it on SDK-mode port commits.
# SPDX-License-Identifier: MIT
set -euo pipefail
S=${1:?usage: sdk_headers_check.sh <bundle dir> [port tree...]}; shift
[ -d "$S/include" ] || { echo "sdk-headers: $S has no include/" >&2; exit 2; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/sdk-headers.XXXXXX"); trap 'rm -rf "$T"' EXIT
git -C "$ROOT" ls-files -- '*.h' '*.hpp' '*.inc' | grep -Ev '(^|/)(tests?|third_party|shim)/' > "$T/lib"
(cd "$S/include" && find . -type f | sed 's|^\./||') > "$T/bundle"
# incs <file...>: "<file>:<line>\t<include path>" for quoted and angle includes (leading ./ and ../ dropped)
incs() { grep -HnE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"][^>"]+[>"]' "$@" 2>/dev/null |
  sed -E 's/^([^:]+:[0-9]+):[^<"]*[<"]([^>"]+)[>"].*/\1\t\2/; s#\t(\.\.?/)+#\t#'; }
# has <list> <path>: the list holds a file that is <path> or ends in /<path>
has() { awk -v p="$2" 'BEGIN{n=length(p)} $0==p || (length($0)>n && substr($0,length($0)-n)=="/"p) {f=1; exit} END{exit !f}' "$1"; }
bad=0
# 0. the settings format ships once (framework CONTRACTS.md 5, shape settings-desc-one): exactly one settings_desc.h and one
#    setdesc_conformance.h in the bundle, both in include/settings/ (a second copy is how a port read a shorter SetdescItem)
for n in settings_desc.h setdesc_conformance.h; do
  c=$(grep -cE "(^|/)$n\$" "$T/bundle" || true)
  if [ "$c" != 1 ] || ! grep -qx "settings/$n" "$T/bundle"; then
    echo "MISSING-ONE bundle: $c files named $n, want exactly include/settings/$n: $(grep -E "(^|/)$n\$" "$T/bundle" | tr '\n' ' ')"; bad=1; fi
done
# 1. the bundle's own headers
(cd "$S/include" && find . -type f \( -name '*.h' -o -name '*.hpp' -o -name '*.inc' \) | sed 's|^\./||' | sort) > "$T/bh"
if [ -s "$T/bh" ]; then (cd "$S/include" && incs $(cat "$T/bh")) > "$T/bi" || true
  while IFS=$'\t' read -r loc inc; do
    has "$T/bundle" "$inc" && continue; has "$T/lib" "$inc" || continue
    echo "MISSING bundle include/$loc: #include $inc is a library header ($(grep -m1 -E "(^|/)$inc\$" "$T/lib")) the bundle lacks"; bad=1
  done < "$T/bi"; fi
# 2. the ports
for P in "$@"; do Pt=$(git -C "$P" rev-parse --show-toplevel 2>/dev/null) || { echo "sdk-headers: $P is not a git checkout" >&2; exit 2; }
  git -C "$Pt" ls-files > "$T/port"
  git -C "$Pt" ls-files -- '*.c' '*.h' '*.cc' '*.cpp' '*.mm' '*.inc' | grep -Ev '(^|/)(generated[^/]*|third_party)/' > "$T/ps" || true
  [ -s "$T/ps" ] || continue
  (cd "$Pt" && incs $(cat "$T/ps")) > "$T/pi" || true
  while IFS=$'\t' read -r loc inc; do
    has "$T/port" "$inc" && continue; has "$T/bundle" "$inc" && continue; has "$T/lib" "$inc" || continue
    echo "MISSING $(basename "$Pt") $loc: #include $inc is a library header ($(grep -m1 -E "(^|/)$inc\$" "$T/lib")) the bundle lacks"; bad=1
  done < "$T/pi"
done
[ $bad = 0 ] && echo "sdk-headers: ok ($(wc -l < "$T/bh") bundle headers${*:+, ports: $*})"
exit $bad
