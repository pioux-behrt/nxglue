#!/bin/bash
# tests/replay/attr.sh <trace.tsv> <run.tsv> <fnprof.txt> [names.tsv] [leaf_max]: S3.0 attribution of the lifted-only memory traffic
# (nvl_replay NVL_TRACE=1 rows) to call-edge classes, call-weighted per frame like cls.sh (no-HLE cases whose native
# arm passed every rep; weight = the root's calls per frame / its case count).
#   (i)   DIRECT/TAIL edges into spliceable leaves: <= leaf_max (16) guest instructions, no call/svc/br, no branch
#         out of the function, loop-free, no LR-as-data, no sp escape, no variable frame, not setjmp-named
#   (ii)  other DIRECT/TAIL edges (X3: call-site liveness)
#   (iv)  INDIRECT edges (blr/br, IC, rt_dispatch: out of S3)
#   root  the replayed function's own entry/exit (caller unknown in a replay)
#   (iii) guest-stack accesses (native pays them too; S4 target): all, and those in census-clean functions
# Edge traffic = Cpu (incl. the gate word) + host stack + runtime/host-data accesses charged to the edge.
# Output: summary lines (#) and a per-function table. names.tsv (gaddr TAB name, from the game library's symbols) is
# game-derived: local only. SPDX-License-Identifier: MIT
T=$1 R=$2 F=$3 N=${4:-/dev/null} LM=${5:-16}
awk -F'\t' -v FR=6000 -v LM="$LM" '
FILENAME == ARGV[1] { split($0, fp, " "); calls[fp[1]] = fp[2]; next }
FILENAME == ARGV[2] { if ($0 ~ /^#/) next; k = $1 "-" $2; nhle[k] = $5; nok[k] = ($17 == $16 + 1);
                      Lld[k] = $32; Lst[k] = $33; Nld[k] = $35; Nst[k] = $36; next }
FILENAME == ARGV[3] { nm[$1] = $2; next }
/^#/ { next }
{ split($2, p, "[-.]"); k = p[2] "-" p[3] }
!(k in nhle) || nhle[k] != 0 || !nok[k] { next }
$1 == "T" { root = $3; T[k] = 1; R0[k] = root; nc[root]++
  for (i = 6; i <= 21; i++) tv[k, i] = $i; next }
$1 == "E" { ne++; Ek[ne] = k; Ecallee[ne] = $4; Ekind[ne] = $5; Ecalls[ne] = $6; Enins[ne] = $7; Efl[ne] = $8
  t = 0; for (i = 9; i <= 16; i++) t += $i; Etr[ne] = t; Est[ne] = $10 + $12 + $14 + $16; Eld[ne] = $9 + $11 + $13 + $15; next }
END {
  for (k in T) { r = R0[k]; w[k] = calls[r] / FR / nc[r] }
  # columns of T: 4 steps 5 br 6/7 cpu 8/9 gate 10/11 hs 12/13 rt 14/15 hd 16/17 gs 18/19 gsP 20/21 go
  for (k in T) { x = w[k]
    ex = 0; for (i = 6; i <= 15; i++) ex += tv[k, i]; EX += x * ex
    gsa += x * (tv[k, 16] + tv[k, 17] + tv[k, 18] + tv[k, 19]); gsp += x * (tv[k, 18] + tv[k, 19])
    gm += x * (tv[k, 16] + tv[k, 17] + tv[k, 18] + tv[k, 19] + tv[k, 20] + tv[k, 21])
    pmx += x * (Lld[k] + Lst[k] - Nld[k] - Nst[k]); pmn += x * (Nld[k] + Nst[k]); pml += x * (Lld[k] + Lst[k])
    for (i = 6; i <= 15; i++) cls[i] += x * tv[k, i]
    r = R0[k]; fEX[r] += x * ex; fPM[r] += x * (Lld[k] + Lst[k] - Nld[k] - Nst[k]); fGS[r] += x * (tv[k, 16] + tv[k, 17] + tv[k, 18] + tv[k, 19]) }
  for (e = 1; e <= ne; e++) { k = Ek[e]; x = w[k]; fl = Efl[e]; kd = Ekind[e]
    if (Ecallee[e] in nm && nm[Ecallee[e]] ~ /setjmp/) fl = or(fl, 256)  # setjmp-named: never spliced
    leaf = and(fl, 1 + 2 + 4 + 8 + 16 + 32 + 64 + 128 + 256) == 0 && Enins[e] <= LM
    c = kd == "ROOT" ? "root" : kd == "INDIRECT" ? "iv" : leaf ? "i" : "ii"
    A[c] += x * Etr[e]; AS[c] += x * Est[e]; AL[c] += x * Eld[e]; AC[c] += x * Ecalls[e]
    r = R0[k]; fA[r, c] += x * Etr[e]
    if (kd == "DIRECT" || kd == "TAIL") { cc[r, Ecallee[e]] += Ecalls[e] / nc[r]; ccl[r, Ecallee[e]] = c; cn[Ecallee[e]] = Enins[e]; cf[Ecallee[e]] = fl }
    if (kd == "ROOT") { rn[r] = Enins[e]; rf[r] = fl }
    # leaf-size sensitivity (any size, same shape rules)
    if (kd != "ROOT" && kd != "INDIRECT" && and(fl, 1 + 2 + 4 + 8 + 16 + 32 + 64 + 128 + 256) == 0) { for (s = 1; s <= 4; s++) if (Enins[e] <= 8 * 2 ^ (s - 1)) SZ[s] += x * Etr[e]; SZ[9] += x * Etr[e] }
    if (kd != "ROOT" && kd != "INDIRECT" && and(fl, 1 + 4 + 64 + 128) == 0) LOOPLEAF += x * Etr[e]  # leaves that may loop
  }
  TOT = A["i"] + A["ii"] + A["iv"] + A["root"]
  printf "# lifted-only traffic per frame (trace, call-weighted, %d no-HLE cases): %.0f accesses (edge-charged %.0f; unattributed %.0f = before/after the root)\n", length(T), EX, TOT, EX - TOT
  printf "# PMU cross-check: L-N loads+stores per frame %.0f (L %.0f, N %.0f); trace guest-memory accesses %.0f vs N %.0f\n", pmx, pml, pmn, gm, pmn
  printf "# classes: cpu %.0f/%.0f gate %.0f/%.0f hoststack %.0f/%.0f runtime %.0f/%.0f hostdata %.0f/%.0f (ld/st)\n", cls[6], cls[7], cls[8], cls[9], cls[10], cls[11], cls[12], cls[13], cls[14], cls[15]
  for (c in A) printf "# share %-4s %6.1f %% of lifted-only (%.0f/frame; ld %.0f st %.0f; edges %.0f/frame)\n", c, 100 * A[c] / EX, A[c], AL[c], AS[c], AC[c]
  printf "# (i)+(ii) = %.1f %% ; (i) = %.1f %% ; same over the PMU extra: (i)+(ii) %.1f %%, (i) %.1f %%\n", 100 * (A["i"] + A["ii"]) / EX, 100 * A["i"] / EX, 100 * (A["i"] + A["ii"]) / pmx, 100 * A["i"] / pmx
  printf "# leaf size sensitivity (same shape rules), share of lifted-only: <=8 %.1f %%, <=16 %.1f %%, <=32 %.1f %%, <=64 %.1f %%, any %.1f %%; leaves that may loop (any size) %.1f %%\n", 100 * SZ[1] / EX, 100 * SZ[2] / EX, 100 * SZ[3] / EX, 100 * SZ[4] / EX, 100 * SZ[9] / EX, 100 * LOOPLEAF / EX
  printf "# (iii) guest-stack accesses %.0f/frame = %.1f %% of guest-memory accesses (%.1f %% of lifted-only volume); in census-clean functions %.0f = %.1f %% of guest-stack accesses\n", gsa, 100 * gsa / gm, 100 * gsa / EX, gsp, 100 * gsp / gsa
  printf "fn\tname\tcalls_pf\tnins\tflags\textra_trace_pf\textra_pmu_pf\ti%%\tii%%\tiv%%\troot%%\tgstack_pf\ttop_direct_callees(calls/inv:nins:class)\n"
  for (r in nc) {
    lst = ""; n = 0
    for (q in cc) { split(q, z, SUBSEP); if (z[1] != r) continue; L2[++n] = cc[q] "\t" z[2] }
    # top 3 by calls per invocation
    for (j = 1; j <= 3 && n > 0; j++) { b = 0; bv = -1; for (i = 1; i <= n; i++) { split(L2[i], y, "\t"); if (y[1] + 0 > bv) { bv = y[1] + 0; b = i } }
      split(L2[b], y, "\t"); lst = lst sprintf("%s%s:%.1f:%d:%s", lst == "" ? "" : " ", (y[2] in nm ? substr(nm[y[2]], 3, 28) : y[2]), y[1], cn[y[2]], ccl[r, y[2]]); L2[b] = "-1\tx" }
    delete L2
    t = fEX[r] > 0 ? fEX[r] : 1
    printf "%s\t%.40s\t%.1f\t%d\t%d\t%.0f\t%.0f\t%.1f\t%.1f\t%.1f\t%.1f\t%.0f\t%s\n", r, (r in nm ? substr(nm[r], 3) : "?"), calls[r] / FR, rn[r], rf[r], fEX[r], fPM[r],
      100 * fA[r, "i"] / t, 100 * fA[r, "ii"] / t, 100 * fA[r, "iv"] / t, 100 * fA[r, "root"] / t, fGS[r], lst }
}' "$F" "$R" "$N" "$T"
