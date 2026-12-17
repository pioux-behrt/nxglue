#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/dup_check.py: the "no secret port copy" rule (libraries first). A port may keep only game-unique code: a copy
# of library code that the port still builds, links and calls means a landed library change is never exercised.
# Four layers, each over every port of the port list:
#   services  the port registers a HOS service (SERVICE / NXRT_SERVICE) that a library also serves. core/rt looks a
#             name up in the port's table FIRST (core/rt/src/ipc/registry.c), so the port copy is the one that runs.
#   symbols   functions defined by the port's own objects in its linked x86 executable whose name matches a library
#             function (exact, or equal after the library prefix is stripped), with call-graph reachability from the
#             executable's roots (main, exports, address-taken functions), and whether the library twin is linked/reached.
#   clones    normalized function bodies (identifiers / numbers / strings folded, comments and layout dropped) of the
#             port source against the library modules: 10-token shingles, Jaccard >= --clone-j (default 0.6) for
#             bodies of >= --min-tok tokens. Grouped per port file -> library file.
#   runtime   which module served each service in the port's latest x86 log: every "[tag] ..." line is matched to the
#             format strings of the library and of the port source; a line only the port can print = served by the port.
# Plus the deny layer: each port tree may hold .nxglue-deleted.tsv (code deleted in a library move: paths, function
# names, services, body hashes, call = a regex over the port's source text: a settings row the library owns now, say).
# A port in the monorepo (ports/<code>/, owner 12-08) has no table of its own: ONE table ports/deny.tsv serves every
# port under ports/ (deny_file); --deny-table FILE names the table explicitly (the import check of an outside tree).
# Any reappearance fails, with no allowlist. And the retired layer: code every port
# must lose (RETIRED below), gated through the allowlist ratchet like the called findings. --record appends rows before a deletion.
#
# The port list and the allowlist name ports, so they live outside this repo (CONTRACTS.md section 5):
#   $NXGLUE_DUP_PORTS (default ~/.config/nxglue/dup-ports.tsv): port <TAB> tree <TAB> ref <TAB> build-glob <TAB> log
#       (tree/build-glob/log: $HOME expanded; ref "-" = the work tree as is; build-glob = dirs holding the x86 exe,
#       newest x86-64 ELF executable wins; log "-" = none, else a file or a glob, newest wins)
#   $NXGLUE_DUP_ALLOW (default ~/.config/nxglue/dup-allow.tsv): known findings (the ratchet; --update-allow writes it)
#
#   tools/dup_check.py [--port P]... [--layers services,symbols,clones,runtime,deny,retired] [--report FILE.md] [--json FILE]
#   tools/dup_check.py --check         make check row: fail on a deny hit or a called finding not in the allowlist
#   tools/dup_check.py --update-allow  write the current called findings into the allowlist (lowers; --grow adds)
#   tools/dup_check.py --record TREE FILE[:FUNC]... [--lib MODULE] [--note TEXT]
#                                      append FILE (path row, its function names, services and body hashes) to
#                                      TREE/.nxglue-deleted.tsv: run it before deleting a port copy
#   tools/dup_check.py --deny-only TREE [--deny-table FILE]  the deny layer alone over one port tree (make ports-check)
#                                      (+ the built-in launcher rows when the tree's nxglue.profile has a [launcher] table:
#                                      LAUNCHER_DENY, owner 12-07: no port-owned launcher, AppRun or .desktop file)
# No dependencies beyond python3, git and binutils (nm, objdump, readelf). Exit 0 = clean (report mode always 0).
import argparse, fnmatch, glob, hashlib, io, json, os, re, subprocess, sys, tarfile, time
from collections import defaultdict

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
LIBS = ['core', 'rt', 'rt-bridge', 'gfx-host', 'sys-host', 'audio-host', 'audio-host-core', 'input-host', 'net-host',
        'shared', 'guest-lifter']
MODULE = {'core': 'core', 'rt': 'core/rt', 'rt-bridge': 'core/rt', 'port': 'core/port', 'port-binders': 'core/port', 'gfx-host': 'gfx-host', 'sys-host': 'sys-host',
          'audio-host': 'audio-host', 'audio-host-core': 'audio-host', 'input-host': 'input-host', 'net-host': 'net-host',
          'shared': 'shared', 'guest-lifter': 'guest-lifter'}
LIB_PREFIX = re.compile(r'^(syshost__?|gfxhost__?|inputhost__?|audiohost__?|nxrt__?|nxglue__?|guestlifter__?|gl__)')
STAGE_A = re.compile(r'^(gfxhost_stage_a_|GfxhostStageA|GFXHOST_SA_)')
# a port's own prefix (a short lowercase prefix): stripped once when the remainder is long enough to be a real name
PORT_PREFIX = re.compile(r'^[a-z]{2,8}_(?=[a-z0-9_]{8,}$)')
COMMON = {'init_once', 'shutdown', 'log_line', 'clamp_int', 'read_file', 'write_file', 'file_size', 'now_ns', 'now_ms'}
SRC_EXT = ('.c', '.cc', '.cpp', '.h', '.hpp', '.inc', '.m', '.mm')  # (.mm: a copied UI stack named .mm was plain C++ and went unseen, 11-21)
# port tree parts that are not port code: lifted output, build dirs, vendored third-party code (the vendored lifter is
# kept: it is a library copy), the port's tests and tools
PORT_SKIP = re.compile(r'(^|/)(generated[^/]*|build[^/]*|cache[^/]*|tests?|tools|docs|examples)/|'
                       r'(^|/)third_party/(?!guest-lifter/)')
# the port template pair (runtime/gfxhost/<px>_host.c / <px>_window.c) implements gfx-host's host callbacks: port code by
# contract, never a copy (the same exception as modules/gfx-host/tools/stage_a_guard.sh)
PORT_TEMPLATE = re.compile(r'(^|/)runtime/gfxhost/[a-z0-9]+_(host|window)\.c$')
# Retired code every port must lose (the ratchet: rows of ports that still hold it are in the allowlist and only
# leave; a port that is clean fails make check if it comes back). Owner 11-21: romfs.bin is dropped everywhere; the
# game's RomFS is sys-host's virtual image over the extracted romfs/ folder (syshost_romfs.h), so no port writes,
# reads or locates files in a RomFS image file. (kind: path = file glob, func = defined name glob, call = a call or
# option text regex in port source; name, library twin, note)
RETIRED = [
    ('path', '*romfs_build.[ch]', 'sys-host', 'RomFS image writer (romfs.bin)'),
    ('path', '*romfs_read.[ch]', 'sys-host', 'RomFS image reader (romfs.bin)'),
    ('func', 'romfs_build', 'sys-host', 'RomFS image writer (romfs.bin)'),
    ('func', 'romfs_locate', 'sys-host', 'file lookup inside romfs.bin'),
    ('call', r'\bromfs_(build|locate)\s*\(|--build-romfs', 'sys-host', 'builds romfs.bin'),
]
# modules/guest-lifter/tools stays in (s2l-t3b move): the lifter's build tools (tools/gamebuild) are library code ports copy
LIB_SKIP = re.compile(r'(^|/)(tests?|examples|third_party|docs)/|^modules/(?!guest-lifter/)[^/]+/tools/|^core/tools/|^core/rt/tools/')
SERVICE_RE = re.compile(r'\b(?:NXRT_)?SERVICE\s*\(\s*"([^"]+)"')
LIB_SERVICE_RES = [re.compile(r'strcmp\s*\(\s*name\s*,\s*"([^"]+)"\s*\)'),
                   re.compile(r'\{\s*"([a-z][a-z0-9:-]*)"\s*,\s*[A-Z][A-Z0-9_]*_OBJ_[A-Z0-9_]+\s*\}')]
DENY_FILE = '.nxglue-deleted.tsv'
DENY_TABLE = None   # --deny-table: one table for every tree (else deny_file(tree))


def deny_file(tree):
    """The deny table of a port tree: --deny-table if given; ports/deny.tsv for a tree directly under a ports/ folder
    that holds one (the monorepo: one table for all ports); else the tree's own .nxglue-deleted.tsv."""
    if DENY_TABLE:
        return DENY_TABLE
    t = os.path.abspath(tree)
    up = os.path.dirname(t)
    if os.path.basename(up) == 'ports' and os.path.isfile(os.path.join(up, 'deny.tsv')):
        return os.path.join(up, 'deny.tsv')
    return os.path.join(t, DENY_FILE)
# runtime layer: log tags -> the service they belong to
SERVICE_TAGS = {
    'audio': 'audio audren audout hwopus audiohost',
    'input': 'input inputhost hid npad pad',
    'platform': 'plat pcore paths display',
    'fs/romfs': 'fs romfs',
    'saves': 'save savebak saves sysdata',
    'settings': 'settings config',
    'hud/menu': 'hud perf overlay menu',
}
TAG_SERVICE = {t: s for s, ts in SERVICE_TAGS.items() for t in ts.split()}
BANNERS = {'sys-host': r'^\[syshost\] sys-host \S+ abi', 'input-host': r'^\[inputhost\] input-host \S+ abi',
           'gfx-host': r'^\[gfx-host\] \d', 'core/rt': r'^\[nxrt\] ', 'audio-host': r'^\[audout\] opened|^\[audio\] audren thread'}

KEYWORDS = set('''auto break case char const continue default do double else enum extern float for goto if inline int long
register restrict return short signed sizeof static struct switch typedef union unsigned void volatile while bool true false
NULL nullptr class namespace template typename public private protected virtual override new delete this operator using
try catch throw constexpr noexcept static_cast reinterpret_cast const_cast dynamic_cast _Bool _Atomic uint8_t uint16_t
uint32_t uint64_t int8_t int16_t int32_t int64_t size_t uintptr_t intptr_t ssize_t'''.split())
NOT_FUNC = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'catch', 'defined', '__attribute__', 'alignas', 'decltype'}
TOK = re.compile(r'''
    (?P<ws>\s+) | (?P<com>//[^\n]*|/\*.*?\*/) | (?P<pp>^[ \t]*\#(?:\\\n|[^\n])*) |
    (?P<str>"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*') | (?P<id>[A-Za-z_][A-Za-z0-9_]*) |
    (?P<num>\.?[0-9](?:[eEpP][+-]|[A-Za-z0-9_.])*) | (?P<op>::|->|\+\+|--|<<=|>>=|[<>=!+\-*/%&|^]=|&&|\|\||<<|>>|\S)''',
    re.S | re.M | re.X)


def tokenize(text):
    """[(kind, text, line)] without comments, whitespace and preprocessor lines."""
    out, line = [], 1
    for m in TOK.finditer(text):
        k = m.lastgroup
        if k not in ('ws', 'com', 'pp'):
            out.append((k, m.group(), line))
        line += m.group().count('\n')
    return out


def functions(text, heads=False):
    """Function definitions: [(name, line, end_line, body_tokens)], body = tokens between the outer braces.
    heads=True adds a 5th field: True when the definition is a file-local `static` at file scope."""
    toks = tokenize(text)
    out, stack, i, n = [], [], 0, len(toks)   # stack of block kinds: 'f' function, 'o' other (struct/ns/init)
    while i < n:
        k, t, ln = toks[i]
        if t == '{':
            kind = 'o'
            if 'f' not in stack and i > 0:
                j = i - 1
                while j >= 0 and toks[j][1] in ('const', 'noexcept', 'override', 'final', 'volatile'):
                    j -= 1
                if j >= 0 and toks[j][1] == ')':
                    depth, p = 0, j
                    while p >= 0:
                        if toks[p][1] == ')':
                            depth += 1
                        elif toks[p][1] == '(':
                            depth -= 1
                            if depth == 0:
                                break
                        p -= 1
                    if p > 0 and toks[p - 1][0] == 'id' and toks[p - 1][1] not in NOT_FUNC:
                        name = toks[p - 1][1]
                        if p > 2 and toks[p - 2][1] == '::' and toks[p - 3][0] == 'id':
                            name = toks[p - 3][1] + '::' + name
                        if name in ('SERVICE', 'NXRT_SERVICE') and toks[p + 1][0] == 'str':
                            name = 'SERVICE(%s)' % toks[p + 1][1]
                        kind = 'f'
                        # find the matching close brace
                        d, q = 0, i
                        while q < n:
                            if toks[q][1] == '{':
                                d += 1
                            elif toks[q][1] == '}':
                                d -= 1
                                if d == 0:
                                    break
                            q += 1
                        f = (name, toks[p - 1][2], toks[min(q, n - 1)][2], toks[i + 1:q])
                        if heads:   # declaration head: back from the name to the previous ; { } (file scope only)
                            h = p - 2
                            while h >= 0 and toks[h][1] not in (';', '{', '}'):
                                h -= 1
                            f += (not stack and any(t[1] == 'static' for t in toks[h + 1:p - 1]),)
                        out.append(f)
                        i = q + 1
                        continue
            stack.append(kind)
        elif t == '}':
            if stack:
                stack.pop()
        i += 1
    return out


def norm(body):
    return [t if (k == 'op' or t in KEYWORDS) else {'id': 'I', 'num': 'N', 'str': 'S'}[k] for k, t, _ in body]


def shingles(seq, k=10):
    return {hash(tuple(seq[i:i + k])) for i in range(max(0, len(seq) - k + 1))}


def body_hash(body):
    return hashlib.sha256(' '.join(norm(body)).encode()).hexdigest()[:16]


def git(tree, *args):
    return subprocess.run(['git', '-C', tree] + list(args), capture_output=True, text=True).stdout


def read_tree(tree, ref, skip):
    """{path: text} for the C/C++ files of a git tree at ref (ref '-' or HEAD-equal and clean: the work tree)."""
    files = {}
    head = git(tree, 'rev-parse', 'HEAD').strip()
    want = git(tree, 'rev-parse', ref).strip() if ref not in ('-', '') else head
    dirty = git(tree, 'status', '--porcelain', '--untracked-files=no').strip()
    if want and (want != head or dirty) and ref not in ('-', ''):
        data = subprocess.run(['git', '-C', tree, 'archive', want], capture_output=True).stdout
        with tarfile.open(fileobj=io.BytesIO(data)) as tf:
            for m in tf.getmembers():
                if m.isfile() and m.name.endswith(SRC_EXT) and not skip.search(m.name):
                    files[m.name] = tf.extractfile(m).read().decode('utf-8', 'replace')
        return files, want[:10]
    for p in git(tree, 'ls-files').split('\n'):
        if p.endswith(SRC_EXT) and not skip.search(p) and os.path.isfile(os.path.join(tree, p)):
            files[p] = open(os.path.join(tree, p), encoding='utf-8', errors='replace').read()
    return files, (head[:10] + ('+dirty' if dirty else ''))


# ---- the library index -------------------------------------------------------------------------------------------
def layer_rows():
    rows = []
    for l in open(os.path.join(ROOT, 'tools/layers.tsv')):
        if l.startswith('#') or l.startswith('layer\t') or not l.strip():
            continue
        f = l.rstrip('\n').split('\t')
        if f[0] in LIBS:
            rows.append((f[0], f[1].split()))
    return rows


def module_of(path, rows):
    best, bl = None, -1
    for name, paths in rows:
        for q in paths:
            if (path == q or path.startswith(q.rstrip('/') + '/')) and len(q) > bl:
                best, bl = name, len(q)
    return MODULE.get(best) if best else None


class LibIndex:
    def __init__(self):
        rows = layer_rows()
        self.funcs = []            # (module, path, name, line, ntok, norm-shingles, raw-shingles, hash)
        self.by_name = defaultdict(list)
        self.by_stripped = defaultdict(list)
        self.services = defaultdict(set)    # service name -> modules
        self.formats = []          # (tag, regex, module)
        src, _ = read_tree(ROOT, '-', LIB_SKIP)
        for p, text in src.items():
            mod = module_of(p, rows)
            if not mod:
                continue
            for rx in LIB_SERVICE_RES:
                for s in rx.findall(text):
                    if ':' in s or s in ('hid', 'irs', 'hwopus', 'csrng', 'lm', 'apm', 'pctl', 'set', 'acc'):
                        self.services[s].add(mod)
            self.formats += [(t, r, mod) for t, r in formats_of(text)]
            for name, ln, _, body in functions(text):
                nt = norm(body)
                fid = len(self.funcs)
                self.funcs.append((mod, p, name, ln, len(nt), shingles(nt), shingles([t for _, t, _ in body]),
                                   body_hash(body)))
                self.by_name[name].append(fid)
                s = LIB_PREFIX.sub('', name)
                if s != name and len(s) >= 6:
                    self.by_stripped[s].append(fid)
        self.inv = defaultdict(list)
        for fid, f in enumerate(self.funcs):
            for sh in f[5]:
                self.inv[sh].append(fid)
        # vendored-by-contract files (modules/*/tools/vendored.sha256 "canonical" rows): ports carry byte-identical
        # copies on purpose; a copy whose bytes differ is drift
        self.vendored = {}
        for vf in glob.glob(os.path.join(ROOT, 'modules/*/tools/vendored.sha256')):
            mdir = os.path.relpath(os.path.dirname(os.path.dirname(vf)), ROOT)
            for l in open(vf):
                f = l.split()
                if len(f) >= 3 and f[2] == 'canonical':
                    self.vendored[mdir + '/' + f[1]] = f[0]
        self.hashes = defaultdict(list)
        for fid, f in enumerate(self.funcs):
            self.hashes[f[7]].append(fid)


FMT_CONV = re.compile(r'%[-+ #0]*(\*|\d+)?(\.(\*|\d+))?(hh|h|ll|l|z|j|t|L)?[diouxXeEfgGcspa%]|%"\s*PRI[a-zA-Z0-9]+\s*"')


def formats_of(text):
    """("[tag] ..." format strings): [(tag, compiled regex anchored at line start)]."""
    out = []
    for m in re.finditer(r'"(\[[a-z][a-z0-9_-]*\][^"\\]*(?:\\.[^"\\]*)*)"(?:\s*"[^"]*")*', text):
        s = m.group(0)
        s = re.sub(r'"\s*"', '', s)[1:-1]
        s = s.split('\\n')[0]
        tag = s[1:s.index(']')]
        pos, rx = 0, ''
        for c in FMT_CONV.finditer(s):
            rx += re.escape(s[pos:c.start()]) + ('%' if c.group() == '%%' else '.*?')
            pos = c.end()
        rx += re.escape(s[pos:])
        fixed = len(re.sub(r'\\.|\.\*\?', '', rx))
        if fixed >= len(tag) + 6:        # enough fixed text to identify the line
            out.append((tag, re.compile('^' + rx)))
    return out


# ---- one port ----------------------------------------------------------------------------------------------------
def port_functions(files):
    out = []
    for p, text in files.items():
        for name, ln, end, body in functions(text):
            out.append((p, name, ln, end, body))
    return out


def layer_services(files, lib):
    rows = []
    for p, text in files.items():
        for m in SERVICE_RE.finditer(text):
            s = m.group(1)
            if s in lib.services:
                ln = text.count('\n', 0, m.start()) + 1
                fwd = re.search(r'\b(syshost_service_|syshost_object_|audiohost_service|nxrt_bridge_)', text)
                rows.append({'layer': 'services', 'file': '%s:%d' % (p, ln), 'name': s,
                             'lib': '/'.join(sorted(lib.services[s])), 'kind': 'binding (forwards to the library)' if fwd else 'copy',
                             'called': 'yes (port table is looked up first)'})
    return rows


def layer_clones(pfuncs, lib, min_tok, min_j):
    rows, per_file = [], defaultdict(lambda: defaultdict(lambda: [0, 0]))
    for p, name, ln, end, body in pfuncs:
        nt = norm(body)
        if len(nt) < min_tok or PORT_TEMPLATE.search(p):
            continue
        sh = shingles(nt)
        cnt = defaultdict(int)
        for s in sh:
            fl = lib.inv.get(s)
            if fl and len(fl) <= 40:
                for fid in fl:
                    cnt[fid] += 1
        best = None
        for fid, c in cnt.items():
            f = lib.funcs[fid]
            j = c / float(len(sh | f[5])) if (sh or f[5]) else 0
            if j >= min_j and (best is None or j > best[0]):
                best = (j, fid)
        if best:
            j, fid = best
            f = lib.funcs[fid]
            rawj = len(shingles([t for _, t, _ in body]) & f[6]) / float(max(1, len(shingles([t for _, t, _ in body]) | f[6])))
            rows.append({'layer': 'clones', 'file': '%s:%d' % (p, ln), 'name': name, 'lib': '%s %s:%d %s' % (f[0], f[1], f[3], f[2]),
                         'j': round(j, 2), 'rawj': round(rawj, 2), 'ntok': len(nt), 'kind': 'copy' if rawj >= 0.4 else 'renamed'})
            per_file[p][(f[0], f[1])][0] += 1
            per_file[p][(f[0], f[1])][1] += len(nt)
    files = []
    for p, d in per_file.items():
        for (mod, lp), (k, ntok) in d.items():
            if k >= 2 or ntok >= 200:
                files.append({'port_file': p, 'lib_module': mod, 'lib_file': lp, 'funcs': k, 'tokens': ntok})
    files.sort(key=lambda r: -r['tokens'])
    return rows, files


def enrich_clone_files(cfiles, clones, pfuncs, lib, tree, ref, files=None):
    lib_names = defaultdict(set)
    for f in lib.funcs:
        lib_names[f[1]].add(f[2])
    matched = defaultdict(set)
    for c in clones:
        matched[c['file'].split(':')[0]].add(c['name'])
    byfile = defaultdict(list)
    for p, name, ln, end, body in pfuncs:
        if len(body) >= 20:
            byfile[p].append(name)
    r = ref if ref not in ('-', '') else 'HEAD'
    for c in cfiles:
        names = lib_names.get(c['lib_file'], set())
        po = [n for n in byfile.get(c['port_file'], []) if n not in matched[c['port_file']] and LIB_PREFIX.sub('', n) not in names
              and n not in names and not n.startswith('SERVICE(')]
        v = lib.vendored.get(c['lib_file'])
        if v:
            ph = hashlib.sha256((files or {}).get(c['port_file'], '').encode()).hexdigest()
            c['vendored'] = 'vendored, identical' if ph == v else 'vendored, DRIFTED'
        else:
            c['vendored'] = '-'
        c['port_only'] = len(po)
        c['port_only_ex'] = po[:6]
        c['port_date'] = git(tree, 'log', '-1', '--format=%cs', r, '--', c['port_file']).strip() or '?'
        c['lib_date'] = git(ROOT, 'log', '-1', '--format=%cs', 'HEAD', '--', c['lib_file']).strip() or '?'


def newest_exe(build_glob):
    best = None
    for d in [d for g in build_glob.split() for d in glob.glob(os.path.expandvars(os.path.expanduser(g)))]:
        if not os.path.isdir(d):
            continue
        for f in os.listdir(d):
            fp = os.path.join(d, f)
            if not os.path.isfile(fp) or not os.access(fp, os.X_OK) or f.endswith(('.so', '.sh', '.py')):
                continue
            with open(fp, 'rb') as fh:
                h = fh.read(20)
            if h[:4] == b'\x7fELF' and h[16] in (2, 3) and h[18] == 62:   # ET_EXEC/ET_DYN, x86-64
                try:
                    if h[16] == 3 and 'INTERP' not in subprocess.run(['readelf', '-lW', fp], capture_output=True, text=True).stdout:
                        continue
                except OSError:
                    continue
                m = os.path.getmtime(fp)
                if best is None or m > best[0]:
                    best = (m, fp)
    return best[1] if best else None


def build_info(exe):
    p = os.path.join(os.path.dirname(exe), 'build-info.txt')
    if os.path.isfile(p):
        for l in open(p):
            if l.startswith('port '):
                return l.split()[1] + (' dirty' if 'dirty=0' not in l and 'dirty' in l else '')
    return '?'


def cu_source(obj):
    out = subprocess.run(['readelf', '--debug-dump=info', '--dwarf-depth=1', obj], capture_output=True, text=True).stdout
    name = comp = None
    for l in out.split('\n'):
        if 'DW_AT_name' in l and name is None:
            name = re.sub(r'^.*?:\s*(\([^)]*\):\s*)?', '', l, count=1).strip()
        elif 'DW_AT_comp_dir' in l and comp is None:
            comp = re.sub(r'^.*?:\s*(\([^)]*\):\s*)?', '', l, count=1).strip()
        if name and comp:
            break
    if not name:
        return None
    return os.path.normpath(name if name.startswith('/') else os.path.join(comp or '', name))


LIB_MARK = re.compile(r'/(modules/(nvn|hos|input|audio|net)-host|core/rt|core/port|core/src|modules/guest-lifter)/')


def port_rel(src, files):
    """The port-tree path of a compile unit (builds run from synced copies of the tree), or None."""
    if LIB_MARK.search(src):
        return None
    parts = src.strip('/').split('/')
    for i in range(len(parts)):
        rel = '/'.join(parts[i:])
        if rel in files:
            return rel
    return None


def callgraph(exe):
    """(funcs {addr: name}, edges {name: set(name)}, roots set(name)) of an x86-64 ELF."""
    p = subprocess.Popen(['objdump', '-d', '--no-show-raw-insn', exe], stdout=subprocess.PIPE, text=True, errors='replace')
    hdr = re.compile(r'^([0-9a-f]+) <([^>]+)>:$')
    ref = re.compile(r'<([^>+]+)(?:\+0x[0-9a-f]+)?>')
    edges, cur, addrs = defaultdict(set), None, {}
    for l in p.stdout:
        if l[:1] in '0123456789abcdef' and l.rstrip().endswith('>:'):
            m = hdr.match(l.rstrip())
            if m:
                cur = m.group(2)
                addrs[int(m.group(1), 16)] = cur
                continue
        if cur and '<' in l:
            for t in ref.findall(l):
                if t != cur and '@plt' not in t:
                    edges[cur].add(t)
    p.wait()
    roots = {'main', '_start', '_init', '_fini'}
    rel = subprocess.run(['readelf', '-rW', exe], capture_output=True, text=True).stdout
    for l in rel.split('\n'):
        f = l.split()
        if len(f) >= 4 and 'RELATIVE' in f[2]:
            try:
                a = int(f[-1], 16)
            except ValueError:
                continue
            if a in addrs:
                roots.add(addrs[a])
        elif len(f) >= 5 and ('R_X86_64_64' in f[2] or 'GLOB_DAT' in f[2] or 'JUMP_SLOT' in f[2]):
            roots.add(f[4].split('@')[0])
    # the game libraries next to the exe call into it through its exports: their undefined symbols are roots (the
    # exe's own export list is not: ports link with -rdynamic, which exports every global)
    for so in glob.glob(os.path.join(os.path.dirname(exe), '*.so')):
        for l in subprocess.run(['nm', '-D', '--undefined-only', so], capture_output=True, text=True).stdout.split('\n'):
            f = l.split()
            if f:
                roots.add(f[-1].split('@')[0])
    return addrs, edges, roots


def cached_reach(exe):
    """(reached names, all function names) of an exe, cached by path + mtime + size (objdump is the slow part)."""
    cache = os.path.expanduser('~/.cache/nxglue-dup')
    os.makedirs(cache, exist_ok=True)
    st = os.stat(exe)
    key = hashlib.sha256(('%s %d %d' % (os.path.realpath(exe), st.st_mtime_ns, st.st_size)).encode()).hexdigest()[:20]
    cf = os.path.join(cache, 'cg-%s.json' % key)
    if os.path.isfile(cf):
        d = json.load(open(cf))
        return set(d['seen']), set(d['names'])
    addrs, edges, roots = callgraph(exe)
    seen = reach(edges, roots)
    names = set(addrs.values())
    json.dump({'seen': sorted(seen), 'names': sorted(names)}, open(cf, 'w'))
    return seen, names


def reach(edges, roots):
    seen, todo = set(), [r for r in roots]
    while todo:
        x = todo.pop()
        if x in seen:
            continue
        seen.add(x)
        todo.extend(edges.get(x, ()))
    return seen


def layer_symbols(exe, tree, lib, files):
    """Port-object functions in the exe that share a name with a library function."""
    bdir = os.path.dirname(exe)
    port_objs = []
    for dp, dn, fn in os.walk(bdir):
        for f in fn:
            if f.endswith('.o'):
                o = os.path.join(dp, f)
                src = cu_source(o)
                rel = port_rel(src, files) if src else None
                if rel and not PORT_SKIP.search(rel):
                    port_objs.append((o, rel))
    port_def, port_bind = {}, {}     # symbol -> port source, nm type (T strong, t static, W weak)
    for o, rel in port_objs:
        for l in subprocess.run(['nm', '--defined-only', o], capture_output=True, text=True).stdout.split('\n'):
            f = l.split()
            if len(f) == 3 and f[1] in 'TtWw':
                port_def.setdefault(f[2], rel)
                port_bind.setdefault(f[2], f[1])
    archives = lib_archives(bdir)
    lib_bind = {}
    for ar in archives:
        for l in subprocess.run(['nm', '--defined-only', ar], capture_output=True, text=True).stdout.split('\n'):
            f = l.split()
            if len(f) == 3 and f[1] in 'TtWw':
                lib_bind.setdefault(f[2], f[1])
    muldef = whole_archive_link([o for o, _ in port_objs], archives, port_def)
    exe_def = set()
    for l in subprocess.run(['nm', '--defined-only', exe], capture_output=True, text=True).stdout.split('\n'):
        f = l.split()
        if len(f) == 3 and f[1] in 'TtWw':
            exe_def.add(f[2])
    # names the port source itself defines: a library header's inline function (core/rt/binders, ...) compiled into a
    # port object is the library's code by design, not a copy
    src_names, src_calls = set(), defaultdict(set)
    for p, text in files.items():
        for name, _, _, body in functions(text):
            src_names.add(name.split('::')[-1])
            src_calls[name.split('::')[-1]].update(t[1] for t in body if t[0] == 'id')
    lib_hdr = {lib.funcs[fid][2] for fids in lib.by_name.values() for fid in fids
               if lib.funcs[fid][1].endswith(('.h', '.hpp', '.inc'))}
    cands = []
    for sym, rel in port_def.items():
        base = sym.split('.')[0]          # foo.constprop.0 / foo.part.1 -> foo
        def not_inline(hs):   # (a symbol the port source does not define, matching a library header's function:
            if base in src_names:   #  the header's inline compiled into a port object, under any of the name rules)
                return hs
            return [(h, fid) for h, fid in hs if not lib.funcs[fid][1].endswith(('.h', '.hpp', '.inc'))]
        if base in lib_hdr and base not in src_names:
            continue   # (defined by a library header the port includes, e.g. core/rt's binder shims: the library's code)
        hits = not_inline([('exact', fid) for fid in lib.by_name.get(base, [])])
        if hits and (len(base) < 8 or base in COMMON):
            hits = []
        if not hits:
            hits = not_inline([('stripped', fid) for fid in lib.by_stripped.get(base, [])])
        if not hits and PORT_PREFIX.match(base):
            hits = not_inline([('both prefixes stripped', fid) for fid in lib.by_stripped.get(PORT_PREFIX.sub('', base), [])])
        # a renamed match whose port body calls that very library function is a caller (a wrapper that fills in a
        # config and calls syshost_plat_init, say), not a copy
        hits = [(h, fid) for h, fid in hits if h == 'exact' or lib.funcs[fid][2] not in src_calls.get(base, ())]
        if not hits and STAGE_A.match(base):
            hits = [('stage-A name', None)]
        if hits and sym in exe_def and not PORT_TEMPLATE.search(rel):
            cands.append((sym, rel, hits))
    if not cands:
        return [], sorted({rel for _, rel in port_objs})
    seen, names = cached_reach(exe)
    rows = []
    for sym, rel, hits in sorted(cands):
        how, fid = hits[0]
        if fid is None:
            libdesc, twin = 'stage-A (retired)', None
        else:
            f = lib.funcs[fid]
            libdesc, twin = '%s %s:%d %s' % (f[0], f[1], f[3], f[2]), f[2]
        if how == 'exact':
            twin_state = ('same symbol in a linked library archive' if (twin or sym) in lib_bind
                          else 'library code not in any linked archive')
        elif twin:
            twin_state = ('linked, reached' if twin in seen else 'linked, not reached') if twin in names else 'not linked'
        else:
            twin_state = '-'
        pb, lb = port_bind.get(sym, '?'), lib_bind.get(twin or sym, '-')
        if how != 'exact':
            mech = 'renamed copy (different prefix)'
        elif pb == 't' or lb == 't':
            mech = 'static copy (file-local, same name)' if pb == 't' else 'port global, library static (no clash)'
        elif pb in 'Ww' or lb in 'Ww':
            mech = 'weak override (%s)' % ('port weak' if pb in 'Ww' else 'library weak, port strong wins')
        elif (twin or sym) not in lib_bind:
            mech = 'port compiles its own copy (library twin not in the linked archives)'
        elif sym in muldef:
            mech = 'archive shadowing (strong global; --whole-archive: multiple definition)'
        else:
            mech = 'archive shadowing (strong global, library member not pulled)'
        rows.append({'layer': 'symbols', 'file': rel, 'name': sym, 'lib': libdesc, 'match': how,
                     'called': 'yes' if sym in seen else 'no', 'twin': twin_state, 'mechanism': mech,
                     'port_bind': pb, 'lib_bind': lb})
    # whole-archive clashes the name layer did not see (no library source match: e.g. a generated name)
    known = {r['name'] for r in rows}
    for sym, (po, lo) in sorted(muldef.items()):
        if sym not in known:
            rows.append({'layer': 'symbols', 'file': port_def.get(sym, po), 'name': sym, 'lib': lo, 'match': 'link clash',
                         'called': 'yes' if sym in seen else 'no', 'twin': 'whole-archive clash',
                         'mechanism': 'archive shadowing (strong global; --whole-archive: multiple definition)',
                         'port_bind': port_bind.get(sym, '?'), 'lib_bind': lib_bind.get(sym, '?')})
    return rows, sorted({rel for _, rel in port_objs})


LIB_AR = re.compile(r'^lib(gfxhost|syshost|audiohost|inputhost|nxglue|nethost)[a-z0-9_]*\.a$')


def lib_archives(bdir):
    out = []
    for dp, dn, fn in os.walk(bdir):
        for f in fn:
            fp = os.path.join(dp, f)
            if LIB_AR.match(f) and os.path.getsize(fp) > 1024:   # a tiny .a is a linker script / thin wrapper
                out.append(fp)
    return sorted(out)


def whole_archive_link(objs, archives, port_def):
    """The CHECK link: the port's own objects + every library archive under --whole-archive (ld -r, nothing kept).
    Every strong global defined both by the port and by a library member is then a "multiple definition" error,
    where the normal link only pulls the members it needs and the port's copy silently wins. {sym: (port obj, lib)}"""
    if not objs or not archives:
        return {}
    cache = os.path.expanduser('~/.cache/nxglue-dup')
    os.makedirs(cache, exist_ok=True)
    out = os.path.join(cache, 'wa-%d.o' % os.getpid())
    rsp = os.path.join(cache, 'wa-%d.rsp' % os.getpid())
    with open(rsp, 'w') as fh:
        fh.write('\n'.join(objs + ['--whole-archive'] + archives + ['--no-whole-archive']) + '\n')
    r = subprocess.run(['ld', '-r', '-o', out, '@' + rsp], capture_output=True, text=True)
    for f in (out, rsp):
        if os.path.exists(f):
            os.remove(f)
    pobjs = sorted(objs, key=len, reverse=True)
    res, cur = {}, ''
    side = lambda t: next((o for o in pobjs if t.startswith(o)), None)
    for l in r.stderr.split('\n'):
        m = re.match(r"^(?:\S*ld(?:\.bfd)?: )?(.+?): in function", l)
        if m:
            cur = m.group(1)
            continue
        m = re.search(r"multiple definition of [`'](.+?)'; (.+?): first defined here", l)
        if not m:
            continue
        sym, first = m.group(1), m.group(2)
        pf, pc = side(first), side(cur)
        if bool(pf) != bool(pc):
            other = cur if pf else first
            res[sym] = (pf or pc, os.path.basename(other.split(':')[0]))
    return res


def layer_runtime(logf, lib, files):
    pfmt = []
    for p, text in files.items():
        pfmt += formats_of(text)
    lib_by_tag, port_by_tag = defaultdict(list), defaultdict(list)
    for t, r, m in lib.formats:
        lib_by_tag[t].append((r, m))
    for t, r in pfmt:
        port_by_tag[t].append(r)
    svc = defaultdict(lambda: {'lib': defaultdict(int), 'port': 0, 'both': 0, 'unknown': 0, 'port_ex': ''})
    banners = {}
    tagline = re.compile(r'^\[([a-z][a-z0-9_-]*)\]')
    with open(logf, errors='replace') as fh:
        for n, l in enumerate(fh):
            if n > 200000:
                break
            l = l.rstrip('\n')
            for mod, rx in BANNERS.items():
                if mod not in banners and re.search(rx, l):
                    banners[mod] = l[:100]
            m = tagline.match(l)
            if not m or m.group(1) not in TAG_SERVICE:
                continue
            s = svc[TAG_SERVICE[m.group(1)]]
            lm = [mod for r, mod in lib_by_tag.get(m.group(1), []) if r.match(l)]
            pm = any(r.match(l) for r in port_by_tag.get(m.group(1), []))
            if lm and pm:
                s['both'] += 1
            elif lm:
                s['lib'][lm[0]] += 1
            elif pm:
                s['port'] += 1
                if not s['port_ex']:
                    s['port_ex'] = l[:110]
            else:
                s['unknown'] += 1
    out = {}
    for name in SERVICE_TAGS:
        s = svc.get(name)
        if not s:
            out[name] = {'served': 'no lines'}
            continue
        libs = dict(s['lib'])
        if libs and not s['port']:
            served = '+'.join(sorted(libs))
        elif s['port'] and not libs:
            served = 'PORT'
        elif s['port'] and libs:
            served = 'PORT + ' + '+'.join(sorted(libs))
        else:
            served = 'unclear'
        out[name] = {'served': served, 'lib_lines': libs, 'port_lines': s['port'], 'both': s['both'],
                     'unknown': s['unknown'], 'port_example': s['port_ex']}
    return out, banners


# ---- the deny layer ----------------------------------------------------------------------------------------------
def deny_rows(tree):
    p = deny_file(tree)
    if not os.path.isfile(p):
        return []
    out = []
    for l in open(p, encoding='utf-8'):
        if l.startswith('#') or not l.strip():
            continue
        f = l.rstrip('\n').split('\t')
        if len(f) >= 2:
            out.append(f + ['-'] * (6 - len(f)))
    return out


# Port-owned launchers (owner 12-07 launcher template): a port whose nxglue.profile has a [launcher] table gets every
# launcher from the library (tools/launcher/gen-launcher.sh + port-launcher.sh.in in the SDK bundle; the package's AppRun,
# .desktop and icon at make app-stage). A hand-written launcher, AppRun, .desktop file or PortMaster-style port script
# back in such a tree is a deny hit, with no allowlist. Ports without the table (not yet moved, port waves) are not checked.
LAUNCHER_DENY = ['AppRun', '*/AppRun', '*.desktop', '*launcher*.sh', '*/launcher/*', 'ports/*.sh', 'port.json', '*/port.json',
                 'gameinfo.xml', '*/gameinfo.xml', '*/portenv.sh']
LAUNCHER_TABLE = re.compile(r'^[ \t]*\[launcher\][ \t]*(#.*)?$', re.M)


def launcher_table(tree):
    p = os.path.join(tree, 'nxglue.profile')
    return os.path.isfile(p) and bool(LAUNCHER_TABLE.search(open(p, encoding='utf-8', errors='replace').read()))


def launcher_rows(tree):
    if not launcher_table(tree):
        return []
    return [['path', pat, 'launcher', '2026-12-07', 'port-owned launcher: the [launcher] table + the library template '
             '(tools/launcher/gen-launcher.sh, make app-stage) make it'] for pat in LAUNCHER_DENY]


def layer_deny(tree, files, pfuncs):
    rows = deny_rows(tree) + launcher_rows(tree)
    hits = []
    if not rows:
        return hits, 0
    allpaths = set(git(tree, 'ls-files').split('\n')) | set(files)
    names = defaultdict(list)
    hashes = defaultdict(list)
    for p, name, ln, end, body in pfuncs:
        names[name].append('%s:%d' % (p, ln))
        if len(body) >= 30:
            hashes[body_hash(body)].append('%s:%d %s' % (p, ln, name))
    svcs = defaultdict(list)
    for p, text in files.items():
        for m in SERVICE_RE.finditer(text):
            svcs[m.group(1)].append('%s:%d' % (p, text.count('\n', 0, m.start()) + 1))
    for kind, pat, libm, date, note, *_ in rows:
        where = []
        if kind == 'path':
            where = [p for p in allpaths if p and fnmatch.fnmatch(p, pat)]
        elif kind == 'func':
            where = [w for n, ws in names.items() if fnmatch.fnmatchcase(n, pat) for w in ws]
        elif kind == 'service':
            where = svcs.get(pat, [])
        elif kind == 'body':
            where = hashes.get(pat, [])
        elif kind == 'call':   # (a regex over each port file's text: first match per file)
            rx = re.compile(pat)
            for p, text in sorted(files.items()):
                m = rx.search(text)
                if m:
                    where.append('%s:%d' % (p, text.count('\n', 0, m.start()) + 1))
        for w in where:
            hits.append({'layer': 'deny', 'kind': kind, 'pattern': pat, 'where': w, 'lib': libm, 'deleted': date, 'note': note})
    return hits, len(rows)


MACRO_NAME = re.compile(r'^[A-Z][A-Z0-9_]*$')


def record_name(name, local):
    """Whether --record writes a func (name) row for a deleted definition. A name row bans the name in every file of
    the port, so it is kept only for names that identify the copy: not for macro-made definitions (HLE_FUNC(x) {...},
    RT_ON_RESET(...) {...}: the "name" is the macro), not for file-local statics (put32, resolve, scan: the next file
    may use the same helper name for its own code), not for services (service rows) or main. The body row still
    catches any of them coming back."""
    return not (name.startswith('SERVICE(') or name.startswith('main') or MACRO_NAME.match(name) or local)


def record(tree, specs, libm, note):
    p = deny_file(tree)
    new = not os.path.isfile(p)
    have = {(r[0], r[1]) for r in deny_rows(tree)}
    day = time.strftime('%Y-%m-%d')
    out = []
    for spec in specs:
        path, _, only = spec.partition(':')
        fp = os.path.join(tree, path)
        if not os.path.isfile(fp):
            sys.exit('dup_check --record: no file %s (record before deleting)' % fp)
        text = open(fp, encoding='utf-8', errors='replace').read()
        if not only:
            out.append(('path', path))
            for m in SERVICE_RE.finditer(text):
                out.append(('service', m.group(1)))
        for name, ln, end, body, local in functions(text, heads=True):
            if only and name != only:
                continue
            if record_name(name, local):
                out.append(('func', name))
            if len(body) >= 30:
                out.append(('body', body_hash(body)))
    with open(p, 'a', encoding='utf-8') as fh:
        if new:
            fh.write('# %s: port code deleted in a library move. It may not come back: tools/dup_check.py (nxglue) fails\n'
                     '# on any path, function name, service or function body (normalized hash) listed here. Append with\n'
                     '# tools/dup_check.py --record <tree> <file>[:<func>] --lib <module> --note <text>, BEFORE deleting.\n'
                     '# kind\tpattern\tlibrary\tdate\tnote   (kind: path (glob) | func (glob) | service | body | call (regex))\n' % os.path.basename(p))
        k = 0
        for kind, pat in out:
            if (kind, pat) not in have:
                fh.write('%s\t%s\t%s\t%s\t%s\n' % (kind, pat, libm or '-', day, note or '-'))
                have.add((kind, pat)); k += 1
    print('dup_check --record: %d row(s) added to %s' % (k, p))


# ---- driver ------------------------------------------------------------------------------------------------------
def load_ports(path):
    out = []
    if not os.path.isfile(path):
        return out
    for l in open(path):
        if l.startswith('#') or not l.strip():
            continue
        f = l.rstrip('\n').split('\t')
        f += ['-'] * (5 - len(f))
        ex = lambda s: os.path.expandvars(os.path.expanduser(s)) if s != '-' else '-'
        out.append({'port': f[0], 'tree': ex(f[1]), 'ref': f[2], 'build': ex(f[3]), 'log': ex(f[4])})
    return out


def layer_retired(files, pfuncs):
    """Retired code (RETIRED) still in the port: one finding per rule and port file."""
    out, seen = [], set()
    defs = defaultdict(list)
    for p, name, ln, end, body in pfuncs:
        defs[name].append(p)
    for kind, pat, libm, note in RETIRED:
        hits = []
        if kind == 'path':
            hits = [p for p in files if fnmatch.fnmatch(p, pat)]
        elif kind == 'func':
            hits = [p for n, ps in defs.items() if fnmatch.fnmatchcase(n, pat) for p in ps]
        elif kind == 'call':
            rx = re.compile(pat)
            hits = [p for p, t in files.items() if rx.search(t)]
        for p in sorted(set(hits)):
            if (kind, pat, p) not in seen:
                seen.add((kind, pat, p))
                out.append({'layer': 'retired', 'file': p, 'name': '%s %s' % (kind, pat), 'lib': libm, 'note': note})
    return out


def allow_key(port, r):
    return '\t'.join([port, r['layer'], r.get('file', '').split(':')[0], r.get('name', '') if r['layer'] != 'clonefile' else '', r.get('lib', '').split(' ')[0]])


def called_findings(res):
    """The rows the check gates on: called duplicates (services, reached symbols) and cloned files."""
    out = []
    for r in res.get('services', []):
        if r.get('kind') == 'copy' and not r['called'].startswith('no'):
            out.append(r)
    for r in res.get('symbols', []):
        if r['called'] == 'yes' and (r['match'] == 'exact' or r.get('evidence', 'name only') != 'name only'):
            out.append(r)
    out += res.get('retired', [])
    for c in res.get('clone_files', []):
        if c.get('vendored') == 'vendored, identical':
            continue
        out.append({'layer': 'clonefile', 'file': c['port_file'], 'name': '', 'lib': c['lib_module'] + ' ' + c['lib_file']})
    return out


LINK_LEVEL = ('archive shadowing', 'weak override')


def split_name_only(rows):
    """Split off the rows that share only a name with library code: no body clone, the file not a clone, and no
    link-level effect (the port symbol neither shadows a library archive member nor overrides a weak one). Such a
    function is the port's own code under a name the library also uses (a callback, an adapter that calls the library,
    a stub): not a duplicate, so it is not counted or gated; the report lists it as information."""
    keep, info = [], []
    for x in rows:
        if x.get('evidence') == 'name only' and not x.get('mechanism', '').startswith(LINK_LEVEL):
            info.append(x)
        else:
            keep.append(x)
    return keep, info


def run_port(pt, lib, layers, a):
    res = {'port': pt['port'], 'tree': pt['tree']}
    if not os.path.isdir(pt['tree']):
        res['error'] = 'no tree'
        return res
    files, rev = read_tree(pt['tree'], pt['ref'], PORT_SKIP)
    res['rev'] = rev
    res['nfiles'] = len(files)
    pf = port_functions(files)
    res['nfuncs'] = len(pf)
    if 'services' in layers:
        res['services'] = layer_services(files, lib)
    if 'clones' in layers:
        res['clones'], res['clone_files'] = layer_clones(pf, lib, a.min_tok, a.clone_j)
        enrich_clone_files(res['clone_files'], res['clones'], pf, lib, pt['tree'], pt['ref'], files)
    cloned = {(c['file'].split(':')[0], c['name']) for c in res.get('clones', [])}
    cfiles = {c['port_file'] for c in res.get('clone_files', [])}
    if 'symbols' in layers and pt['build'] != '-':
        exe = newest_exe(pt['build'])
        if exe:
            res['exe'] = exe
            res['exe_rev'] = build_info(exe)
            res['symbols'], built = layer_symbols(exe, pt['tree'], lib, files)
            res['port_objs'] = len(built)
            res['built_files'] = built
            for x in res.get('services', []):
                if x['file'].split(':')[0] not in built:
                    x['called'] = 'no (file not in the x86 build)'
            for x in res['symbols']:
                x['evidence'] = ('name + body clone' if (x['file'], x['name'].split('.')[0]) in cloned else
                                 'name, file is a clone' if x['file'] in cfiles else 'name only')
            res['symbols'], res['name_only'] = split_name_only(res['symbols'])
        else:
            res['exe'] = None
    if 'runtime' in layers and pt['log'] != '-':
        logs = sorted(glob.glob(pt['log']), key=os.path.getmtime)
        if logs:
            res['log'] = logs[-1]
            res['runtime'], res['banners'] = layer_runtime(logs[-1], lib, files)
    if 'deny' in layers:
        res['deny'], res['deny_rows'] = layer_deny(pt['tree'], files, pf)
    if 'retired' in layers:
        res['retired'] = layer_retired(files, pf)
    return res


def md_report(results, path):
    L = ['# dup_check report (%s)' % time.strftime('%Y-%m-%d %H:%M'), '']
    L.append('| port | rev | exe rev | services dup | symbols dup (called) | clone files | runtime: served by PORT | deny hits |')
    L.append('|---|---|---|---|---|---|---|---|')
    for r in results:
        if r.get('error'):
            L.append('| %s | %s | | | | | | |' % (r['port'], r['error'])); continue
        sy = r.get('symbols')
        rt = r.get('runtime') or {}
        portsv = [k for k, v in rt.items() if v.get('served', '').startswith('PORT')]
        L.append('| %s | %s | %s | %d | %s | %d | %s | %d |' % (
            r['port'], r['rev'], r.get('exe_rev', '-') if r.get('exe') else 'no x86 build', len(r.get('services', [])),
            ('%d (%d)' % (len(sy), sum(1 for x in sy if x['called'] == 'yes'))) if sy is not None else '-',
            len(r.get('clone_files', [])), ', '.join(portsv) or ('-' if rt else 'no log'), len(r.get('deny', []))))
    for r in results:
        if r.get('error'):
            continue
        L += ['', '## %s (%s; %d files, %d functions)' % (r['port'], r['rev'], r['nfiles'], r['nfuncs'])]
        if r.get('exe'):
            L.append('x86 exe: `%s` (built from %s; %d port objects)' % (r['exe'], r['exe_rev'], r.get('port_objs', 0)))
        if r.get('log'):
            L.append('log: `%s`' % r['log'])
        if r.get('services'):
            L += ['', 'Services the port registers that a library also serves (the port table wins):', '']
            L += ['- `%s` %s (%s; called: %s) -> library %s' % (x['name'], x['file'], x.get('kind'), x['called'], x['lib']) for x in r['services']]
        if r.get('symbols'):
            grp = defaultdict(list)
            for x in r['symbols']:
                grp[(x['file'], x['lib'].split(' ')[0] + ' ' + x['lib'].split(' ')[1].split(':')[0] if ' ' in x['lib'] else x['lib'])].append(x)
            L += ['', 'Port functions in the linked x86 exe that match a library function (grouped by port file):', '',
                  '| port file | library file | functions | called | how the copy hides | evidence | library twin | examples |', '|---|---|---|---|---|---|---|---|']
            for (pf, lf), xs in sorted(grp.items(), key=lambda kv: -len(kv[1])):
                ev = sorted({x['evidence'] for x in xs})
                tw = sorted({x['twin'] for x in xs})
                L.append('| %s | %s | %d | %d | %s | %s | %s | %s |' % (pf, lf, len(xs), sum(1 for x in xs if x['called'] == 'yes'),
                         '; '.join(sorted({x.get('mechanism', '?') for x in xs})), ', '.join(ev), ', '.join(tw), ' '.join('`%s`' % x['name'] for x in xs[:4])))
        if r.get('name_only'):
            L += ['', 'Same name as a library function, no shared code (not counted): ' +
                  ' '.join('`%s` (%s)' % (x['name'], x['file']) for x in r['name_only'])]
        if r.get('clone_files'):
            L += ['', '| port file | library file | cloned functions | tokens | port-only functions (maybe newer / missing in the library) | port / library last change | vendored |', '|---|---|---|---|---|---|---|']
            L += ['| %s | %s %s | %d | %d | %d %s | %s / %s | %s |' % (c['port_file'], c['lib_module'], c['lib_file'], c['funcs'], c['tokens'],
                  c.get('port_only', 0), ' '.join('`%s`' % n for n in c.get('port_only_ex', [])[:4]), c.get('port_date'), c.get('lib_date'), c.get('vendored', '-'))
                  for c in r['clone_files']]
        if r.get('runtime'):
            L += ['', '| service | served by | lib lines | port-only lines | both | example port line |', '|---|---|---|---|---|---|']
            for k, v in r['runtime'].items():
                L.append('| %s | %s | %s | %s | %s | %s |' % (k, v['served'], ' '.join('%s:%d' % kv for kv in v.get('lib_lines', {}).items()) or '-',
                         v.get('port_lines', '-'), v.get('both', '-'), ('`%s`' % v['port_example'].replace('|', '/')) if v.get('port_example') else ''))
            L.append('banners: ' + ('; '.join('%s' % k for k in sorted(r.get('banners', {}))) or 'none'))
        if r.get('retired'):
            L += ['', 'Retired code still in the port (RETIRED; allowlisted rows only leave):', ''] + ['- %s at %s (%s)' % (x['name'], x['file'], x['note']) for x in r['retired']]
        if r.get('deny'):
            L += ['', 'DENY hits (deleted code is back):', ''] + ['- %s `%s` at %s (%s)' % (d['kind'], d['pattern'], d['where'], d['note']) for d in r['deny']]
    open(path, 'w').write('\n'.join(L) + '\n')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ports', default=os.environ.get('NXGLUE_DUP_PORTS', os.path.expanduser('~/.config/nxglue/dup-ports.tsv')))
    ap.add_argument('--allow', default=os.environ.get('NXGLUE_DUP_ALLOW', os.path.expanduser('~/.config/nxglue/dup-allow.tsv')))
    ap.add_argument('--port', action='append', default=[])
    ap.add_argument('--layers', default='services,symbols,clones,runtime,deny,retired')
    ap.add_argument('--min-tok', type=int, default=60)
    ap.add_argument('--clone-j', type=float, default=0.6)
    ap.add_argument('--report')
    ap.add_argument('--json')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--update-allow', action='store_true')
    ap.add_argument('--grow', action='store_true')
    ap.add_argument('--record', nargs='+', metavar='TREE FILE')
    ap.add_argument('--lib')
    ap.add_argument('--note')
    ap.add_argument('--deny-only')
    ap.add_argument('--deny-table')
    a = ap.parse_args()
    if a.deny_table:
        global DENY_TABLE
        DENY_TABLE = os.path.abspath(a.deny_table)
        if not os.path.isfile(DENY_TABLE):
            sys.exit('dup_check: no deny table %s' % a.deny_table)
    if a.record:
        record(a.record[0], a.record[1:], a.lib, a.note); return 0
    if a.deny_only:
        files, _ = read_tree(a.deny_only, '-', PORT_SKIP)
        hits, n = layer_deny(a.deny_only, files, port_functions(files))
        for h in hits:
            print('dup-deny: %s %s `%s` is back at %s (deleted %s: %s)' % (a.deny_only, h['kind'], h['pattern'], h['where'], h['deleted'], h['note']))
        print('dup-deny: %s (%d deny rows, %d hits)' % ('FAIL' if hits else 'ok', n, len(hits)))
        return 1 if hits else 0
    ports = [p for p in load_ports(a.ports) if not a.port or p['port'] in a.port]
    if not ports:
        print('dup: ok (no port list at %s: nothing to check)' % a.ports); return 0
    layers = set(a.layers.split(','))
    if a.check:      # the make check row: the cheap layers (no log scan; symbols only when a build exists)
        layers -= {'runtime'}
    lib = LibIndex()
    results = []
    for pt in ports:
        t0 = time.time()
        r = run_port(pt, lib, layers, a)
        r['secs'] = round(time.time() - t0, 1)
        results.append(r)
        if not a.check:
            print('dup: %-11s %s services %d symbols %s clone-files %d deny %d (%.0f s)' % (
                pt['port'], r.get('rev', r.get('error')), len(r.get('services', [])),
                '%d/%d called' % (sum(1 for x in r['symbols'] if x['called'] == 'yes'), len(r['symbols'])) if r.get('symbols') is not None else '-',
                len(r.get('clone_files', [])), len(r.get('deny', [])), r['secs']), file=sys.stderr)
    if a.json:
        json.dump(results, open(a.json, 'w'), indent=1, default=str)
    if a.report:
        md_report(results, a.report)
    allow = set()
    if os.path.isfile(a.allow):
        allow = {l.rstrip('\n') for l in open(a.allow) if l.strip() and not l.startswith('#')}
    cur = set()
    for r in results:
        for f in called_findings(r):
            cur.add(allow_key(r['port'], f))
    if a.update_allow:
        keep = sorted(cur if a.grow or not allow else (cur & allow))
        with open(a.allow, 'w') as fh:
            fh.write('# dup_check allowlist: known port copies of library code (port, layer, port file, name, library).\n'
                     '# The ratchet: rows only leave (tools/dup_check.py --update-allow); a new copy fails make check.\n')
            fh.write(''.join(k + '\n' for k in keep))
        print('dup: allowlist %s: %d rows' % (a.allow, len(keep)))
        return 0
    deny = [(r['port'], d) for r in results for d in r.get('deny', [])]
    new = sorted(cur - allow)
    gone = len(allow - cur)
    for p, d in deny:
        print('dup: DENY %s: %s `%s` is back at %s (deleted %s, %s)' % (p, d['kind'], d['pattern'], d['where'], d['deleted'], d['note']))
    for k in new[:40]:
        print('dup: NEW %s' % k.replace('\t', ' | '))
    summ = 'dup: %s (%d ports; %d known copies, %d new, %d gone (run --update-allow), %d deny hits)' % (
        'FAIL' if (deny or new) else 'ok', len(results), len(cur & allow), len(new), gone, len(deny))
    print(summ)
    if a.check:
        return 1 if (deny or new) else 0
    return 0


if __name__ == '__main__':
    sys.exit(main())
