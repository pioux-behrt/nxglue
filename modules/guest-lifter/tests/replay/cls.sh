#!/bin/bash
# tests/replay/cls.sh <run.tsv> <fnprof.txt> [frames]: call-weighted per-call deltas lifted - native of cycles, instructions,
# loads, stores, branches (cases without HLE calls; aarch64 runs with NVL_EXTRA=1). SPDX-License-Identifier: MIT
awk -F'\t' -v FR="${3:-6000}" '
FILENAME == ARGV[1] { split($0, fp, " "); calls[fp[1]] = fp[2]; next }
/^#/ { next }
$5 == 0 && $17 == $16 + 1 { a = $1; n[a]++; c[a] += $13 - $21; i[a] += $15 - $23; ld[a] += $32 - $35; st[a] += $33 - $36; br[a] += $34 - $37;
   Lc[a] += $13; Nc[a] += $21; Li[a] += $15; Ni[a] += $23; Lld[a] += $32; Nld[a] += $35; Lst[a] += $33; Nst[a] += $36; Lbr[a] += $34; Nbr[a] += $37 }
END { for (a in n) { w = calls[a] / FR / n[a]
        tc += w * c[a]; ti += w * i[a]; tld += w * ld[a]; tst += w * st[a]; tbr += w * br[a]
        sLc += w * Lc[a]; sNc += w * Nc[a]; sLi += w * Li[a]; sNi += w * Ni[a]; sLld += w * Lld[a]; sNld += w * Nld[a]; sLst += w * Lst[a]; sNst += w * Nst[a]; sLbr += w * Lbr[a]; sNbr += w * Nbr[a] }
  printf "per frame (call-weighted, no-HLE cases): cycles L %.0f N %.0f (L/N %.2f)\n", sLc, sNc, sLc / sNc
  printf "  instructions L %.0f N %.0f (L/N %.2f, extra %.0f)\n", sLi, sNi, sLi / sNi, ti
  printf "  loads L %.0f N %.0f (L/N %.2f, extra %.0f = %.0f%% of extra instructions)\n", sLld, sNld, sLld / sNld, tld, 100 * tld / ti
  printf "  stores L %.0f N %.0f (L/N %.2f, extra %.0f = %.0f%%)\n", sLst, sNst, sLst / sNst, tst, 100 * tst / ti
  printf "  branches L %.0f N %.0f (L/N %.2f, extra %.0f = %.0f%%)\n", sLbr, sNbr, sLbr / sNbr, tbr, 100 * tbr / ti
  printf "  other (ALU/moves/FP) extra %.0f = %.0f%%\n", ti - tld - tst - tbr, 100 * (ti - tld - tst - tbr) / ti }' "$2" "$1"
