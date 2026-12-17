# tests/fndiff/fd_ratchet.awk: the ratchet of the per-function differential harness (research diffharness-20261201).
# SPDX-License-Identifier: MIT
#   awk -v fam=<family> [-v write=1 -v out=<new ratchet>] -f fd_ratchet.awk ratchet.tsv results > results.new
# ratchet.tsv (committed, tab-separated; it may only go up):
#   count <family> <pair> <n>              at least n functions of the family PASS on that pair
#   pass  <family> <pair> <function>       a function that passed once must keep passing (SDK export names only)
#   known <family> <pair> <function> <why> a known difference: reported KNOWN, not FAIL; when it passes, the line goes
# Results are fd_cmp.awk "R" lines; this prints them back (FAIL -> KNOWN where listed) plus the ratchet's own R lines.
BEGIN { FS = "\t" }
FILENAME == ARGV[1] {
    if ($0 ~ /^#/) { keep[++nk] = $0; next }
    if (NF < 4 || $1 !~ /^(count|pass|known)$/) next   # not a ratchet line (e.g. a pasted result): dropped
    if ($2 != fam) { keep[++nk] = $0; next }
    if ($1 == "count") cnt[$3] = $4
    else if ($1 == "pass") pass[$4 SUBSEP $3] = 1
    else if ($1 == "known") known[$4 SUBSEP $3] = $5
    next
}
{
    split($0, r, " ")
    k = r[2] SUBSEP r[3]
    if (r[4] == "FAIL" && (k in known)) { sub(/ FAIL /, " KNOWN "); $0 = $0 " (" known[k] ")" }
    st[k] = r[4]; if (r[4] == "PASS") npass[r[3]]++
    seen[r[3]] = 1
    print
}
END {
    for (k in known) {
        split(k, kk, SUBSEP)
        if (st[k] == "PASS") { printf "R %s ratchet:known-fixed:%s PASS - drop-the-known-line\n", kk[1], kk[2]; delete known[k] }
    }
    for (k in pass) {
        split(k, kk, SUBSEP)
        if (st[k] != "PASS") printf "R %s ratchet:pass:%s FAIL - was-passing-now-%s\n", kk[1], kk[2], st[k] == "" ? "absent" : st[k]
    }
    for (p in cnt) {
        n = npass[p] + 0
        if (n < cnt[p]) printf "R %s ratchet:count:%s FAIL %d/%d below-the-ratchet\n", fam, p, n, cnt[p]
        else printf "R %s ratchet:count:%s PASS %d/%d %s\n", fam, p, n, cnt[p], (n > cnt[p] ? "up-available" : "-")
    }
    if (write) {
        for (i = 1; i <= nk; i++) print keep[i] > out
        for (p in seen) if (p !~ /^(ratchet|selftest|must-enter)/) {
            n = npass[p] + 0; if (cnt[p] + 0 > n) n = cnt[p]
            printf "count\t%s\t%s\t%d\n", fam, p, n > out
        }
        for (k in st) { split(k, kk, SUBSEP); if (st[k] == "PASS" && kk[2] !~ /^(ratchet|selftest|must-enter)/ && kk[1] != fam) pass[k] = 1 }
        for (k in pass) { split(k, kk, SUBSEP); printf "pass\t%s\t%s\t%s\n", fam, kk[2], kk[1] > out }
        for (k in known) { split(k, kk, SUBSEP); printf "known\t%s\t%s\t%s\t%s\n", fam, kk[2], kk[1], known[k] > out }
    }
}
