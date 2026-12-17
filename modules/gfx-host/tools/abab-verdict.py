#!/usr/bin/env python3
"""abab-verdict.py: the 1.5x-spread rule + a sequential early-stop check for ABAB perf pairs (research/perf-test-length-20261116.md).
usage: abab-verdict.py [--floor-pct 0.5] [--lower-better] A1,A2,... B1,B2,...      (one number per run, ms/frame or fps, never mixed)
Rule (house): PASS if |mean(B)-mean(A)| > 1.5 * max(range(A), range(B)) and every B is on one side of every A.
Sequential (new, advisory): with K>=2 pairs: STOP-PASS if PASS and |d| > 3*1.5*spread and |d| >= floor (floor = floor-pct % of mean(A));
STOP-NULL if 1.5*spread <= floor and |d| <= floor/2; else CONTINUE (never stop on K=1; K=3 is the normal minimum for a PASS claim)."""
import sys, statistics as st
a = sys.argv[1:]; fp = 0.5
if a and a[0] == '--floor-pct': fp = float(a[1]); a = a[2:]
if a and a[0] == '--lower-better': a = a[1:]
A = [float(x) for x in a[0].split(',')]; B = [float(x) for x in a[1].split(',')]
d = st.mean(B) - st.mean(A); sp = max(max(A) - min(A), max(B) - min(B)); thr = 1.5 * sp
sep = max(B) < min(A) or min(B) > max(A)
floor = abs(st.mean(A)) * fp / 100
rule = 'PASS' if abs(d) > thr and sep else 'noise'
k = min(len(A), len(B))
if k < 2: seq = 'CONTINUE (K<2)'
elif rule == 'PASS' and abs(d) > 3 * thr and abs(d) >= floor: seq = 'STOP-PASS' + ('' if k >= 3 else ' (K=2: say so in the report)')
elif thr <= floor and abs(d) <= floor / 2: seq = 'STOP-NULL'
else: seq = 'CONTINUE'
print('K=%d meanA=%.4g meanB=%.4g diff=%+.4g 1.5xspread=%.4g floor=%.4g separated=%s rule=%s sequential=%s' % (k, st.mean(A), st.mean(B), d, thr, floor, sep, rule, seq))
