#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/i18n_mark.sh: a native speaker's review mark (UI i18n M1 plan 8). Flips the flag d (AI draft) to r (reviewed) on the
# lines of <module>/strings/<lang>.tsv whose key matches an extended regex, and updates the file's header:
# reviewer=<name>, reviewed=<date>, status=reviewed when no draft line is left (else status=draft).
#   tools/i18n_mark.sh <module dir> <lang> <key-regex> <reviewer>
# Prints the number of lines it marked. Only a reviewer's edit runs this; agents never mark their own drafts.
set -e
[ $# -eq 4 ] || { echo "usage: $0 <module dir> <lang> <key-regex> <reviewer>" >&2; exit 2; }
f=$1/strings/$2.tsv
[ -f "$f" ] || { echo "i18n_mark: no $f" >&2; exit 1; }
[ "$2" != en ] || { echo "i18n_mark: English is the source" >&2; exit 1; }
case "$4" in *[!A-Za-z0-9._@-]*) echo "i18n_mark: reviewer: letters, digits, . _ @ - only" >&2; exit 2;; esac
t=$f.mark.$$
awk -F'\t' -v OFS='\t' -v re="$3" -v who="$4" -v day="$(date +%Y-%m-%d)" '
  NR == 1 { hdr = $0; next }
  /^#/ || $0 == "" { body[++n] = $0; next }
  { if ($1 ~ re && $3 ~ /d/) { sub(/d/, "r", $3); m++ } if ($3 ~ /d/) left++; body[++n] = $0 }
  END {
    if (m) { sub(/reviewer=[^ ]*/, "reviewer=" who, hdr); sub(/reviewed=[^ ]*/, "reviewed=" day, hdr) }
    sub(/status=[^ ]*/, "status=" (left ? "draft" : "reviewed"), hdr)
    print hdr; for (i = 1; i <= n; i++) print body[i]
    print m + 0 > "/dev/stderr"
  }' "$f" > "$t" 2> "$t.n"
mv "$t" "$f"; echo "i18n_mark: $f: $(cat "$t.n") line(s) marked reviewed"; rm -f "$t.n"
