#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/nm_check.py [repo root]: the archive link rule (CONTRACTS.md section 2.6), table-driven from tools/layers.tsv.
# For each layer with an archive that exists: `nm -u` may show no symbol with another part's prefix except the
# layer's own `undef` prefixes; the global defined symbols of all the archives do not intersect. Layers whose
# archive is not built are listed as skipped. Exit 1 on a violation.
import os, subprocess, sys
root = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else '.')
PREFIX = {'core': 'nxglue_', 'gfx-host': 'gfxhost_', 'sys-host': 'syshost_', 'input-host': 'inputhost_', 'audio-host': 'audiohost_', 'audio-host-core': 'audiohost_',
          'rt': 'nxrt_', 'rt-bridge': 'nxrt_'}
rows = []
for l in open(os.path.join(root, 'tools/layers.tsv')):
    if l.startswith('#') or l.startswith('layer\t') or not l.strip():
        continue
    f = l.rstrip('\n').split('\t')
    if f[6] != '-':
        rows.append((f[0], f[6], [] if f[5] == '-' else f[5].split()))
allp = sorted(set(PREFIX.values()))
bad, defs, done, skip = 0, {}, [], []
for name, arc, undef in rows:
    a = os.path.join(root, arc)
    if not os.path.isfile(a):
        skip.append(name); continue
    own = PREFIX.get(name, '')
    u = subprocess.run(['nm', '-u', a], capture_output=True, text=True).stdout.split()
    foreign = sorted(set(s for s in u if any(s.startswith(p) for p in allp) and not s.startswith(own)
                         and not any(s.startswith(x) for x in undef)))
    if foreign:
        print('nm: %s (%s) leaves foreign symbols undefined: %s' % (name, arc, ' '.join(foreign[:20]))); bad += 1
    d = subprocess.run(['nm', '--defined-only', '-g', a], capture_output=True, text=True).stdout.split('\n')
    defs[name] = set(x.split()[2] for x in d if len(x.split()) >= 3 and x.split()[1] in 'TDBRVW')
    done.append(name)
# (AH3: the staging bundle is gone: sys-host's row names libsyshost_objs.a, its own objects only)
BUNDLES = set()
names = sorted(defs)
for i, x in enumerate(names):
    for y in names[i + 1:]:
        if (x, y) in BUNDLES or (y, x) in BUNDLES:
            continue
        both = sorted(defs[x] & defs[y])
        if both:
            print('nm: %s and %s both define: %s' % (x, y, ' '.join(both[:20]))); bad += 1
print('nm: %s (checked %s; not built: %s)' % ('FAIL' if bad else 'ok', ' '.join(done) or '-', ' '.join(skip) or '-'))
sys.exit(1 if bad else 0)
