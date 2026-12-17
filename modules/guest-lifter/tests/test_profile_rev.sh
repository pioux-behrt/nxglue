#!/bin/sh
# tests/test_profile_rev.sh: glgen's `profile --rev` must move whenever a profile key is added, removed or renamed
# (a stale local glgen with the same rev but fewer keys failed at parse: proposal glgen-stale-profile-reader).
# tests/profile-keys.tsv records "<rev> <sha256 of the key names, in order>" per revision; the keys in
# modules/guest-lifter/glgen/profile.cpp must hash to the line of the current PROFILE_REV, and profile.py must
# carry the same rev. Changing keys: bump PROFILE_REV (both readers) and add a line; never edit an old line.
# SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
src=${1:-}
[ -n "$src" ] || for c in "$here/glgen/profile.cpp" "$here/../../modules/guest-lifter/glgen/profile.cpp"; do [ -f "$c" ] && { src=$c; break; }; done
[ -f "$src" ] || { echo "test_profile_rev: SKIP (no glgen/profile.cpp next to this tree)"; exit 0; }
tsv=${2:-$here/tests/profile-keys.tsv}
rev=$(sed -n 's/^constexpr int PROFILE_REV = \([0-9][0-9]*\);.*/\1/p' "$src")
hash=$(awk '/static const std::vector<Key> k = \{/{on=1;next} on&&/^    \};/{exit} on&&match($0,/\{"[a-z0-9_]+"/){print substr($0,RSTART+2,RLENGTH-3)}' "$src" | sha256sum | cut -c1-16)
n=$(awk '/static const std::vector<Key> k = \{/{on=1;next} on&&/^    \};/{exit} on&&match($0,/\{"[a-z0-9_]+"/){c++} END{print c+0}' "$src")
[ -n "$rev" ] && [ "$n" -gt 0 ] || { echo "test_profile_rev: FAIL (cannot read PROFILE_REV / keys from $src)"; exit 1; }
fails=0
want=$(awk -v r="$rev" '$1==r{print $2}' "$tsv")
if [ "$want" = "$hash" ]; then echo "test_profile_rev: r$rev: $n keys match $tsv ok"
else echo "test_profile_rev: FAIL r$rev keys hash $hash ($n keys), recorded '${want:-none}': keys changed without a PROFILE_REV bump (bump it in glgen/profile.cpp AND guestlifter/profile.py, add a line to $tsv)"; fails=1; fi
dup=$(awk '$1!~/^#/&&NF{print $2}' "$tsv" | sort | uniq -d)
[ -z "$dup" ] || { echo "test_profile_rev: FAIL the same key set is recorded under two revs ($dup)"; fails=1; }
py=$here/guestlifter/profile.py
if [ -f "$py" ]; then
    pyrev=$(sed -n 's/^PROFILE_REV = \([0-9][0-9]*\).*/\1/p' "$py")
    [ "$pyrev" = "$rev" ] && echo "test_profile_rev: profile.py r$pyrev = glgen r$rev ok" || { echo "test_profile_rev: FAIL profile.py PROFILE_REV '$pyrev' != glgen $rev"; fails=1; }
fi
exit $fails
