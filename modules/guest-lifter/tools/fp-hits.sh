#!/bin/sh
# tools/fp-hits.sh <counts.tsv> <game library .so> [<exact list out>]: per guest function, how often an exactness fix-up ran
# and how often it changed a value, from a run of a GL_FP_COUNT build (make FP_COUNT=1; run with GL_FP_COUNT_OUT=<counts.tsv>).
# Each call site (offset in the library) is mapped to the lifted function that holds it (nm: f_<addr> / f_<name>__<addr>).
# Prints one row per function with hits (most changes first) and a summary; <exact list out> gets the functions whose
# fix-ups changed a value (the only candidates for fp_exact_list under fp_exact = relaxed). The list and the table name
# game addresses: keep them local (never commit them). Functions with no row had no fix-up at all: safe to relax by
# construction for that run. "changed" = the ARM result differs from the host's, NaN-vs-NaN not counted.
# SPDX-License-Identifier: MIT
set -eu
counts=$1 lib=$2 out=${3:-}
[ -f "$counts" ] && [ -f "$lib" ] || { echo "usage: fp-hits.sh <counts.tsv> <game.so> [<exact list out>]" >&2; exit 2; }
NM=${NM:-nm}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
$NM -n --defined-only "$lib" | awk '$2 ~ /^[tT]$/ && $3 ~ /^f_/ {print $1, $3}' > "$tmp/syms"
[ -s "$tmp/syms" ] || { echo "fp-hits: no f_ symbols in $lib (stripped?)" >&2; exit 1; }
awk -v OUT="$out" '
function hexv(h,   i, c, v) { v = 0; h = tolower(h); sub(/^0x/, "", h)
    for (i = 1; i <= length(h); i++) { c = index("0123456789abcdef", substr(h, i, 1)); if (!c) return -1; v = v * 16 + c - 1 }
    return v }
function guest(s,   g) { g = s; if (match(g, /__[0-9a-fA-F]+$/)) return "0x" substr(g, RSTART + 2); sub(/^f_/, "", g); return "0x" g }
FNR == NR { A[n] = hexv($1); S[n] = $2; n++; next }
/^#/ { next }
{   o = hexv($2); lo = 0; hi = n - 1; k = -1
    while (lo <= hi) { m = int((lo + hi) / 2); if (A[m] <= o) { k = m; lo = m + 1 } else hi = m - 1 }
    if (k < 0) { un++; next }
    f = S[k]; seen[f] = 1
    for (j = 0; j < 8; j++) T[f, j] += $(4 + j)
    sites[f]++ }
END {
    nf = 0; nc = 0
    for (f in seen) { nf++; ch = T[f,1] + T[f,3] + T[f,5] + T[f,7]; C[f] = ch; if (ch) nc++ }
    printf "#guest\tsym\tsites\tnan_taken\tnan_changed\tfpcr_taken\tfpcr_changed\tvec_taken\tvec_changed\tcvt_taken\tcvt_changed\n"
    for (f in seen) {
        printf "%s\t%s\t%d", guest(f), f, sites[f]
        for (j = 0; j < 8; j++) printf "\t%d", T[f, j]
        printf "\n" | "sort -t\"\t\" -k5,5nr -k9,9nr -k7,7nr"
        if (OUT != "" && C[f]) print guest(f) "\t# " f > OUT
    }
    close("sort -t\"\t\" -k5,5nr -k9,9nr -k7,7nr")
    printf "fp-hits: %d function(s) with a fix-up taken, %d with a changed value, %d call site(s) outside lifted functions (nested slow paths)\n", nf, nc, un > "/dev/stderr"
}' "$tmp/syms" "$counts"
