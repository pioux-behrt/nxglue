#!/bin/sh
# SPDX-License-Identifier: MIT
# gfx-host: check a shipped shader variant list (docs/VARIANT-LISTS.md) before it is committed. A port's commit hook
# runs it on its shader_variants.txt; make check runs the selftest. The same rules as the loader
# (shader_variant_list_check in src/nvn/shader_prep.c): a list that fails here is not used by the library either.
#   - the first non-empty line is "# gfxhost-variants 1";
#   - every other line is empty, a header line "# <key> <value>" (key title/game/exe/lib/records/tour, value
#     [0-9a-z.+-] only: no free text, so no names), or one record in its exact text form: hex numbers and fixed field
#     names only. A record holds pipeline state and two 64-bit one-way hashes of the shaders' code: no code, no names;
#   - ASCII only, at most 8 MiB, at most 200000 records, no line over 1023 bytes.
# Usage: variant_list_check.sh <list>...   exit 0 all pass, 1 a list fails (first bad line printed), 2 usage.
set -u
[ $# -ge 1 ] || { echo "usage: $0 <shader_variants.txt>..." >&2; exit 2; }
H='[0-9a-f]'
G="^G vs=$H{16} fs=$H{16} f=$H+ a=($H+(,$H+)*)? s=($H+/$H+(,$H+/$H+)*)? c=($H+(:$H+)?(,$H+(:$H+)?)*)? d=$H+ n=[0-9]+ m=$H+ b=$H+ B=($H{16}(,$H{16})*)? k=[0-9]+ t=[0-9]+ p=[0-9]+\$"
C="^C cs=$H{16} l=[0-9]+,[0-9]+,[0-9]+\$"
M='^# (title|game|exe|lib|records|tour) [0-9a-z.+-]+$'
rc=0
for f in "$@"; do
    if [ ! -f "$f" ]; then echo "$f: FAIL: no such file"; rc=1; continue; fi
    sz=$(wc -c < "$f")
    if [ "$sz" -gt 8388608 ]; then echo "$f: FAIL: $sz bytes, over 8 MiB"; rc=1; continue; fi
    if [ "$(LC_ALL=C tr -d '\n\r\040-\176' < "$f" | head -c1 | wc -c)" -ne 0 ]; then
        echo "$f: FAIL: a byte that is not printable ASCII"; rc=1; continue
    fi
    first=$(LC_ALL=C tr -d '\r' < "$f" | grep -n -m1 . | head -1)
    if [ "${first#*:}" != "# gfxhost-variants 1" ]; then echo "$f: FAIL: line ${first%%:*}: not '# gfxhost-variants 1'"; rc=1; continue; fi
    fl=${first%%:*}
    bad=$(LC_ALL=C tr -d '\r' < "$f" | awk -v fl="$fl" 'NR > fl' | LC_ALL=C grep -n -v -E -e "$G" -e "$C" -e "$M" -e '^$' | head -1)
    if [ -n "$bad" ]; then
        n=${bad%%:*}
        echo "$f: FAIL: line $((n + fl)): not a record or header line: $(printf '%s' "${bad#*:}" | cut -c1-120)"
        rc=1; continue
    fi
    long=$(awk 'length($0) > 1023 { print NR; exit }' "$f")
    if [ -n "$long" ]; then echo "$f: FAIL: line $long over 1023 bytes"; rc=1; continue; fi
    zero=$(LC_ALL=C grep -n -E -m1 '(vs|fs|cs)=0{16}( |$)' "$f" | cut -d: -f1)
    if [ -n "$zero" ]; then echo "$f: FAIL: line $zero: a zero hash"; rc=1; continue; fi
    recs=$(LC_ALL=C grep -c -E '^[GC] ' "$f")
    if [ "$recs" -gt 200000 ]; then echo "$f: FAIL: $recs records, over 200000"; rc=1; continue; fi
    echo "$f: OK: $recs records, $sz bytes, hash-only"
done
exit $rc
