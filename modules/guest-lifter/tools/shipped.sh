#!/bin/sh
# tools/shipped.sh: the files a port vendors (run in the guest-lifter root). SPDX-License-Identifier: MIT
ls LICENSE PROVENANCE.md CONTRACTS.md VERSION CHANGES.md include/guestlifter/*.h include/guestlifter/a32/*.h include/guestlifter/rt/*.h include/guestlifter/rt/nce/*.h include/guestlifter/rt/a32/*.h include/guestlifter/rt/a32/*.txt src/nce/*.S mk/*.mk \
   tools/check.sh tools/regen-diff.sh tools/coldcc.sh tools/glgen-local.sh tools/gamebuild/*.c tools/gamebuild/*.h tools/gamebuild/glgen/* \
   2>/dev/null
# glgen's sources are not under this dir (modules/guest-lifter/glgen, glgen-home owner 11-22): tools/glgen-shipped.sh lists them
# (relative to the glgen dir); a bundle or a vendored copy puts them in glgen/
