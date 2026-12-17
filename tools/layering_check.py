#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/layering_check.py [repo root]: the include rule of tools/layers.tsv over the tracked C/C++ files.
# Prints one line per violation ("file:line: includes <h> of layer X; allowed: ...") and a summary; exit 1 on any.
import os, re, subprocess, sys

root = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else '.')
rows = []
for l in open(os.path.join(root, 'tools/layers.tsv')):
    if l.startswith('#') or l.startswith('layer\t') or not l.strip():
        continue
    f = l.rstrip('\n').split('\t')
    if len(f) < 7:
        sys.exit('layers.tsv: bad row: %r' % l)
    rows.append({'name': f[0], 'paths': f[1].split(), 'inc': set() if f[2] == '-' else set(f[2].split()),
                 'status': f[4], 'undef': [] if f[5] == '-' else f[5].split(), 'archive': f[6]})

def layer_of(p):
    best, bl = None, -1
    for r in rows:
        for q in r['paths']:
            if p == q or p.startswith(q.rstrip('/') + '/'):
                if len(q) > bl:
                    best, bl = r['name'], len(q)
    return best

files = subprocess.run(['git', '-C', root, 'ls-files'], capture_output=True, text=True, check=True).stdout.split('\n')
files = [f for f in files if f]
owners = {}   # header file name -> set of layers holding a header of that name ("..." includes)
pub = {}      # the same for headers in an include/ directory (<...> includes: a public header, else a system one)
for f in files:
    if f.endswith(('.h', '.hpp', '.inc')):
        lay = layer_of(f)
        if lay:
            owners.setdefault(os.path.basename(f), set()).add(lay)
            if '/include/' in '/' + f:
                pub.setdefault(os.path.basename(f), set()).add(lay)
own = {}
for f in files:
    lay = layer_of(f)
    if lay and f.endswith(('.h', '.hpp', '.inc')):
        own.setdefault(lay, set()).add(os.path.basename(f))

INC = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')
bad = 0
seen = 0
unplaced = []
for f in files:
    if not f.endswith(('.c', '.h', '.cpp', '.hpp', '.cc', '.m', '.mm', '.inc')):
        continue
    lay = layer_of(f)
    if lay is None:
        unplaced.append(f)
        continue
    r = next(x for x in rows if x['name'] == lay)
    try:
        text = open(os.path.join(root, f), encoding='utf-8', errors='replace').read().split('\n')
    except FileNotFoundError:
        continue
    seen += 1
    if '/third_party/' in '/' + f:
        continue                          # vendored code: its includes are its own (e.g. imgui's optional stb_truetype)
    for i, line in enumerate(text, 1):
        m = INC.match(line)
        if not m:
            continue
        h = os.path.basename(m.group(2))
        if h in own.get(lay, set()):
            continue
        hl = (pub if m.group(1) == '<' else owners).get(h)
        if not hl:
            continue                      # a system / SDL3 / Vulkan header, or one no layer holds
        if hl & r['inc']:
            continue
        print('%s:%d: includes %s of layer %s; layer %s may include: %s' %
              (f, i, m.group(2), ' '.join(sorted(hl)), lay, ' '.join(sorted(r['inc'])) or '-'))
        bad += 1
for r in rows:
    if r['status'] == 'reserved':
        code = [f for f in files if layer_of(f) == r['name'] and f.endswith(('.c', '.h', '.cpp'))]
        if code:
            print('reserved layer %s has code (%d files); flip its status to active first' % (r['name'], len(code)))
            bad += 1
for f in unplaced:
    if f.startswith(('core/', 'modules/', 'shared/')):
        print('%s: in no layer of tools/layers.tsv' % f)
        bad += 1
print('layering: %s (%d files in %d layers, %d violations)' % ('FAIL' if bad else 'ok', seen, len(rows), bad))
sys.exit(1 if bad else 0)
