#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/deny_check.py [--history] [--words FILE]... [--msg-words FILE]... [--allow FILE]... [--max-bytes N]
# The no-game-data / no-private-text rule (CONTRACTS.md section 7) over the tracked tree, or with --history over every
# path, blob and commit message reachable from any ref. Patterns: tools/deny-patterns/{paths,words,allow}.txt; more
# word and allow files may be given (a private list kept outside the repo). Big files: over --max-bytes (1 MiB)
# outside third_party/ dirs. --msg-words files hold regexes matched case as written, in commit and tag messages only
# (with --history). Prints each hit and one summary line; exit 1 on any hit.
import argparse, os, re, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument('--history', action='store_true')
ap.add_argument('--words', action='append', default=[])
ap.add_argument('--msg-words', action='append', default=[])
ap.add_argument('--allow', action='append', default=[])
ap.add_argument('--max-bytes', type=int, default=1 << 20)
ap.add_argument('--limit', type=int, default=40)
ap.add_argument('--root', default='.')
a = ap.parse_args()
root = os.path.abspath(a.root)
here = os.path.join(root, 'tools', 'deny-patterns')
# A private overlay (rows that name things not ours to publish) is read too when present: $NXGLUE_DENY_OVERLAY
# (default ~/.config/nxglue/deny-overlay) with the same paths.txt / words.txt / allow.txt files, each optional.
overlay = os.environ.get('NXGLUE_DENY_OVERLAY') or os.path.expanduser('~/.config/nxglue/deny-overlay')

def lines(p):
    return [l.rstrip('\n') for l in open(p, encoding='utf-8') if l.strip() and not l.startswith('#')]

def lists(name):
    return [os.path.join(here, name)] + [f for f in [os.path.join(overlay, name)] if os.path.isfile(f)]

paths = [re.compile(l) for f in lists('paths.txt') for l in lines(f)]
words = [re.compile(l.encode(), re.I) for f in lists('words.txt') + a.words for l in lines(f)]
# one combined search first: a blob without any match is not split into lines
anyword = re.compile(b'|'.join(b'(?:' + w.pattern + b')' for w in words), re.I) if words else None
msgwords = []
for f in a.msg_words:
    for l in lines(f):
        if l.startswith('regex:'):
            l = l[6:].split('==>', 1)[0]
        msgwords.append(re.compile(l.encode()))
allow = []
for f in lists('allow.txt') + a.allow:
    for l in lines(f):
        p, w, ln = l.split('\t')
        allow.append((re.compile(p), re.compile(w.encode()), re.compile(ln.encode())))
BIG_OK = re.compile(r'(^|/)third_party/')

def git(*args, **kw):
    return subprocess.run(['git', '-C', root] + list(args), capture_output=True, check=True, **kw).stdout

hits = []
def hit(kind, where, text):
    hits.append('%s: %s: %s' % (kind, where, text))

def scan_text(where, data):
    if b'\0' in data[:8192] or anyword is None or not anyword.search(data):
        return
    for i, ln in enumerate(data.split(b'\n'), 1):
        for w in words:
            for m in w.finditer(ln):
                if any(pr.search(where) and wr.search(m.group(0)) and lr.search(ln) for pr, wr, lr in allow):
                    continue
                hit('word', '%s:%d' % (where, i), m.group(0).decode('utf-8', 'replace'))

def scan_paths(ps):
    for p in ps:
        for r in paths:
            if r.search(p):
                hit('path', p, r.pattern)
                break

if not a.history:
    ps = [p for p in git('ls-files', '-z').decode().split('\0') if p]
    scan_paths(ps)
    for p in ps:
        f = os.path.join(root, p)
        if os.path.islink(f) or not os.path.isfile(f):
            continue
        sz = os.path.getsize(f)
        if sz > a.max_bytes and not BIG_OK.search(p):
            hit('big', p, '%d bytes' % sz)
        scan_text(p, open(f, 'rb').read())
    scope = 'tree: %d files' % len(ps)
else:
    ps = sorted(set(p for p in git('log', '--all', '--format=', '--name-only', '-z').decode().replace('\n', '\0').split('\0') if p))
    scan_paths(ps)
    objs = git('rev-list', '--objects', '--all').decode().split('\n')
    name = {}
    for l in objs:
        if ' ' in l:
            sha, p = l.split(' ', 1)
            name.setdefault(sha, p)
    shas = [l.split(' ')[0] for l in objs if l]
    chk = git('cat-file', '--batch-check=%(objecttype) %(objectname) %(objectsize)', input='\n'.join(shas).encode()).decode().split('\n')
    blobs = []
    for l in chk:
        f = l.split()
        if len(f) == 3 and f[0] == 'blob':
            blobs.append(f[1])
            if int(f[2]) > a.max_bytes and not BIG_OK.search(name.get(f[1], '')):
                hit('big', '%s (%s)' % (name.get(f[1], '?'), f[1][:12]), '%s bytes' % f[2])
    p = subprocess.Popen(['git', '-C', root, 'cat-file', '--batch'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    def _feed():
        try:
            for i in range(0, len(blobs), 4096):
                p.stdin.write(('\n'.join(blobs[i:i + 4096]) + '\n').encode())
        finally:
            p.stdin.close()
    import threading
    threading.Thread(target=_feed, daemon=True).start()
    for sha in blobs:
        hdr = p.stdout.readline().split()
        data = p.stdout.read(int(hdr[2])); p.stdout.read(1)
        scan_text('%s@%s' % (name.get(sha, '?'), sha[:12]), data)
    p.wait()
    msgs = git('log', '--all', '--format=%H%x00%B%x01').split(b'\x01')
    msgs += git('for-each-ref', 'refs/tags', '--format=%(if)%(taggername)%(then)tag:%(refname:short)%00%(contents)%01%(end)').split(b'\x01')
    for m in msgs:
        if b'\0' not in m:
            continue
        sha, body = m.strip(b'\n').split(b'\0', 1)
        for mw in msgwords:
            for mm in mw.finditer(body):
                hit('msg-title', sha.decode()[:16], mm.group(0).decode('utf-8', 'replace'))
        for i, ln in enumerate(body.split(b'\n'), 1):
            for w in words:
                for mm in w.finditer(ln):
                    if any(pr.search('@msg') and wr.search(mm.group(0)) and lr.search(ln) for pr, wr, lr in allow):
                        continue
                    hit('msg', '%s:%d' % (sha.decode()[:12], i), mm.group(0).decode('utf-8', 'replace'))
    scope = 'history: %d paths, %d blobs, %d messages' % (len(ps), len(blobs), len(msgs) - 1)

for h in hits[:a.limit]:
    print(h)
if len(hits) > a.limit:
    print('... %d more' % (len(hits) - a.limit))
print('deny: %s (%s%s, %d hits)' % ('FAIL' if hits else 'ok', scope, ', private overlay' if os.path.isdir(overlay) else '', len(hits)))
sys.exit(1 if hits else 0)
