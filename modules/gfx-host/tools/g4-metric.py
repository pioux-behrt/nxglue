#!/usr/bin/env python3
"""g4-metric.py: one number per perf run for abab-verdict.py (proposal 20261116-main-gate-g4-knobs).
  g4-metric.py vk  <run.log> [--skip-s 40] [--win-s 60|full] [--min-frame 0] [--unit ms|fps]
      [vk] t=<s> frame N <x> fps max Mms samples; window = [t0+skip, t0+skip+win] where t0 = first sample with frame >= min-frame.
      ms = mean of 1000/fps per sample, fps = mean fps (never mixed: pick one unit, default ms).
  g4-metric.py cpu <run dir> [--skip-s 40] [--win-s 60|full] [--mode main|all]
      Dragon per-thread CPU sampler (cpu.txt 'S t' / 'T tid name ns' + game.log '[thread] name tid'): guest CPU ms per 60 fps frame.
  g4-metric.py cachecheck <run.log>   -> 'loaded=<bytes> hits=<n>/<n> ok|EMPTY|MISS'  (pipeline cache state of a timed run)
Prints one number (or the cachecheck line)."""
import re, sys, argparse
ap = argparse.ArgumentParser(); ap.add_argument('kind'); ap.add_argument('path')
ap.add_argument('--skip-s', type=float, default=40); ap.add_argument('--win-s', default='60')
ap.add_argument('--min-frame', type=int, default=0); ap.add_argument('--unit', default='ms'); ap.add_argument('--mode', default='main')
a = ap.parse_args(); win = None if a.win_s == 'full' else float(a.win_s)
def window(rows):  # rows sorted by t
    t0 = rows[0][0] + a.skip_s
    return [r for r in rows if r[0] >= t0 and (win is None or r[0] <= t0 + win)]
if a.kind == 'vk':
    rows = []
    for l in open(a.path, errors='replace'):
        m = re.search(r't=([\d.]+) frame (\d+) ([\d.]+) fps max (\d+)ms', l)
        if m and '[vk] t=' in l and int(m.group(2)) >= a.min_frame: rows.append((float(m.group(1)), float(m.group(3))))
    w = window(rows)
    if not w: sys.exit('no samples in window')
    print('%.4f' % (sum(1000 / f for _, f in w) / len(w) if a.unit == 'ms' else sum(f for _, f in w) / len(w)))
elif a.kind == 'cpu':
    d = a.path.rstrip('/'); rows = []; cur = None
    for l in open(d + '/cpu.txt', errors='replace'):
        p = l.split()
        if not p or p[0] == '#': continue
        if p[0] == 'S': cur = {'t': float(p[1]), 'th': {}}; rows.append(cur)
        elif p[0] == 'T' and cur is not None and len(p) >= 5: cur['th'][p[1]] = (p[2], int(p[3]))
    rows = [r for r in rows if r['th']]
    g = {m.group(2): m.group(1) for m in (re.match(r'\[thread\] (\S+) tid (\d+) ', l) for l in open(d + '/game.log', errors='replace')) if m}
    # the last sample is the exit/teardown one: dropped (as in the 11-16 analysis)
    end = rows[-2]; start_t = rows[0]['t'] + a.skip_s
    s = min(rows, key=lambda r: abs(r['t'] - start_t))
    e = end if win is None else min(rows, key=lambda r: abs(r['t'] - (s['t'] + win)))
    span = e['t'] - s['t']; tot = 0
    for tid, (n, ns) in e['th'].items():
        if tid in g and (a.mode == 'all' or 'main' in g[tid]): tot += ns - s['th'].get(tid, (0, ns))[1]
    print('%.4f' % (tot / 1e6 / (span * 60)))
elif a.kind == 'cachecheck':
    t = open(a.path, errors='replace').read()
    m = re.findall(r'pipeline cache: loaded (\d+) bytes', t); h = re.findall(r'pipelines (\d+), cache hits (\d+)', t)
    ld = int(m[-1]) if m else 0
    miss = sum(int(p) - int(c) for p, c in h)
    print('loaded=%d hits=%s %s' % (ld, '/'.join(['%d' % sum(int(c) for _, c in h), '%d' % sum(int(p) for p, _ in h)]), 'EMPTY' if ld == 0 else ('MISS' if miss else 'ok')))
