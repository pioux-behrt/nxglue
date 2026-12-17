#!/usr/bin/env python3
"""Compare two generator decision dumps (guestlifter/decisions.py schema) as data. SPDX-License-Identifier: MIT

  oracle_decisions.py A.json B.json [--ignore cat,...] [--max N] [-q]
  oracle_decisions.py --dirs DIR_A DIR_B [...]     every <module>.decisions.json present in both folders

Sets and maps are compared, never text: key order, indentation and number formatting do not count. Per category it
prints `same <n>` or `DIFF +added -removed ~changed` with the first --max examples (an address is followed by the
function of A that holds it). `stats` and `options` are informational: a differing option is printed first (it
usually explains the rest), a stat never fails the compare. A category that one side records as null (not recorded,
e.g. vlocal under gen.py --jobs) is skipped with a note. Exit 0 = the same decisions, 1 = a difference, 2 = bad input."""
import argparse
import bisect
import json
import os
import sys

INFO = ('stats', 'options', 'schema', 'name', 'base', 'arch')


def load(path):
    try:
        d = json.load(open(path))
    except (OSError, ValueError) as e:
        sys.exit(f'oracle_decisions: {path}: {e}')
    if not str(d.get('schema', '')).startswith('guest-lifter-decisions/'):
        sys.exit(f'oracle_decisions: {path}: not a decisions dump (schema {d.get("schema")!r})')
    return d


def norm(v):
    """A category as a comparable value: list -> set of strings, dict -> {key: normalised value}."""
    if isinstance(v, list):
        return frozenset(norm(x) if isinstance(x, list) else str(x).lower() for x in v)
    if isinstance(v, dict):
        return {str(k).lower(): norm(x) for k, x in v.items()}
    return str(v).lower() if isinstance(v, str) else v


class Where:
    """Function of dump A that holds an address (for the report)."""
    def __init__(self, d):
        fns = d.get('functions') or {}
        self.starts = sorted(int(a, 16) for a in fns)
        self.ends = {int(a, 16): int(e, 16) for a, e in fns.items()}

    def __call__(self, a):
        try:
            x = int(a, 16)
        except (TypeError, ValueError):
            return ''
        i = bisect.bisect_right(self.starts, x) - 1
        if i < 0 or x >= self.ends[self.starts[i]]:
            return ''
        s = self.starts[i]
        return '' if s == x else f' (in f_{s:x})'


def show(v):
    if isinstance(v, frozenset):
        v = sorted(v)
        return '[' + ' '.join(v[:6]) + (' ...' if len(v) > 6 else '') + ']'
    return str(v)


def compare(a, b, ignore=(), mx=5, out=print, label=''):
    """Number of differing categories (0 = the same decisions)."""
    where = Where(a)
    pre = f'{label}: ' if label else ''
    if a.get('arch') != b.get('arch'):
        out(f'{pre}arch {a.get("arch")} vs {b.get("arch")}')
        return 1
    oa, ob = a.get('options') or {}, b.get('options') or {}
    for k in sorted(set(oa) | set(ob)):
        if oa.get(k) != ob.get(k):
            out(f'{pre}option {k}: {oa.get(k)!r} vs {ob.get(k)!r} (informational)')
    bad = 0
    for cat in sorted((set(a) | set(b)) - set(INFO) - set(ignore)):
        va, vb = a.get(cat), b.get(cat)
        if va is None or vb is None:
            if va is None and vb is None:
                continue
            out(f'{pre}{cat:12s} skipped (not recorded by {"A" if va is None else "B"})')
            continue
        na, nb = norm(va), norm(vb)
        if isinstance(na, frozenset) and isinstance(nb, frozenset):
            add, rem = sorted(nb - na), sorted(na - nb)
            if not add and not rem:
                out(f'{pre}{cat:12s} same {len(na)}')
                continue
            bad += 1
            out(f'{pre}{cat:12s} DIFF +{len(add)} -{len(rem)} (A {len(na)}, B {len(nb)})')
            for x in add[:mx]:
                out(f'    + {x}{where(x)}')
            for x in rem[:mx]:
                out(f'    - {x}{where(x)}')
        elif isinstance(na, dict) and isinstance(nb, dict):
            add = sorted(set(nb) - set(na))
            rem = sorted(set(na) - set(nb))
            chg = sorted(k for k in set(na) & set(nb) if na[k] != nb[k])
            if not add and not rem and not chg:
                out(f'{pre}{cat:12s} same {len(na)}')
                continue
            bad += 1
            out(f'{pre}{cat:12s} DIFF +{len(add)} -{len(rem)} ~{len(chg)} (A {len(na)}, B {len(nb)})')
            for k in add[:mx]:
                out(f'    + {k}{where(k)}: {show(nb[k])}')
            for k in rem[:mx]:
                out(f'    - {k}{where(k)}: {show(na[k])}')
            for k in chg[:mx]:
                out(f'    ~ {k}{where(k)}: {show(na[k])} -> {show(nb[k])}')
        elif na != nb:
            bad += 1
            out(f'{pre}{cat:12s} DIFF {show(na)} -> {show(nb)}')
        else:
            out(f'{pre}{cat:12s} same')
    sa, sb = a.get('stats') or {}, b.get('stats') or {}
    ds = [k for k in sorted(set(sa) | set(sb)) if sa.get(k) != sb.get(k)]
    if ds:
        out(f'{pre}stats (informational): ' + ', '.join(f'{k} {sa.get(k)}->{sb.get(k)}' for k in ds[:8]))
    return bad


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--dirs', action='store_true', help='a and b are folders of <module>.decisions.json')
    ap.add_argument('--ignore', default='', help='categories not compared (comma separated)')
    ap.add_argument('--max', type=int, default=5)
    ap.add_argument('-q', action='store_true', help='print only differences and the summary')
    o = ap.parse_args(argv)
    ign = [c for c in o.ignore.split(',') if c]
    pairs = []
    if o.dirs:
        na = {f for f in os.listdir(o.a) if f.endswith('.decisions.json')}
        nb = {f for f in os.listdir(o.b) if f.endswith('.decisions.json')}
        for f in sorted(na ^ nb):
            print(f'decisions: {f} only in {"A" if f in na else "B"}')
        pairs = [(f[:-len('.decisions.json')], os.path.join(o.a, f), os.path.join(o.b, f)) for f in sorted(na & nb)]
        if not pairs:
            print('decisions: no module in both folders')
            return 2
        missing = len(na ^ nb)
    else:
        pairs = [('', o.a, o.b)]
        missing = 0
    total = missing

    def out(line):
        if not o.q or 'DIFF' in line or line.startswith('    ') or 'option' in line:
            print(line)
    for label, pa, pb in pairs:
        n = compare(load(pa), load(pb), ign, o.max, out, label)
        res = 'same' if not n else f'{n} categor' + ('y differs' if n == 1 else 'ies differ')
        print(f'decisions{" " + label if label else ""}: {res}')
        total += n
    return 1 if total else 0


if __name__ == '__main__':
    sys.exit(main())
