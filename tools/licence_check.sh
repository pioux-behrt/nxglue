#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/licence_check.sh: the licence rules of CONTRACTS.md section 6.
#   - LICENSE is MIT with the "nxglue contributors" line and keeps every upstream holder line of the module LICENSE files
#   - every module, core and the guest-lifter carry their own LICENSE (a part taken alone keeps its licence)
#   - every directory under a module's third_party/ is named in that module's THIRD_PARTY.md
#   - LICENSES/ holds the texts that travel with binaries (the fonts' OFL texts, ProggyClean)
#   - guest-lifter keeps PROVENANCE.md and MANIFEST.sha256
# Prints the SPDX-License-Identifier count per part (information).
set -eu
cd "$(dirname "$0")/.."
bad=0
grep -q '^MIT License' LICENSE && grep -q 'Copyright (c) .* nxglue contributors' LICENSE || { echo "licence: LICENSE is not MIT nxglue contributors"; bad=1; }
for f in modules/*/LICENSE core/LICENSE; do
    [ -f "$f" ] || { echo "licence: missing $f"; bad=1; continue; }
    grep '^Copyright (c)' "$f" | while IFS= read -r l; do
        h=$(printf '%s' "$l" | sed 's/^Copyright (c) [0-9-]* //; s/ (.*//')
        grep -qF "$h" LICENSE || echo "licence: holder '$h' of $f is not in LICENSE"
    done
done > /tmp/nxglue-lic.$$ 2>&1 || true
if [ -s /tmp/nxglue-lic.$$ ]; then cat /tmp/nxglue-lic.$$; bad=1; fi; rm -f /tmp/nxglue-lic.$$
for d in modules/*/third_party/*/; do
    [ -d "$d" ] || continue
    m=${d%%/third_party/*}; n=$(basename "$d")
    grep -q "third_party/$n\|\`$n/\`\|$n" "$m/THIRD_PARTY.md" || { echo "licence: $d is not named in $m/THIRD_PARTY.md"; bad=1; }
done
for f in LICENSES/MPLUS1p-OFL.txt LICENSES/Tiny5-OFL.txt LICENSES/Inconsolata-OFL.txt LICENSES/Barlow-OFL.txt LICENSES/m5x7-CC0.txt LICENSES/PixelOperator-CC0.txt LICENSES/ProggyClean.txt modules/guest-lifter/PROVENANCE.md modules/guest-lifter/MANIFEST.sha256 THIRD_PARTY.md; do
    [ -f "$f" ] || { echo "licence: missing $f"; bad=1; }; done
spdx=""
for p in core modules/gfx-host modules/sys-host modules/audio-host modules/input-host modules/guest-lifter; do
    spdx="$spdx $(basename $p)=$(git grep -l 'SPDX-License-Identifier' -- "$p" | wc -l)/$(git ls-files -- "$p" | grep -cE '\.(c|h|py|sh|cpp|inc|mk)$|Makefile$')"
done
[ $bad = 0 ] && echo "licence: ok (SPDX files/source files:$spdx)"
exit $bad
