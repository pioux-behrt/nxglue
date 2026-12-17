# tests/fndiff/fd_cmp.awk: compare two arms' "F" lines (research diffharness-20261201). SPDX-License-Identifier: MIT
#   awk -v pair=<A~B> -v fields="outcome ret heap ..." -v floor=<cases> -f fd_cmp.awk <A.out> <B.out>
# Per function: "R <name> <pair> PASS|FAIL|SKIP <equal>/<compared> <why>" and up to 3 "D" lines (first differences).
# A field that is "-" on either side is not compared (the row arm has no guest registers). A function with an "S"
# line on either side is SKIP with that reason; one with fewer than `floor` compared cases is FAIL (never PASS);
# a case present on one side only is a difference (field "missing").
function val(line, f,   i, n, a) {
    if (f == "outcome") { split(line, a, " "); return a[4] }
    n = split(line, a, " ")
    for (i = 5; i <= n; i++) if (index(a[i], f "=") == 1) return substr(a[i], length(f) + 2)
    return "?"
}
FNR == 1 { side++ }
$1 == "S" { skip[$2] = (skip[$2] ? skip[$2] "," : "") $4; fn[$2] = 1; next }
$1 == "F" {
    k = $2 SUBSEP $3; fn[$2] = 1
    if (side == 1) A[k] = $0; else B[k] = $0
    next
}
END {
    nf = split(fields, F, " ")
    for (k in A) { split(k, kk, SUBSEP); cases[kk[1]]++ }
    for (k in B) if (!(k in A)) { split(k, kk, SUBSEP); cases[kk[1]]++ }
    for (name in fn) {
        if (name in skip) { printf "R %s %s SKIP 0/0 %s\n", name, pair, skip[name]; continue }
        eq = 0; tot = 0; shown = 0
        for (k in A) {
            split(k, kk, SUBSEP); if (kk[1] != name) continue
            tot++
            if (!(k in B)) { if (shown++ < 3) printf "D %s %s case %s missing in B\n", name, pair, kk[2]; continue }
            bad = ""
            for (i = 1; i <= nf; i++) {
                a = val(A[k], F[i]); b = val(B[k], F[i])
                if (a == "-" || b == "-") continue
                if (a != b) { bad = F[i] " A=" a " B=" b; break }
            }
            if (bad == "") eq++
            else if (shown++ < 3) printf "D %s %s case %s %s\n", name, pair, kk[2], bad
        }
        for (k in B) { split(k, kk, SUBSEP); if (kk[1] == name && !(k in A)) { tot++; if (shown++ < 3) printf "D %s %s case %s missing in A\n", name, pair, kk[2] } }
        st = tot < floor ? "FAIL" : eq == tot ? "PASS" : "FAIL"
        why = tot < floor ? "below-floor:" floor : eq == tot ? "-" : "mismatch"
        printf "R %s %s %s %d/%d %s\n", name, pair, st, eq, tot, why
    }
}
