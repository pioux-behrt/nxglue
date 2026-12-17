#!/bin/bash
# tests/replay/agg.sh <run.tsv> <fnprof.txt> <targets.tsv> [frames]: per function (median over its cases) + weighted totals.
#   fnprof.txt: "<addr> <calls>" over the capture's fnprof window of [frames] (6000) frames; targets.tsv: addr TAB time share TAB name
#   (the sampler profile the targets came from). Both are game-derived: local, next to the captures. SPDX-License-Identifier: MIT
R=$1 F=$2 TG=$3
awk -F'\t' -v FR="${4:-6000}" '
function med(s,   n, a, i, j, t) { n = split(s, a, " "); for (i = 1; i <= n; i++) for (j = i + 1; j <= n; j++) if (a[j] + 0 < a[i] + 0) { t = a[i]; a[i] = a[j]; a[j] = t }
  return n % 2 ? a[(n + 1) / 2] : (a[n / 2] + a[n / 2 + 1]) / 2 }
FILENAME == ARGV[1] { sh[$1] = $2; nm[$1] = $3; sub(/^f_/, "", nm[$1]); sub(/__[0-9a-f]+$/, "", nm[$1]); next }
FILENAME == ARGV[2] { split($0, fp, " "); calls[fp[1]] = fp[2]; next }
/^#/ { next }
{ a = $1; nc[a]++; L[a] = L[a] " " $13; N[a] = N[a] " " $21; LI[a] = LI[a] " " $15; NI[a] = NI[a] " " $23; LM[a] = LM[a] " " $14; NM[a] = NM[a] " " $22
  ok[a] += ($17 == $16 + 1); hle[a] += $5; if ($5 > 0) { D[a] = D[a] " " $29; nd[a]++ } }
END {
  printf "addr\tfunction\tnova_share%%\tcalls_per_frame\tcases\tN_ok_cases\tL_cyc\tN_cyc\tL/N_cyc\tL_ins\tN_ins\tL/N_ins\tL_IPC\tN_IPC\tD_cyc\n"
  for (a in nc) {
    l = med(L[a]); n = med(N[a]); li = med(LI[a]); ni = med(NI[a]); d = nd[a] ? med(D[a]) : "-"
    cpf = calls[a] / FR
    printf "%s\t%s\t%s\t%.1f\t%d\t%d\t%d\t%d\t%.2f\t%d\t%d\t%.2f\t%.2f\t%.2f\t%s\n", a, substr(nm[a], 1, 48), sh[a], cpf, nc[a], ok[a], l, n, (n > 0 ? l / n : 0), li, ni, (ni > 0 ? li / ni : 0), (l > 0 ? li / l : 0), (n > 0 ? ni / n : 0), d
    wl += cpf * l; wn += cpf * n; wli += cpf * li; wni += cpf * ni; sl += sh[a] * 1; if (n > 0) { swl += sh[a] * (l / n) }
    sw += sh[a]; shl += sh[a]; shn += sh[a] * n / l
  }
  printf "#TOTAL gameplay-call-weighted (calls/frame x cycles): lifted %.0f native %.0f cycles/frame -> L/N %.2f; instructions L/N %.2f\n", wl, wn, wl / wn, wli / wni
  printf "#TOTAL nova-share-weighted (time share, incl. loading): lifted 1.00 -> native %.3f of lifted time -> L/N %.2f (over %.2f%% share)\n", shn / shl, shl / shn, sw
}' "$TG" "$F" "$R"
