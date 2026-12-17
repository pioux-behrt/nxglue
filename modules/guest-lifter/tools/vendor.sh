#!/bin/sh
# tools/vendor.sh <port dir>: copy this guest-lifter checkout's shipped files into <port>/third_party/guest-lifter/
# (exact copies) and write <port>/third_party/guest-lifter.pin (version, commit, "sha256  path" per file).
# The checkout must be clean (the pin names a commit). SPDX-License-Identifier: MIT
set -eu
port=${1:?usage: vendor.sh <port dir>}
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
if [ -n "$(git status --porcelain 2>/dev/null)" ] && [ "${GUESTLIFTER_DIRTY_OK:-0}" != 1 ]; then
    echo "vendor: $here has uncommitted changes; commit first (GUESTLIFTER_DIRTY_OK=1 for a test copy)" >&2; exit 1
fi
commit=$(git rev-parse HEAD 2>/dev/null || echo none)
ver=$(cat VERSION)
dst="$port/third_party/guest-lifter"
rm -rf "$dst"; mkdir -p "$dst"
files=$(sh tools/shipped.sh)
for f in $files; do mkdir -p "$dst/$(dirname "$f")"; cp -p "$f" "$dst/$f"; done
# glgen (modules/guest-lifter/glgen) goes to glgen/ of the copy; pin rows name it glgen/<f>
GG=$(cd glgen && pwd); gfiles=$(sh tools/glgen-shipped.sh "$GG")
for f in $gfiles; do mkdir -p "$dst/glgen/$(dirname "$f")"; cp -p "$GG/$f" "$dst/glgen/$f"; done
{
    echo "# guest-lifter pin (tools/check.sh). Do not edit the vendored files: change guest-lifter, then vendor again."
    echo "version $ver"
    echo "commit $commit"
    for f in $files; do echo "$(sha256sum "$f" | cut -d' ' -f1)  $f"; done
    for f in $gfiles; do echo "$(sha256sum "$GG/$f" | cut -d' ' -f1)  glgen/$f"; done
} > "$port/third_party/guest-lifter.pin"
echo "vendor: guest-lifter $ver ($(echo "$commit" | cut -c1-7)) -> $dst ($(echo "$files $gfiles" | wc -w) files)"
