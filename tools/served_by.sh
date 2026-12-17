#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/served_by.sh <game.log> <expect file>: the "served by" check of a port smoke (dup_check, "all
# library methods executed, never local copies in ports"). Reads the library lines of one run:
#   core/rt   `[sm] GetService <name> -> port table | port section | core/rt | provider <p> | stub` (first lookup of each
#             name) and `[sm] WARN <name>: the ... shadows provider <p>` (a port copy hides a library service)
#   sys-host  `[syshost] platform layer: sys-host abi N (prefix P, flags F)` and the module banners
# The expect file (the port's, e.g. test/served_by.txt) has one rule per line ('#' comments):
#   service <name> <server...>   the name, when the game asked for it, was answered by <server> ("provider sys-host",
#                                "core/rt", ...); a name the run never asked for is reported, not failed
#   line <ERE>                   a line matching the regex is in the log (a banner, the platform layer line)
# Any `[sm] WARN ... shadows provider` line fails. Output: one line per rule; the last line is
# "served-by: PASS|FAIL (<n> rules, <k> failed)". Exit 0 on PASS.
log=${1:?game.log}; exp=${2:?expect file}
[ -r "$log" ] || { echo "served-by: FAIL (no log $log)"; exit 1; }
[ -r "$exp" ] || { echo "served-by: FAIL (no expect file $exp)"; exit 1; }
n=0; bad=0
if ! grep -q '^\[sm\] GetService [^ ]* -> ' "$log"; then
    echo "FAIL core/rt has no served-by lines in this log (a core/rt before \"served by\", CONTRACTS 7)"; bad=$((bad + 1))
fi
while read -r kind a rest; do
    case $kind in ''|'#'*) continue;; esac
    n=$((n + 1))
    case $kind in
    service)
        got=$(grep -m1 -E "^\[sm\] GetService $(printf '%s' "$a" | sed 's/[.[\*^$]/\\&/g') -> " "$log" | sed 's/^.* -> //')
        if [ -z "$got" ]; then
            if grep -q -E "^\[sm\] GetService $a\$" "$log"; then echo "FAIL $a: asked for, but no served-by line"; bad=$((bad + 1))
            else echo "INFO $a: not asked for in this run"; fi
        elif [ "$got" = "$rest" ]; then echo "ok   $a -> $got"
        else echo "FAIL $a -> $got (expected: $rest)"; bad=$((bad + 1)); fi;;
    line)
        re="$a${rest:+ $rest}"
        if grep -q -E -- "$re" "$log"; then echo "ok   line /$re/"; else echo "FAIL line /$re/ not in the log"; bad=$((bad + 1)); fi;;
    *) echo "FAIL unknown rule: $kind"; bad=$((bad + 1));;
    esac
done < "$exp"
w=$(grep -c '^\[sm\] WARN .* shadows provider' "$log")
if [ "$w" -gt 0 ]; then grep '^\[sm\] WARN .* shadows provider' "$log" | sed 's/^/FAIL /' | head -20; bad=$((bad + w)); fi
[ "$bad" = 0 ] && { echo "served-by: PASS ($n rules, 0 failed)"; exit 0; }
echo "served-by: FAIL ($n rules, $bad failed)"; exit 1
