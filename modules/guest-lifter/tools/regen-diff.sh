#!/bin/sh
# tools/regen-diff.sh <old gen dir> <new gen dir>: compare two generated trees (per module folder) and classify:
#   identical | tables-only (only *_table.c / guest_syms.tsv / cold.txt / preempt.txt / regs.txt: tables and metadata, not compiled) | emit (chunk .c files differ)
# plus file and function counts per module. Exit 0 identical, 1 different, 2 usage. SPDX-License-Identifier: MIT
set -u
[ $# = 2 ] && [ -d "$1" ] && [ -d "$2" ] || { echo "usage: regen-diff.sh <old gen> <new gen>"; exit 2; }
a=$1; b=$2; cls=identical
for m in $( (ls "$a"; ls "$b") | sort -u); do
    [ -d "$a/$m" ] && [ -d "$b/$m" ] || { echo "$m: only in one tree"; cls=emit; continue; }
    d=$(diff -rq "$a/$m" "$b/$m" | sed -e "s|$a/$m/||g" -e "s|$b/$m/||g")
    fa=$(ls "$a/$m" | wc -l); fb=$(ls "$b/$m" | wc -l)
    na=$(grep -c '^0x' "$a/$m/${m}_table.c" 2>/dev/null || echo 0); nb=$(grep -c '^0x' "$b/$m/${m}_table.c" 2>/dev/null || echo 0)
    if [ -z "$d" ]; then echo "$m: identical ($fa files, $na fns)"; continue; fi
    nd=$(echo "$d" | wc -l)
    if echo "$d" | grep -v -E '_table\.c|guest_syms\.tsv|cold\.txt|preempt\.txt|regs\.txt' | grep -q .; then c=emit; else c=tables-only; fi
    echo "$m: $c, $nd file(s) differ, files $fa -> $fb, fns $na -> $nb"
    echo "$d" | head -5 | sed 's/^/  /'
    [ $c = emit ] && cls=emit; [ $c = tables-only ] && [ $cls = identical ] && cls=tables-only
done
echo "class: $cls"
[ $cls = identical ]
