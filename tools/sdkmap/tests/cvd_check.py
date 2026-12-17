#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tests/cvd_check.py: the sdkmap palette under simulated colour vision deficiency (Machado 2009, severity 1.0, linear RGB):
every pair of state colours keeps CIE76 delta E >= 15 under protanopia, deuteranopia, tritanopia and normal vision, the label
colours reach contrast 4.5 on their fills, and pending is the green hue (hatched)."""
import importlib.util, itertools, os, sys
here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('sdkmap', os.path.join(here, '..', 'sdkmap.py')); sm = importlib.util.module_from_spec(spec); spec.loader.exec_module(sm)
M = {'normal': [[1, 0, 0], [0, 1, 0], [0, 0, 1]],
     'protanopia': [[0.152286, 1.052583, -0.204868], [0.114503, 0.786281, 0.099216], [-0.003882, -0.048116, 1.051998]],
     'deuteranopia': [[0.367322, 0.860646, -0.227968], [0.280085, 0.672501, 0.047413], [-0.011820, 0.042940, 0.968881]],
     'tritanopia': [[1.255528, -0.076749, -0.178779], [-0.078411, 0.930809, 0.147602], [0.004733, 0.691367, 0.303900]]}
def rgb(h): return [int(h[i:i + 2], 16) for i in (1, 3, 5)]
def lab(c):
    r, g, b = [sm._lin(x) for x in c]
    X, Y, Z = 0.4124 * r + 0.3576 * g + 0.1805 * b, 0.2126 * r + 0.7152 * g + 0.0722 * b, 0.0193 * r + 0.1192 * g + 0.9505 * b
    f = lambda t: t ** (1 / 3) if t > 0.008856 else 7.787 * t + 16 / 116
    fx, fy, fz = f(X / 0.95047), f(Y), f(Z / 1.08883)
    return (116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz))
def sim(c, m):
    l = [sm._lin(x) for x in c]; o = [max(0.0, min(1.0, sum(m[i][j] * l[j] for j in range(3)))) for i in range(3)]
    return [255 * (12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055) for v in o]
bad = []; worst = (999, '')
for name, m in M.items():
    for a, b in itertools.combinations(['green', 'blue', 'design', 'gray', 'unnamed', 'bypassed'], 2):
        la, lb = lab(sim(rgb(sm.COL[a]), m)), lab(sim(rgb(sm.COL[b]), m))
        de = sum((x - y) ** 2 for x, y in zip(la, lb)) ** .5
        if de < worst[0]: worst = (de, '%s %s/%s' % (name, a, b))
        if de < 15: bad.append('%s %s vs %s: dE %.1f (L gap %.1f)' % (name, a, b, de, abs(la[0] - lb[0])))
for s in sm.COL:
    fills = [sm.COL[s]] + ([sm.HATCH2] if s == 'pending' else [])
    for f in fills:
        if sm.contrast(sm.FG[s], f) < 4.5: bad.append('label contrast %s on %s: %.2f' % (s, f, sm.contrast(sm.FG[s], f)))
if sm.COL['pending'] != sm.COL['green']: bad.append('pending must be the green hue')
if bad: print('\n'.join(bad)); sys.exit(1)
print('ok: min delta E %.1f (%s), label contrast >= 4.5 on all fills' % worst)
