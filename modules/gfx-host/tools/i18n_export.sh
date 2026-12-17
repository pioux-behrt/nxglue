#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/i18n_export.sh: one language's table for a native-speaker review (UI i18n M1 plan 8), as a tab-separated sheet a
# spreadsheet opens: key, English, current text, flags, budget, notes (empty, for the reviewer). Short forms (flag s) are
# their own rows. Untranslated keys come out with an empty text. The reviewer returns the sheet; a reviewer's edit puts the
# texts back and runs tools/i18n_mark.sh on the lines they checked.
#   tools/i18n_export.sh <module dir> <lang>  > <lang>-review.tsv
set -e
[ $# -eq 2 ] || { echo "usage: $0 <module dir> <lang>" >&2; exit 2; }
en=$1/strings/en.tsv; f=$1/strings/$2.tsv
[ -f "$en" ] || { echo "i18n_export: no $en" >&2; exit 1; }
[ -f "$f" ] || f=/dev/null
printf 'key\tEnglish\ttext\tflags\tbudget\tnotes\n'
awk -F'\t' -v OFS='\t' '
  FNR == NR { if ($0 !~ /^#/ && $0 != "") { k = $1; if ($3 ~ /s/) k = "short|" k; tr[k] = $2; fl[k] = $3; bu[k] = $4 } next }
  /^#/ || $0 == "" || $3 ~ /x/ { next }
  { e = $2 == "=" ? $1 : $2; print $1, e, tr[$1], fl[$1], ($4 != "" ? $4 : bu[$1]), ""
    if (("short|" $1) in tr) print $1 " (short form)", e, tr["short|" $1], fl["short|" $1], bu["short|" $1], "" }
' "$f" "$en"
