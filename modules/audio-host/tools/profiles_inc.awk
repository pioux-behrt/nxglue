# tools/profiles_inc.awk: src/back/profiles.tsv -> build/gen/profiles.inc (one C initializer per row). Run with -F'\t'.
# SPDX-License-Identifier: MIT
/^#/ || NF == 0 { next }
NF != 11 { printf "profiles.tsv:%d: %d columns, want 11\n", NR, NF > "/dev/stderr"; exit 1 }
{
    for (i = 1; i <= 11; i++) gsub(/["\\]/, "", $i)
    printf "{\"%s\", \"%s\", \"%s\", \"%s\", \"%s\", \"%s\", %du, %du, %du, %du, \"%s\"},\n", $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11
}
