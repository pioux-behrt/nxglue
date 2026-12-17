#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/sdkmap: a progress treemap of the Nintendo SDK re-implementation (README.md).

One cell per SDK module (outer) and per exported function (inner), sized by guest code bytes (function size from the
dump's dynamic symbol table; we have no source lines). Colours: gray = unimplemented (still lifted guest code), blue =
partial, green = fully re-implemented on the host, purple = stays lifted by design (policy.tsv), orange = bypassed / not used
(bypass.tsv: present in the dump but never runs), hatched green = pending (rows on an unlanded branch). A second view maps the port's IPC services (service -> command).

Reads a port's dump and build dir (local); writes <out>/<name>.html (+ .json.gz; .svg with --svg). The output holds names from the user's
dump: local only, never commit it (tools/deny-patterns/paths.txt). The tool itself holds no game data. stdlib only.
"""
import copy, argparse, textwrap, collections, datetime, html, os, re, struct, subprocess, sys, gzip, base64, json

HERE = os.path.dirname(os.path.abspath(__file__))
STATES = ['green', 'pending', 'blue', 'design', 'gray', 'unnamed', 'bypassed']   # unnamed: the SDK modules' unnamed internal code, state unknown; only the page toggle shows it
# bypassed: present in the dump but never runs (bypass.tsv). Appended last: the compact data keeps 3 bits per state and the older indexes stay put
NS = len(STATES)
LABEL = {'green': 'fully re-implemented on the host', 'pending': 'pending: rows on an unlanded branch',
         'blue': 'partial (stub, partial-ok family, fallback)', 'design': 'stays lifted by design',
         'gray': 'unimplemented (still lifted guest code)', 'unnamed': 'unnamed internal code (state unknown)',
         'bypassed': 'bypassed / not used (present, never runs)'}
# Okabe-Ito based, colour-vision safe (tests/cvd_check.py checks every pair under simulated protan / deutan / tritan)
COL = {'green': '#009E73', 'pending': '#009E73', 'blue': '#0072B2', 'design': '#CC79A7', 'gray': '#C8C8C8', 'unnamed': '#5A6270', 'bypassed': '#E69F00'}
# short names for the HTML summary panel (LABEL is the description under each)
SHORT = {'green': ['Re-implemented', 'on the host'], 'pending': ['Pending', 'rows on an unlanded branch'], 'blue': ['Partial', 'stub, partial-ok family, fallback'],
         'design': ['Lifted by design', ''], 'gray': ['Unimplemented', 'still lifted guest code'],
         'unnamed': ['Unnamed internal code', 'state unknown: lifted today, some goes native with its module'],
         'bypassed': ['Bypassed / not used', 'in the dump, never runs: replaced at a higher level (movie player -> host FFmpeg) or never loaded']}
CHK1, CHK2 = '#E6E6E6', '#FFFFFF'   # candidate cells (gray, host-native version likely): light-gray / white pattern, dark labels
CAND_PATTERN = os.environ.get('SDKMAP_CAND', 'checker')   # 'checker' (8 px squares) or 'stripes' (diagonal at -45 deg, the pending hatch is +45)
def cand_defs(pat):
    """svg <pattern id=chk> and the matching CSS background for the legend swatch"""
    if pat == 'stripes':
        return ('<pattern id="chk" width="8" height="8" patternUnits="userSpaceOnUse" patternTransform="rotate(-45)"><rect width="8" height="8" fill="%s"/><rect width="8" height="4" fill="%s"/></pattern>' % (CHK2, CHK1),
                'repeating-linear-gradient(45deg,%s 0 4px,%s 4px 8px)' % (CHK1, CHK2))
    return ('<pattern id="chk" width="16" height="16" patternUnits="userSpaceOnUse"><rect width="16" height="16" fill="%s"/><rect width="8" height="8" fill="%s"/><rect x="8" y="8" width="8" height="8" fill="%s"/></pattern>' % (CHK2, CHK1, CHK1),
            'conic-gradient(%s 90deg,%s 0 180deg,%s 0 270deg,%s 0) 0 0/16px 16px' % (CHK1, CHK2, CHK1, CHK2))
HATCH2 = '#D7EFE0'   # the light stripe of the pending hatch (green hue, diagonal stripes)

def _lin(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4

def lum(h):
    r, g, b = [_lin(int(h[i:i + 2], 16)) for i in (1, 3, 5)]
    return 0.2126 * r + 0.7152 * g + 0.0722 * b

def contrast(a, b):
    la, lb = sorted((lum(a), lum(b)), reverse=True)
    return (la + 0.05) / (lb + 0.05)

DARK = '#1A1A1A'   # label text on light fills
def _light():
    # light gray label text: the darkest gray from #E6E6E6 up that still has >= 4.5:1 on the darkest fill (blue)
    for v in range(0xE6, 0x100):
        h = '#%02X%02X%02X' % (v, v, v)
        if contrast(h, COL['blue']) >= 4.5: return h
    return '#FFFFFF'
LIGHT = _light()

def pick_fg(fills):
    """dark or light-gray label colour: the one whose worst contrast over the fills is higher"""
    return max((DARK, LIGHT), key=lambda f: min(contrast(f, x) for x in fills))

def fg_halo(fills):
    """(text colour, halo colour or None): a halo only if even the best colour is under 4.5:1 on some fill"""
    f = pick_fg(fills)
    return f, (None if min(contrast(f, x) for x in fills) >= 4.5 else ('#FFFFFF' if f == DARK else '#10151F'))

FG = {s: pick_fg([COL[s]] + ([HATCH2] if s == 'pending' else [])) for s in COL}
FGC = pick_fg([CHK1, CHK2])
HALO = {s: ('#FFFFFF' if FG[s] == DARK else '#10151F') for s in COL}

# ---------------------------------------------------------------- NSO reading
def lz4_block(src, dec):
    out = bytearray(); i = 0; n = len(src)
    while i < n:
        t = src[i]; i += 1; ll = t >> 4
        if ll == 15:
            while True:
                b = src[i]; i += 1; ll += b
                if b != 255: break
        out += src[i:i + ll]; i += ll
        if i >= n: break
        off = src[i] | src[i + 1] << 8; i += 2; ml = t & 15
        if ml == 15:
            while True:
                b = src[i]; i += 1; ml += b
                if b != 255: break
        ml += 4; s = len(out) - off
        if off >= ml: out += out[s:s + ml]
        else:
            chunk = bytes(out[s:]); out += (chunk * (ml // off + 1))[:ml]
    return bytes(out[:dec]) if dec else bytes(out)

def u32(b, o): return struct.unpack_from('<I', b, o)[0]
def u64(b, o): return struct.unpack_from('<Q', b, o)[0]

def read_nso(path):
    """-> dict(text_size, funcs=[(name, value, size)], imports=set(names), build, sdkver)"""
    raw = open(path, 'rb').read()
    if raw[:4] != b'NSO0': raise ValueError('%s: not an NSO' % path)
    flags = u32(raw, 0xC); segs = []; end = 0
    for i in range(3):
        foff, mem, dec = struct.unpack_from('<III', raw, 0x10 + i * 0x10); comp = u32(raw, 0x60 + i * 4)
        d = raw[foff:foff + comp]
        if flags >> i & 1: d = lz4_block(d, dec)
        segs.append((mem, d)); end = max(end, mem + dec)
    img = bytearray(end + 0x1000)
    for mem, d in segs: img[mem:mem + len(d)] = d
    img = bytes(img)
    mod0 = u32(img, 4); dyn = mod0 + struct.unpack_from('<i', img, mod0 + 4)[0]
    tags = {}
    for k in range(0, 16 * 512, 16):
        t, v = struct.unpack_from('<QQ', img, dyn + k)
        if t == 0: break
        tags.setdefault(t, v)
    symtab, strtab = tags.get(6, 0), tags.get(5, 0)
    n = 0
    if 4 in tags: n = u32(img, tags[4] + 4)
    elif 0x6ffffef5 in tags:
        g = tags[0x6ffffef5]; nb, symoff, bloom = u32(img, g), u32(img, g + 4), u32(img, g + 8)
        b = g + 16 + 8 * bloom; ch = b + 4 * nb; last = 0
        for i in range(nb): last = max(last, u32(img, b + 4 * i))
        if last < symoff: n = symoff
        else:
            while not (u32(img, ch + 4 * (last - symoff)) & 1): last += 1
            n = last + 1
    elif strtab > symtab: n = (strtab - symtab) // 24
    funcs, imports = [], set()
    for i in range(1, n):
        no, info, _o, shn, val, sz = struct.unpack_from('<IBBHQQ', img, symtab + 24 * i)
        e = img.index(b'\0', strtab + no); nm = img[strtab + no:e].decode('latin-1')
        if not nm: continue
        if shn == 0: imports.add(nm)
        elif info & 15 == 2 and sz: funcs.append((nm, val, sz))
    tsz = len(segs[0][1]) if segs else 0
    m = re.search(rb'NintendoSdk_nnSdk-[0-9_]+-\w+', img[segs[1][0]:segs[1][0] + len(segs[1][1])]) if len(segs) > 1 else None
    return dict(text_size=tsz, funcs=funcs, imports=imports, build=raw[0x40:0x48].hex(),
                sdkver=m.group(0).decode() if m else '')

def demangle(names):
    if not names: return {}
    try:
        r = subprocess.run(['c++filt'], input='\n'.join(names) + '\n', capture_output=True, text=True, check=True)
        out = r.stdout.split('\n')
        if len(out) >= len(names): return dict(zip(names, out))
    except Exception: pass
    return {n: n for n in names}

# ---------------------------------------------------------------- policy
class Policy:
    def __init__(self, path):
        self.rules = collections.defaultdict(list)
        for ln in open(path, encoding='utf-8'):
            ln = ln.rstrip('\n')
            if not ln.strip() or ln.startswith('#'): continue
            f = ln.split('\t')
            if len(f) < 3: continue
            self.rules[f[0]].append((re.compile(f[1]), f[2], f[3] if len(f) > 3 else ''))
    def first(self, kind, text):
        for rx, val, why in self.rules[kind]:
            if rx.search(text): return val, why
        return None
    def all(self, kind, text):
        return [(v, w) for rx, v, w in self.rules[kind] if rx.search(text)]

# ---------------------------------------------------------------- bypass
class Bypass:
    """tools/sdkmap/bypass.tsv: components that are present in the dump but never run. Columns (tab-separated):
    kind, regex (Python re, searched), reason, ports ('*' or a comma list), owner date / evidence. Kinds:
      fn   regex on "<module>\t<demangled name>": a function that never runs
      nso  regex on a demangled name: an NSO (not main) holding any such name is a bypassed component, all of it (the movie subsdk)
    Applies only where a function would otherwise be gray or design (never over green / pending / blue); never to game code (main)."""
    def __init__(self, path):
        self.fn = []; self.nso = []
        try: lines = open(path, encoding='utf-8').read().splitlines() if path else []
        except OSError: lines = []
        for ln in lines:
            if not ln.strip() or ln.startswith('#'): continue
            f = ln.split('\t') + [''] * 5
            if f[0] not in ('fn', 'nso'): continue
            (self.fn if f[0] == 'fn' else self.nso).append((re.compile(f[1]), f[2], (f[3].strip() or '*'), f[4].strip()))
    @staticmethod
    def on(ports, port): return ports == '*' or port in [x.strip() for x in ports.split(',')]
    def nso_hit(self, port, dems):
        for rx, why, ports, who in self.nso:
            if self.on(ports, port) and any(rx.search(d) for d in dems): return (why, who)
        return None
    def fn_hit(self, port, key):
        for rx, why, ports, who in self.fn:
            if self.on(ports, port) and rx.search(key): return (why, who)
        return None

# ---------------------------------------------------------------- sources: rows, bind, report
ROW_RX = re.compile(r'(?:SYSHOST_SDK_FN|NX_SDK_ROW)\(\s*"([^"]+)"\s*,\s*NX_SDK_L(\d)\s*,\s*"([^"]+)"\s*,\s*"([^"]*)"\s*,\s*(\w+)')
ROW2_RX = re.compile(r'\b[A-Z0-9]+_FN\(\s*"([\w.]+)"\s*,\s*"(_Z[^"]+)"\s*,\s*"([^"]*)"\s*,\s*(\w+)')
FAM_RX = re.compile(r'\{\s*"([\w.]+)"\s*,\s*NX_SDK_L(\d)\s*,\s*([\w|\s]+?)\s*,\s*(NULL|"[^"]*")\s*\}')

def scan_rows(paths):
    rows, fams = {}, {}
    for p in paths:
        files = [p] if os.path.isfile(p) else [os.path.join(d, f) for d, _, fs in os.walk(p) for f in fs if f.endswith('.c')]
        for fn in sorted(files):
            try: lines = open(fn, encoding='utf-8', errors='replace').read().split('\n')
            except OSError: continue
            for k, ln in enumerate(lines, 1):
                if ln.lstrip().startswith('//'): continue
                m = ROW_RX.search(ln)
                if m: rows[m.group(3)] = dict(family=m.group(1), tier='L' + m.group(2), sig=m.group(4), fn=m.group(5),
                                              where='%s:%d' % (os.path.basename(fn), k))
                m = ROW2_RX.search(ln)
                if m: rows[m.group(2)] = dict(family=m.group(1), tier=None, sig=m.group(3), fn=m.group(4),
                                              where='%s:%d' % (os.path.basename(fn), k))
                m = FAM_RX.search(ln)
                if m: fams[m.group(1)] = dict(tier='L' + m.group(2), partial='PARTIAL_OK' in m.group(3),
                                              type=None if m.group(4) == 'NULL' else m.group(4).strip('"'))
    for r in rows.values():
        if r['tier'] is None: r['tier'] = fams.get(r['family'], {}).get('tier', 'L2')
    return rows, fams

def read_bind(d):
    out = {}
    if not d: return out
    p = os.path.join(d, 'bind.tsv')
    if not os.path.exists(p): return out
    for ln in open(p, encoding='utf-8'):
        if ln.startswith('#') or not ln.strip(): continue
        f = ln.rstrip('\n').split('\t')
        if len(f) >= 8: out[f[3]] = dict(module=f[0], size=int(f[2]), family=f[4], tier=f[5], lib=f[7])
    return out

def read_refusals(d):
    out = {}
    if not d or not os.path.exists(os.path.join(d, 'report.txt')): return out
    for ln in open(os.path.join(d, 'report.txt'), encoding='utf-8'):
        m = re.match(r'family (\S+)\s+(L\d)\s+(\S+)\s+(.*)$', ln.rstrip())
        if m and 'bound:' not in m.group(4): out[m.group(1)] = m.group(4)
    return out

HLE_RX = re.compile(r'HLE_FUNC\(\s*"([^"]+)"')
QUOTED_RX = re.compile(r'"(_ZN[A-Za-z0-9_]+)"')

def scan_hle(dirs):
    """Names a port already binds to host code: -> {name: (kind, file:line)}. kind 'body' = hle_symbols.txt (gen.py replaces
    the lifted body with a call to the host); 'import' = HLE_FUNC / quoted mangled name in the port's runtime (an import of
    that name binds to host code first; the lifted body stays in the build for callers inside the SDK)."""
    out = {}
    for d in dirs:
        for root, _, fs in os.walk(d):
            for f in sorted(fs):
                if not f.endswith(('.c', '.h', '.txt', '.inc', '.cpp')): continue
                fp = os.path.join(root, f)
                try: lines = open(fp, encoding='utf-8', errors='replace').read().split('\n')
                except OSError: continue
                for k, ln in enumerate(lines, 1):
                    where = '%s:%d' % (f, k)
                    if f == 'hle_symbols.txt':
                        t = ln.strip()
                        if t and not t.startswith('#'): out[t] = ('body', where)
                        continue
                    if ln.lstrip().startswith('//'): continue
                    for m in HLE_RX.finditer(ln): out.setdefault(m.group(1), ('import', where))
                    for m in QUOTED_RX.finditer(ln):
                        if m.group(1) != 'mangled_symbol': out.setdefault(m.group(1), ('import', where))
    return out

def read_libs(paths):
    """libsig hits of one port -> {(lib, version)}: every row of the sdk and main tables (a lib name hit anywhere in the dump)"""
    out = set()
    for p in paths:
        if not os.path.exists(p): continue
        for ln in open(p, encoding='utf-8'):
            f = ln.rstrip('\n').split('\t')
            if len(f) >= 3 and f[0] != 'addr' and f[1]: out.add((f[1], f[2]))
    return out

def read_libsig(paths):
    out = {}
    for p in paths:
        if not os.path.exists(p): continue
        for ln in open(p, encoding='utf-8'):
            f = ln.rstrip('\n').split('\t')
            if len(f) >= 3 and f[0] != 'addr':
                try: out[int(f[0], 16)] = f[1] + (' ' + f[2] if f[2] else '')
                except ValueError: pass
    return out

# ---------------------------------------------------------------- classification
def default_module(dem, raw):
    m = re.match(r'(?:non-virtual thunk to |vtable for |typeinfo for |typeinfo name for |guard variable for )?'
                 r'(?:\(anonymous namespace\)::)?((?:[A-Za-z_]\w*)(?:::[A-Za-z_]\w*)?)', dem)
    if dem.startswith('nn::'):
        p = dem.split('::'); return 'nn::' + (p[1].split('(')[0] if len(p) > 1 else '?')
    if raw.startswith('_Z'):
        if dem.startswith('std::') or dem.startswith('__cxxabi'): return 'libc++ and C++ ABI'
        return 'C++ (other namespaces)'
    return 'C (libc and other C names)'

def classify(port, mods, args, pol, rows, fams, pend_rows, pend_fams, bound, pbound, refus, prefus, libsig, imports_main, hle=None, byp=None):
    """-> list of function dicts"""
    allf = []
    for mod in mods:
        names = [f[0] for f in mod['funcs']]
        dem = demangle(names)
        mod['bypass'] = byp.nso_hit(port, dem.values()) if byp and mod['nso'] != 'main' else None   # whole NSO bypassed (e.g. the movie subsdk)
        seen = {}
        for nm, val, sz in mod['funcs']:
            if val in seen: seen[val]['aliases'] += 1; continue
            seen[val] = dict(name=nm, dem=dem.get(nm, nm), addr=val, size=sz, nso=mod['nso'], aliases=0, bypass=mod['bypass'])
        for f in seen.values():
            allf.append(f)
    out = []
    for f in allf:
        nm, dem = f['name'], f['dem']
        r = pol.first('module', dem)
        if r: module = r[0]
        elif f['addr'] in libsig and f['nso'] != 'main' and not nm.startswith('_ZN2nn'): module = libsig[f['addr']].split(' ')[0]
        elif f['nso'] == 'main' and not nm.startswith('_ZN2nn'): module = 'game code'
        else: module = default_module(dem, nm)
        if f['nso'] == 'main' and module == 'C++ (other namespaces)': module = 'game code'
        f['module'] = module
        key = module + '\t' + dem
        f['imported'] = nm in imports_main
        f['row'] = rows.get(nm) or pend_rows.get(nm); f['row_pending'] = nm not in rows and nm in pend_rows
        st, why = 'gray', 'unimplemented: still lifted guest code'
        fam = None
        for fn_, fd in list(fams.items()) + list(pend_fams.items()):
            if fd['type'] and fd['type'] in nm: fam = (fn_, fd); break
        f['family'] = (f['row']['family'] if f['row'] else (fam[0] if fam else ''))
        f['tier'] = ''
        if nm in bound: st, f['tier'] = 'green', bound[nm]['tier']; why = 'bound: the thunk calls the host row'
        elif nm in pbound:
            st, f['tier'] = 'pending', pbound[nm]['tier']
            why = 'rows are on an unlanded branch (pending), bound there'
            if args.pending_as_landed: st = 'green'
        elif f['row']:
            rf = f['row']['family']; reason = (prefus if f['row_pending'] else refus).get(rf) or refus.get(rf)
            if f['row']['sig'].startswith('B'): reason = 'blocking row (thunk with unwind point; refused until the S4a thunks are in this build)'
            elif not reason: reason = 'row exists but did not bind in this build (family closure, layout variant or stack arguments)'
            st = 'blue'; f['tier'] = f['row']['tier']; why = 'row exists, falls back to lifted code: ' + reason
            if f['row_pending']: why = 'pending row, not bound: ' + reason
        elif fam and fam[1]['partial'] and module == 'nn::' + fam[0].split('.')[0]:
            st = 'blue'; why = 'member of partial-ok family %s: no row, stays lifted (shared guest bytes)' % fam[0]
        # replaced = already host-native before the unlift log: policy rows for whole-module
        # replacements (the NVN loader), and the port's own symbol HLE (HLE_FUNC / hle_symbols.txt in its runtime)
        rp = pol.first('replaced', key)
        if st == 'gray' and rp:
            st, why = 'green', 'replaced by %s (%s)' % (rp[0], rp[1] or 'policy')
        elif st == 'gray' and hle and nm in hle:
            kind, where = hle[nm]
            lib = (pol.first('hlelib', key) or ('port HLE', ''))[0]
            f['hle_src'] = where
            if kind == 'body':
                st, why = 'green', 'replaced by %s: body replaced by a host call (hle_symbols.txt, %s)' % (lib, where)
            else:
                st, why = 'blue', 'replaced by %s for imports (HLE_FUNC, %s); the lifted body stays for callers inside the SDK' % (lib, where)
        d = pol.first('design', key)
        if d and st == 'gray': st, why = 'design', d[0] + (' (' + d[1] + ')' if d[1] else '')
        # bypassed: never runs; only over gray / design, never over green / pending / blue, never game code
        if byp and st in ('gray', 'design') and module != 'game code' and f['nso'] != 'main':
            hit = f['bypass'] or byp.fn_hit(port, key)
            if hit: st, why = 'bypassed', 'bypassed / not used: ' + hit[0] + (' (' + hit[1] + ')' if hit[1] else '')
        cand = pol.first('candidate', key)
        if cand and st == 'gray': why = 'gray CANDIDATE: ' + cand[0]
        f['cand'] = bool(cand and st == 'gray'); f['state'] = st; f['why'] = why
        f['notes'] = [v for v, _ in pol.all('note', module)]
        out.append(f)
    return out

# ---------------------------------------------------------------- treemap
def squarify(items, x, y, w, h):
    """items: [(size, payload)] sorted desc, sizes > 0 -> [(x, y, w, h, payload)]"""
    out = []; tot = sum(s for s, _ in items)
    if tot <= 0 or w <= 0 or h <= 0: return out
    k = w * h / tot; items = [(s * k, p) for s, p in items]
    def worst(row, side):
        s = sum(a for a, _ in row); return max(max(side * side * a / (s * s), s * s / (side * side * a)) for a, _ in row)
    i = 0
    while i < len(items):
        side = min(w, h); row = [items[i]]; i += 1
        while i < len(items) and worst(row + [items[i]], side) <= worst(row, side):
            row.append(items[i]); i += 1
        s = sum(a for a, _ in row)
        if w >= h:
            cw = s / h; cy = y
            for a, p in row: ch = a / cw; out.append((x, cy, cw, ch, p)); cy += ch
            x += cw; w -= cw
        else:
            ch = s / w; cx = x
            for a, p in row: cw = a / ch; out.append((cx, y, cw, ch, p)); cx += cw
            y += ch; h -= ch
    return out

def esc(s): return html.escape(s, quote=True)

def short(dem):
    d = re.sub(r'\(.*$', '', dem); p = d.split('::')
    return '::'.join(p[-2:]) if len(p) > 1 else d

class Cell:
    def __init__(self, name, size, state, tip, kids=None, label=None):
        self.name, self.size, self.state, self.tip, self.kids, self.label = name, size, state, tip, kids, label or name
        self.count = 1; self.cand = size if 'CANDIDATE' in tip else 0; self.full = name; self.effort = 0.0; self.gm = 0

def counts_of(cells):
    b = {s: 0 for s in STATES}; n = {s: 0 for s in STATES}
    for c in cells: b[c.state] += c.size; n[c.state] += c.count
    return b, n

MARGIN = 32          # px around the whole map (svg export and page)
FS_LABEL = 14        # minimum cell label size (px); a label that does not fit is shortened or dropped, never shrunk
FS_MOD = 15
GUT = 2.0            # gutter between any two cells (px): every cell is drawn inset by GUT/2 inside its layout box
PT = 6               # label padding inside a cell body (covers the 2 px container outline)

def snap(v, dpr=1.0): return round(v * dpr) / dpr

MIN_MAP_H = 320
def map_height(win_h, body_pad, top_h, bottom_h, above_h=0):
    # Python twin of measure() in the page: the map fills the window below nav + breadcrumb, above the note
    return max(MIN_MAP_H, int(win_h - body_pad - top_h - bottom_h - above_h - 2))

def layout(items, x, y, w, h, dpr=1.0):
    """squarify, then round every edge to a whole device pixel (shared edges stay shared) -> [(x, y, w, h, payload)]"""
    out = []
    for (cx, cy, cw, ch, p) in squarify(items, x, y, w, h):
        x0, y0, x1, y1 = snap(cx, dpr), snap(cy, dpr), snap(cx + cw, dpr), snap(cy + ch, dpr)
        out.append((x0, y0, x1 - x0, y1 - y0, p))
    return out

def body(x, y, w, h):
    """the drawn cell: its layout box inset by half the gutter (neighbours are then GUT apart)"""
    gi = min(GUT / 2, w / 3.0, h / 3.0)
    return x + gi, y + gi, w - 2 * gi, h - 2 * gi

_NARROW = set("iljtfI.,:;|!'()[]{} ")
_WIDE = set('mwMW@%')
def tw(s, fs):
    """conservative text width (px) for Helvetica/Arial"""
    t = 0.0
    for ch in s:
        t += 0.30 if ch in _NARROW else 0.88 if ch in _WIDE else 0.68 if ch.isupper() else 0.60 if ch == '…' else 0.56
    return t * fs

def boundaries(t):
    """word / CamelCase / namespace / underscore break positions (split before t[i])"""
    r = []
    for i in range(1, len(t)):
        a, b = t[i - 1], t[i]
        if a == ' ' or a == '_' or (a == ':' and t[i - 2:i] == '::') or ((a.islower() or a.isdigit()) and b.isupper()): r.append(i)
    return r

def ellipsize(t, aw, fs):
    if tw(t, fs) <= aw: return t
    for k in range(len(t) - 1, 2, -1):          # at least 3 characters kept
        c = t[:k].rstrip() + '…'
        if tw(c, fs) <= aw: return c
    return ''

def fit_label(name, prog, w, h, fs=FS_LABEL, lines=2):
    """label lines for a cell body w x h: 'name  prog' on one line; else name / prog on two lines; else the name alone
    (word / CamelCase wrap, else one line with an ellipsis); [] = hidden (hover keeps it)"""
    aw = w - 2 * PT; pitch = fs + 3
    if aw < tw('abc…', fs) or h < fs + 8: return []
    two = lines > 1 and h >= 2 * pitch + 8
    if prog:
        full = name + '  ' + prog
        if tw(full, fs) <= aw: return [full]
        if two and tw(name, fs) <= aw: return [name, prog] if tw(prog, fs) <= aw else [name]
    if tw(name, fs) <= aw: return [name]
    if two:
        for b in reversed(boundaries(name)):
            if tw(name[:b].rstrip(), fs) <= aw:
                l2 = ellipsize(name[b:].lstrip(), aw, fs)
                if l2: return [name[:b].rstrip(), l2]
                break
    e = ellipsize(name, aw, fs)
    return [e] if e else []

def label_svg(bx, by, bw, bh, lines, fs, fg, halo=None):
    o = []
    for i, ln in enumerate(lines):
        ty = by + 4 + fs + i * (fs + 3)
        o.append('<text x="%.2f" y="%.2f" font-size="%d" fill="%s"%s data-box="%.2f,%.2f,%.2f,%.2f" pointer-events="none">%s</text>' % (
            bx + PT, ty, fs, fg, (' stroke="%s" stroke-width="3" paint-order="stroke"' % halo) if halo else '', bx, by, bw, bh, esc(ln)))
    return o

def render(title, header_lines, modules, W, H, mode, legend_extra='', states=STATES[:5]):
    """modules: [Cell(kids=[Cell])] -> svg string. mode 'title' (<title>) or 'attr' (data-t for a tooltip).
    The map is W x H with a MARGIN all around. Cells are drawn inset by GUT/2 (uniform gutters); a module is outlined once (2 px, inside)."""
    M = MARGIN; TW = W + 2 * M
    header_lines = [w for ln in header_lines for w in textwrap.wrap(ln, int(W / 8.2))]
    HH = 44 + 21 * len(header_lines); LH = 34
    TH = M + HH + LH + H + M
    o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d" font-family="Helvetica,Arial,sans-serif">' % (TW, TH, TW, TH),
         '<defs><pattern id="hatch" width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">'
         '<rect width="6" height="6" fill="%s"/><rect width="3" height="6" fill="#D7EFE0"/></pattern></defs>' % COL['green'],
         '<rect width="%d" height="%d" fill="#f4f5f7"/>' % (TW, TH),
         '<text x="%d" y="%d" font-size="22" font-weight="bold" fill="#1d2330">%s</text>' % (M, M + 20, esc(title))]
    for k, ln in enumerate(header_lines): o.append('<text x="%d" y="%d" font-size="15" fill="#2b3342">%s</text>' % (M, M + 46 + 21 * k, esc(ln)))
    lx = M; ly = M + HH + 14
    for s in states:
        fill = 'url(#hatch)' if s == 'pending' else COL[s]
        o.append('<rect x="%d" y="%d" width="16" height="16" fill="%s" stroke="#fff"/><text x="%d" y="%d" font-size="14" fill="#2b3342">%s</text>' % (lx, ly - 13, fill, lx + 22, ly, esc(LABEL[s])))
        lx += 44 + int(len(LABEL[s]) * 7.6)
    if legend_extra: o.append('<text x="%d" y="%d" font-size="14" fill="#2b3342">%s</text>' % (lx, ly, esc(legend_extra)))
    o.append('<g transform="translate(%d,%d)">' % (M, M + HH + LH))
    mitems = sorted([(max(m.size, 1), m) for m in modules], key=lambda t: -t[0])
    def tip(c): return ('<title>%s</title>' % esc(c.tip)) if mode == 'title' else ''
    def attr(c): return (' data-t="%s"' % esc(c.tip)) if mode == 'attr' else ''
    for (x, y, w, h, m) in layout(mitems, GUT / 2, GUT / 2, W - GUT, H - GUT):
        bx, by, bw, bh = body(x, y, w, h)
        o.append('<g>')
        o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="#e9ebef"%s>%s</rect>' % (bx, by, bw, bh, attr(m), tip(m)))
        band = 0
        modlab = fit_label(m.label, None, bw, FS_MOD + 9, FS_MOD, 1) if bw > 70 and bh > 60 else []
        if modlab: band = FS_MOD + 9
        ix, iy, iw, ih = bx + 2, by + 2 + band, bw - 4, bh - 4 - band
        kids = sorted([(max(k.size, 1), k) for k in m.kids], key=lambda t: -t[0])
        for (kx, ky, kw, kh, k) in layout(kids, ix, iy, iw, ih):
            cx, cy, cw, ch = body(kx, ky, kw, kh)
            fill = 'url(#hatch)' if k.state == 'pending' else COL[k.state]
            mix = getattr(k, 'mix', None)
            if mix and sum(1 for v in mix.values() if v) > 1:   # the one 'other' cell: stacked state bar
                bnds = stack_bounds(cx + .5, cw - 1, [mix.get(st, 0) for st in STATES])
                for j, st in enumerate(STATES):
                    if bnds[j + 1] > bnds[j]: o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="%s"/>' % (bnds[j], cy + .5, bnds[j + 1] - bnds[j], ch - 1, 'url(#hatch)' if st == 'pending' else COL[st]))
                fill = 'none'
            o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="%s" stroke="#fff" stroke-opacity=".6" stroke-width="1"%s>%s</rect>' % (cx + .5, cy + .5, cw - 1, ch - 1, fill, attr(k), tip(k)))
            o += label_svg(cx, cy, cw, ch, fit_label(k.label, None, cw, ch, FS_LABEL, 2), FS_LABEL, FG[k.state])
        if modlab: o += label_svg(bx, by - 1, bw, band, modlab, FS_MOD, '#10151F')
        o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="none" stroke="#10151f" stroke-width="2" pointer-events="none"/>' % (bx + 1, by + 1, bw - 2, bh - 2))
        o.append('</g>')
    o.append('</g></svg>')
    return '\n'.join(o)

# ---------------------------------------------------------------- SDK view assembly
def pct(a, b):
    if not b: return '0%'
    p = 100.0 * a / b
    return ('%.3f%%' if 0 < p < 1 else '%.1f%%') % p

def fmt(n): return '{:,}'.format(n)

# ---- effort estimate: tier table is local (keyed by SDK names), never committed
TIER_DEFAULT = ('C', 2.0)
def load_effort(path):
    """local effort.tsv (key, tier A|B|C|D, weight, note) -> {key: (tier, weight)}; missing file = {}"""
    out = {}
    try:
        for ln in open(path, encoding='utf-8'):
            f = ln.rstrip('\n').split('\t')
            if ln.startswith('#') or len(f) < 3 or not f[0] or f[0] == 'key': continue
            try: out[f[0]] = (f[1].strip().upper(), float(f[2]))
            except ValueError: pass
    except OSError: pass
    return out

def fn_effort(f, tiers, oracle, nports):
    """estimate: tier weight x (imported ? 1 : 0.1) x (1 + 0.1 x (ports - 1)) x (0.7 with a behaviour oracle); stays-lifted code (design state, tier D, game code) = 0"""
    if f['state'] in ('design', 'bypassed') or f['module'] == 'game code': return 0.0
    tier, w = tiers.get(f['module'], TIER_DEFAULT)
    if tier == 'D': return 0.0
    e = w * (1.0 if f['imported'] else 0.1) * (1 + 0.1 * (max(nports, 1) - 1))
    if f['module'] in oracle: e *= 0.7
    return round(e, 3)

UNN_NAME = 'unnamed internal code'

def unnamed_cell(unn, nports):
    """unn = [(nso, bytes, est. functions, port mask)] (mean over the ports that have the module) -> one group cell, one leaf per SDK module; state unknown, effort 0"""
    kids = []
    for nso, sz, cn, pm, by in sorted(unn, key=lambda t: -t[1]):
        if by: k = Cell(nso + ' (bypassed)', sz, 'bypassed', 'Unnamed internal code in %s\nguest bytes: %s%s\nfunctions: about %s (estimated: bytes / mean function size of the module)\nstate: BYPASSED\nwhy: bypassed / not used: %s\neffort (estimate): 0' % (nso, fmt(sz), ' (mean over ports)' if pm else '', fmt(cn), by[0] + (' (' + by[1] + ')' if by[1] else '')))
        else: k = Cell(nso, sz, 'unnamed', 'Unnamed internal code in %s\nguest bytes: %s%s\nfunctions: about %s (estimated: bytes / mean function size of the module)\nstate: UNKNOWN (lifted today; some would go native with its module)\neffort (estimate): 0 (rides along with its module)\nSDK module text not covered by any named function (static or internal code, no symbol)' % (nso, fmt(sz), ' (mean over ports)' if pm else '', fmt(cn)))
        k.count = cn; k.pm = pm; kids.append(k)
    tot = sum(k.size for k in kids)
    g = Cell(UNN_NAME, tot, 'gray', 'UNNAMED INTERNAL CODE\nguest bytes: %s in %d SDK modules (functions about %s)' % (fmt(tot), len(kids), fmt(sum(k.count for k in kids))), kids=kids, label=UNN_NAME); g.gm = 2
    return g

def build_sdk_cells(funcs, args, port, game=None, tiers=None, oracle=(), unn=None):
    tiers = tiers or {}
    bym = collections.OrderedDict()
    for f in funcs: bym.setdefault(f['module'], []).append(f)
    cells = []; stats = {}
    for mod, fs in bym.items():
        if mod == 'game code': continue   # added below from `game`: one cell, mean over ports
        kids = []
        if fs:
            for f in sorted(fs, key=lambda f: -f['size']):
                r = f['row']
                lines = [f['dem'], 'module: ' + mod, 'guest bytes: %s   (%s)' % (fmt(f['size']), f['nso'] + ' @ 0x%x' % f['addr']),
                         'state: %s%s' % (f['state'].upper() if f['state'] != 'design' else 'STAYS LIFTED BY DESIGN', ' (candidate: host-native version likely)' if f['cand'] else ''),
                         'why: ' + f['why']]
                if r: lines.append('sys-host row: %s  family %s  tier %s  sig "%s"  src %s%s' % (r['fn'], r['family'], r['tier'], r['sig'], r['where'], '  [unlanded branch]' if f['row_pending'] else ''))
                else: lines.append('sys-host row: none' + (('   family: ' + f['family']) if f['family'] else ''))
                if f['tier']: lines.append('tier: ' + f['tier'])
                lines.append('imported by %s: %s   callers: n/a (call graph not computed)' % (port, 'yes' if f['imported'] else 'no'))
                if f['aliases']: lines.append('aliases at the same address: %d' % f['aliases'])
                kids.append(Cell(f['name'], f['size'], f['state'], '\n'.join(lines), label=short(f['dem'])))
                kids[-1].full = f['dem']; kids[-1].pm = f.get('pm', 0); kids[-1].effort = fn_effort(f, tiers, oracle, len(f.get('ports') or (1,)))
        b, n = counts_of(kids)
        tot = sum(b.values()); done = b['green'] + b['pending'] * (1 if args.pending_as_landed else 0)
        notes = list({v for f in fs for v in f['notes']})
        tl = ['MODULE ' + mod, 'guest bytes: %s in %s functions' % (fmt(tot), fmt(sum(n.values())))]
        for s in STATES:
            if n[s]: tl.append('  %-8s %s bytes (%s), %s fn' % (s, fmt(b[s]), pct(b[s], tot), fmt(n[s])))
        tl.append('done (green): %s of bytes' % pct(b['green'], tot))
        for v in notes: tl.append('note: ' + v)
        d = pol_design_reason(fs)
        if d: tl.append('by design: ' + d)
        d = byp_reason(fs)
        if d: tl.append('bypassed: ' + d)
        cells.append(Cell(mod, tot, 'gray', '\n'.join(tl), kids=kids, label=mod))
    if game and game[0]:   # the game's own code (main module): one cell in the stays-lifted colour, effort 0; the page shows or hides it
        sz, cn, pm = game
        k = Cell('game code', sz, 'design', 'game code (main module, not SDK)\nguest bytes %s, %s functions%s\nnot listed per function; stays lifted by design' % (fmt(sz), fmt(cn), ' (mean over ports)' if pm else ''))
        k.count = cn; k.pm = pm
        g = Cell('game code', sz, 'gray', 'MODULE game code\nguest bytes: %s in %s functions' % (fmt(sz), fmt(cn)), kids=[k], label='game code'); g.gm = 1
        cells.append(g)
    if unn: cells.append(unnamed_cell(unn, len(unn)))
    return cells

def pol_design_reason(fs):
    r = {f['why'] for f in fs if f['state'] == 'design'}
    return sorted(r)[0] if r else ''

def byp_reason(fs):
    r = {f['why'].split(': ', 1)[-1] for f in fs if f['state'] == 'bypassed'}
    return sorted(r)[0] if r else ''

def totals_lines(cells, extra, cand=True):
    allk = [k for c in cells for k in c.kids]
    b, n = counts_of(allk); tot = sum(b.values())
    l1 = 'sized by guest code bytes (function size from the dump symbol table). Total %s bytes, %s functions in %d modules. %s' % (fmt(tot), fmt(sum(n.values())), len(cells), extra)
    l2 = 'BYTES  ' + '   '.join('%s %s' % (s, pct(b[s], tot)) for s in STATES if s not in ('pending', 'unnamed', 'bypassed') or b[s])
    l3 = 'FUNCTIONS  ' + '   '.join('%s %s' % (s, fmt(n[s])) for s in STATES if s not in ('pending', 'unnamed', 'bypassed') or n[s])
    if not cand: l2 += '   (services: sized by handler source bytes; green = implemented, blue = stub that answers ok)'
    cand = sum(k.cand for k in allk)
    l4 = 'gray candidates (host-native version likely a speed win): %s bytes (%s)' % (fmt(cand), pct(cand, tot))
    return ([l1, l2, l3, l4] if cand else [l1, l2, l3]), b, n, tot


def other_tip(head, members, per, extra=''):
    tot = sum(m.size for m in members)
    ls = [head, 'functions: %s, guest bytes: %s%s' % (fmt(sum(m.count for m in members)), fmt(tot), extra)]
    for st in STATES:
        ms = [m for m in members if m.state == st]
        if ms: ls.append('  %-8s %s bytes (%s), %s fn' % (st, fmt(sum(m.size for m in ms)), pct(sum(m.size for m in ms), tot), fmt(sum(m.count for m in ms))))
    ls.append('largest %d:' % min(30, len(members)))
    for m in sorted(members, key=lambda m: -m.size)[:30]: ls.append('  %s  %s B' % (per(m), fmt(m.size)))
    if len(members) > 30: ls.append('+%s more' % fmt(len(members) - 30))
    return '\n'.join(ls)

def state_buckets(members, head, per, mod_total, kind):
    """ONE 'other' cell for all the members: a stacked state bar in the flat SVG, a group node in the page tree"""
    if not members: return []
    sz = sum(m.size for m in members)
    c = Cell('other', sz, max(STATES, key=lambda st: sum(m.size for m in members if m.state == st)), other_tip(head, members, per, ' (%s of %s)' % (pct(sz, mod_total), kind)), label='other (%d)' % sum(m.count for m in members))
    c.count = sum(m.count for m in members); c.cand = sum(m.cand for m in members)
    c.mix = {st: sum(m.size for m in members if m.state == st) for st in STATES}
    return [c]

def bucketize(cells, args, W, H):
    """small functions -> one 'other' cell in each module; small modules -> an 'other modules' group (same rule
    inside). Header totals are computed from the unbucketed cells by the caller."""
    if args.no_bucket: return cells
    total = sum(c.size for c in cells) or 1; ppb = float(W * H) / total
    big, small = [], []
    cap = args.other_max_pct / 100.0 * total; acc = 0; small = []; big = []
    for c in sorted(cells, key=lambda c: c.size):
        if c.size * 100.0 / total < args.min_module_pct and acc + c.size <= cap: small.append(c); acc += c.size
        else: big.append(c)
    out = []
    for c in big:
        thr = max(args.min_pct / 100.0 * c.size, args.min_px / ppb)
        few = []; acc = 0
        for k in sorted([k for k in c.kids if k.size < thr], key=lambda k: k.size):
            if acc + k.size > args.other_max_pct / 100.0 * c.size: break
            few.append(k); acc += k.size
        keep = [k for k in c.kids if not any(k is f for f in few)]
        if len(few) > 1:
            keep += state_buckets(few, 'OTHER in ' + c.name, lambda m: m.full, c.size, 'the module')
        else: keep += few
        n = Cell(c.name, c.size, c.state, c.tip, kids=keep, label=c.label); n.count = c.count; out.append(n)
    if small:
        allk = [k for c in small for k in c.kids]
        for c in small:
            for k in c.kids: k.full = c.name + ': ' + k.full
        sz = sum(c.size for c in small)
        mods = []
        for c in small:
            b_, n_ = counts_of(c.kids); mods.append((c.size, c.name, b_['green'] + b_['pending']))
        ls = ['OTHER MODULES: %d modules under %s%% of the total bytes' % (len(small), args.min_module_pct), 'guest bytes: %s (%s of the total), functions: %s' % (fmt(sz), pct(sz, total), fmt(len(allk)))]
        bb, nn_ = counts_of(allk)
        for st in STATES:
            if nn_[st]: ls.append('  %-8s %s bytes (%s), %s fn' % (st, fmt(bb[st]), pct(bb[st], sz), fmt(nn_[st])))
        ls.append('largest %d modules:' % min(30, len(mods)))
        for sz_, nm_, g_ in sorted(mods, reverse=True)[:30]: ls.append('  %s  %s B  done %s' % (nm_, fmt(sz_), pct(g_, sz_)))
        if len(mods) > 30: ls.append('+%d more' % (len(mods) - 30))
        kids = state_buckets(allk, 'OTHER in the small modules', lambda m: m.full, sz, 'the group')
        g = Cell('other modules', sz, 'gray', '\n'.join(ls), kids=kids, label='other modules (%d)' % len(small)); g.count = len(allk); out.append(g)
    return out

# ---------------------------------------------------------------- services view
def scan_services(paths, pol):
    svc = collections.OrderedDict()
    fn_rx = re.compile(r'^(?:static\s+)?(?:\w+\s+\*?)+?(\w+)\s*\([^;{]*\)\s*\{?\s*$')
    for p in paths:
        files = [p] if os.path.isfile(p) else [os.path.join(d, f) for d, _, fs in os.walk(p) for f in fs if f.endswith('.c')]
        for fnm in sorted(files):
            txt = open(fnm, encoding='utf-8', errors='replace').read().split('\n')
            cur = None; i = 0; base = os.path.splitext(os.path.basename(fnm))[0]
            while i < len(txt):
                ln = txt[i]
                m = fn_rx.match(ln)
                if m and not ln.startswith(' ') and not ln.startswith('\t'): cur = m.group(1)
                if re.search(r'switch\s*\(\s*\w+\s*->\s*cmd\s*\)', ln) and cur:
                    name = cur; depth = ln.count('{') - ln.count('}'); j = i + 1; cases = []; unh = ''
                    while j < len(txt) and depth > 0:
                        t = txt[j]; depth += t.count('{') - t.count('}')
                        m2 = re.match(r'\s*case\s+(\w+)\s*:(.*)$', t)
                        if m2: cases.append([m2.group(1), j + 1, m2.group(2)])
                        elif re.match(r'\s*default\s*:', t): cases.append(['default', j + 1, t.split(':', 1)[1]])
                        elif cases: cases[-1][2] += '\n' + t
                        j += 1
                    cmds = []
                    for cid, line, body in cases:
                        if cid == 'default': unh = body.strip()[:80]; continue
                        b = body.strip(); code = re.sub(r'//.*|/\*.*?\*/', '', b)
                        stub = bool(re.search(r'stub|not impl|unimpl|TODO|\(ok\)|\bok\b', b, re.I)) or not re.sub(r'[\s;{}]|break|resp_size\([^)]*\)|return\s*0', '', code)
                        cmds.append(dict(id=cid, line=line, size=max(len(b), 1), stub=stub, body=b[:90]))
                    if cmds: svc['%s: %s' % (base, name)] = dict(file='%s:%d' % (os.path.basename(fnm), i + 1), cmds=cmds, unhandled=unh)
                    i = j; continue
                i += 1
    return svc

def build_svc_cells(svc):
    cells = []
    for nm, s in svc.items():
        kids = []
        for c in s['cmds']:
            st = 'blue' if c['stub'] else 'green'
            kids.append(Cell('%s:%s' % (nm, c['id']), c['size'], st, '%s command %s\nstate: %s\nhandler source bytes: %d (sized by handler source bytes)\nsrc %s:%d\n%s' % (
                nm, c['id'], 'STUB / logs and answers ok' if c['stub'] else 'implemented', c['size'], s['file'].split(':')[0], c['line'], c['body'].replace('\n', ' ')), label=str(c['id'])))
        b, n = counts_of(kids); tot = sum(b.values())
        tl = ['SERVICE ' + nm, 'src ' + s['file'], 'commands: %d (%d implemented, %d stub)' % (len(kids), n['green'], n['blue']),
              'handler source bytes: %s' % fmt(tot)]
        if s['unhandled']: tl.append('default branch: ' + s['unhandled'])
        cells.append(Cell(nm, tot, 'gray', '\n'.join(tl), kids=kids))
    return cells

# ---------------------------------------------------------------- html
PREFIXES = ('non-virtual thunk to ', 'virtual thunk to ', 'vtable for ', 'typeinfo for ', 'typeinfo name for ',
            'guard variable for ', 'construction vtable for ')

def split_name(dem, module):
    """demangled name -> (namespace/class path below the module, leaf label)"""
    pre = ''
    for p in PREFIXES:
        if dem.startswith(p): pre = p.replace(' for ', ' ').replace('non-virtual thunk to ', 'thunk ').strip() + ' '; dem = dem[len(p):]; break
    dem = dem.replace('(anonymous namespace)', '{anon}')
    parts = []; cur = ''; depth = 0; i = 0
    while i < len(dem):
        ch = dem[i]
        if ch in '<[': depth += 1
        elif ch in '>]' and depth > 0: depth -= 1
        elif ch == '(' and depth == 0: break
        if depth == 0 and dem.startswith('::', i): parts.append(cur); cur = ''; i += 2; continue
        cur += ch; i += 1
    parts.append(cur)
    leaf = pre + (parts[-1] or dem[:40]); ns = [p for p in parts[:-1] if p]
    mp = module.split('::') if module.startswith('nn::') else []
    if mp and ns[:len(mp)] == mp: ns = ns[len(mp):]
    return ns, leaf

def nsize(n): return n['z'] if 'z' in n else sum(n['b'])

def finish(n):
    """bottom-up b / c, collapse single-child chains"""
    if 'k' not in n: return n
    for k in n['k']: finish(k)
    n['b'] = [0] * NS; n['c'] = [0] * NS; n['e'] = [0.0] * NS; n['zb'] = 0; n['cb'] = 0; n['cc'] = 0; n['ce'] = 0.0   # cb / cc = candidate leaf bytes / function count (a part of b[4] / c[4]); bucket members included
    for k in n['k']:
        if 'z' in k:
            n['b'][k['s']] += k['z']; n['c'][k['s']] += k.get('cnt', 1)
            m = k
            n['e'][k['s']] += m.get('e', 0.0)
            if not m.get('e', 0.0) and m['s'] != 5: n['zb'] += m['z']
            if m['s'] == 4 and m.get('cand'): n['cb'] += m['z']; n['cc'] += m.get('cnt', 1); n['ce'] += m.get('e', 0.0)
        else:
            for i in range(NS): n['b'][i] += k['b'][i]; n['c'][i] += k['c'][i]; n['e'][i] += k['e'][i]
            n['zb'] += k.get('zb', 0)
            n['cb'] += k.get('cb', 0); n['cc'] += k.get('cc', 0); n['ce'] += k.get('ce', 0.0)
    return n

def collapse(n, top=True):
    if 'k' not in n: return
    for k in n['k']: collapse(k, False)
    while len(n['k']) == 1 and 'k' in n['k'][0] and not n['k'][0].get('o') and not n.get('o'):
        c = n['k'][0]
        if not top: n['n'] = n['n'] + '::' + c['n']   # (a module keeps its name; its only sub-namespace is hoisted)
        n['k'] = c['k']

def build_tree(cells):
    roots = []
    for mc in cells:
        root = {'n': mc.name, 'k': [], 'x': '\n'.join(l for l in mc.tip.split('\n') if l.startswith(('note:', 'by design:')))}
        if mc.gm: root['gm'] = mc.gm   # 1 = game code, 2 = unnamed internal code
        idx = {}
        for k in mc.kids:
            dem = getattr(k, 'full', k.name)
            ns, leaf = split_name(dem, mc.name) if mc.name not in ('game code', UNN_NAME) else ([], k.name)
            cur = root; key = ()
            for part in ns:
                key += (part,)
                if key not in idx:
                    idx[key] = {'n': part, 'k': []}; cur['k'].append(idx[key])
                cur = idx[key]
            cur['k'].append({'n': leaf, 'z': k.size, 's': STATES.index(k.state), 'T': k.tip, 'f': dem, 'cnt': k.count, 'cand': k.cand, 'pm': getattr(k, 'pm', 0), 'e': getattr(k, 'effort', 0.0)})
        finish(root); collapse(root); roots.append(root)
    return roots

def leaves_of(n, prefix, out):
    if 'z' in n:
        out.append(dict(n, f=prefix + n.get('f', n['n'])))
        return
    for k in n['k']: leaves_of(k, prefix, out)

def other_cell(mem, head, parent_total, what):
    """ONE 'other' node per group: a group-like node whose children are the member leaves (drawn as a stacked state bar, drillable)"""
    sz = sum(m['z'] for m in mem); cnt = sum(m.get('cnt', 1) for m in mem)
    ls = ['OTHER ' + head, 'functions: %s, guest bytes: %s (%s of %s)' % (fmt(cnt), fmt(sz), pct(sz, parent_total), what)]
    for st in range(NS):
        ms = [m for m in mem if m['s'] == st]
        if ms: ls.append('  %-8s %s bytes (%s), %s fn' % (STATES[st], fmt(sum(m['z'] for m in ms)), pct(sum(m['z'] for m in ms), sz), fmt(sum(m.get('cnt', 1) for m in ms))))
    ls.append('largest %d:' % min(30, len(mem)))
    for m in sorted(mem, key=lambda m: -m['z'])[:30]: ls.append('  %s  %s B' % (m['f'], fmt(m['z'])))
    if len(mem) > 30: ls.append('+%s more' % fmt(len(mem) - 30))
    ls.append('(click to list the functions)')
    return finish({'n': 'other (%d)' % cnt, 'k': list(mem), 'o': True, 'x': '\n'.join(ls), 'hd': head, 'pt': parent_total, 'wh': what})

def state_cells(mem, head, parent_total, what):
    return [other_cell(mem, head, parent_total, what)] if mem else []

def pick_small(kids, thr, tot, a):
    """the smallest children under thr, as many as fit while their total stays <= --other-max-pct of the parent"""
    cap = a.other_max_pct / 100.0 * tot; acc = 0; out = []
    for k in sorted([k for k in kids if nsize(k) < thr and not k.get('gm')], key=nsize):
        if acc + nsize(k) > cap: break
        out.append(k); acc += nsize(k)
    return out

def bucket_tree(n, a, W, H, path, top=False, top_total=None):
    """bucket small children of n into one other node per block (small modules -> 'other modules'); recursive"""
    if 'k' not in n or a.no_bucket: return
    tot = (nsize(n) - sum(nsize(k) for k in n['k'] if k.get('gm'))) or 1; ppb = float(W * H) / tot
    thr = a.min_module_pct / 100.0 * tot if top else max(a.min_pct / 100.0 * tot, a.min_px / ppb)
    small = pick_small(n['k'], thr, tot, a)
    keep = [k for k in n['k'] if not any(k is m for m in small)]
    where = ' > '.join(path) or 'all modules'
    if len(small) > 1:
        if top:
            mem = []
            for k in small: leaves_of(k, k['n'] + ': ', mem)
            sz = sum(m['z'] for m in mem); bb = [0] * NS; cc = [0] * NS
            for m in mem: bb[m['s']] += m['z']; cc[m['s']] += m.get('cnt', 1)
            ls = ['OTHER MODULES: %d modules under %s%% of the total bytes' % (len(small), a.min_module_pct), 'guest bytes: %s (%s of the total), functions: %s' % (fmt(sz), pct(sz, tot), fmt(sum(cc)))]
            for i in range(NS):
                if cc[i]: ls.append('  %-8s %s bytes (%s), %s fn' % (STATES[i], fmt(bb[i]), pct(bb[i], sz), fmt(cc[i])))
            ls.append('largest %d modules:' % min(30, len(small)))
            for k in sorted(small, key=lambda k: -nsize(k))[:30]: ls.append('  %s  %s B  done %s' % (k['n'], fmt(nsize(k)), pct(k['b'][0] + k['b'][1], nsize(k)) if 'b' in k else ''))
            if len(small) > 30: ls.append('+%d more' % (len(small) - 30))
            # keep the module level inside 'other modules' (other modules > module > functions), not state cells over a flat list
            g = {'n': 'other modules', 'k': list(small), 'b': bb, 'c': cc, 'x': '\n'.join(ls), 'og': True}
            keep.append(g)
            for k in small:
                if 'k' in k: bucket_tree(k, a, W, H, path + ['other modules', k['n']])
        else:
            mem = []
            for k in small: leaves_of(k, '', mem)
            if n.get('o') and len(small) >= len(n['k']): keep += small   # re-bucketing an 'other' must shrink the set: all members small = keep them individually
            else: keep += state_cells(mem, 'in ' + where, tot, 'the node')
    else: keep += small
    n['k'] = keep
    for k in keep:
        if 'k' in k and not k.get('og') and not k.get('gm'): bucket_tree(k, a, W, H, path + [k['n']])

def tree_json(n):
    d = {'n': n['n']}
    if 'z' in n:
        d['z'] = n['z']; d['s'] = n['s']; d['T'] = n['T']; d['f'] = n.get('f', n['n']); d['cnt'] = n.get('cnt', 1); d['cand'] = n.get('cand', 0); d['pm'] = n.get('pm', 0); d['e'] = n.get('e', 0.0)
    else:
        d['b'] = n['b']; d['c'] = n['c']; d['k'] = [tree_json(k) for k in n['k']]
        if n.get('gm'): d['gm'] = n['gm']
        if n.get('x'): d['x'] = n['x']
        if n.get('og'): d['og'] = 1
        if n.get('o'): d['o'] = 1; d['hd'] = n.get('hd'); d['pt'] = n.get('pt'); d['wh'] = n.get('wh')
    return d

def other_share(n, path=()):
    """largest share of 'other' cells (and the other-modules group) in any block of the tree -> (pct, where)"""
    best = (0.0, '')
    if 'k' not in n: return best
    z = nsize(n) or 1
    o = sum(nsize(k) for k in n['k'] if k.get('o') or k.get('og'))
    if o and not n.get('og'): best = (100.0 * o / z, ' > '.join(path) or 'top level')
    for k in n['k']:
        if not k.get('og') and not k.get('o'):
            r = other_share(k, path + (k['n'],))
            if r[0] > best[0]: best = r
    return best

def view_data(name, title, lines, cells, a, W, H, states):
    roots = build_tree(cells)
    root = {'n': name, 'k': roots}; finish(root)
    raw = copy.deepcopy(root)   # the page ships the unbucketed tree and buckets (after any filter) in the browser with the same rules
    bucket_tree(root, a, W, H, [], top=True)
    osh = other_share(root)
    jr = tree_json(root); jraw = tree_json(raw)
    cnt = collections.Counter()
    def walk(n, f):
        if 'T' in n: f(n)
        for k in n.get('k', []): walk(k, f)
    walk(jraw, lambda n: cnt.update(n['T'].split('\n')))
    lt = [l for l, c in cnt.items() if c >= 3 and len(l) > 10]; ix = {l: i for i, l in enumerate(lt)}
    def enc(n): n['T'] = [ix.get(l, l) for l in n['T'].split('\n')]
    walk(jr, enc); walk(jraw, enc)
    return {'name': name, 'title': title, 'lines': lines, 'root': jr, 'raw': jraw, 'states': states, 'lt': lt, 'osh': osh}

HTML = r"""<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>%(title)s</title>
<style>*{box-sizing:border-box}html{margin:0;padding:0}body{margin:0;background:#f4f5f7;font-family:Helvetica,Arial,sans-serif;color:#2b3342;font-size:15px;padding:clamp(24px,3vw,56px)}
nav{margin-bottom:16px}.links{display:flex;flex-wrap:nowrap;overflow-x:auto;white-space:nowrap;align-items:center;gap:2px;margin:calc(-1*clamp(24px,3vw,56px)) calc(-1*clamp(24px,3vw,56px)) 8px;padding:4px 12px;background:#fff;border-bottom:1px solid #cfd4dc;font:11px/1.3 system-ui,-apple-system,"Segoe UI",Roboto,"Noto Sans",sans-serif}.links a{color:#00639c;font-weight:650;text-decoration:none}.links a:hover{text-decoration:underline}.links a{padding:2px 6px;border-radius:3px;flex:none}.links a.on{background:#00639c;color:#fff}.links a.on:hover{text-decoration:none}.links i.sep{flex:none;width:1px;height:14px;background:#cfd4dc;margin:0 4px}.links span{margin-left:auto;color:#4a5261;font-size:11px}.links label.pf{margin-left:auto;flex:none;display:flex;align-items:center;gap:6px;color:#2b3342}.links label.pf+span{margin-left:8px}.links select{font:inherit;font-weight:600;color:#1d2330;padding:2px 4px;border:1px solid #5b6472;border-radius:3px;background:#fff;cursor:pointer}.links select.on{background:#00639c;border-color:#00639c;color:#fff}.links select option{background:#fff;color:#1d2330}.links select:focus-visible{outline:2px solid #00639c;outline-offset:1px}.links span.bi{cursor:help;padding:3px 8px;border:1px solid #cfd4dc;border-radius:10px;white-space:nowrap}nav button{margin-right:8px;padding:7px 14px;border:0;border-radius:4px;background:#3a4357;color:#fff;cursor:pointer;font-size:15px}nav button.on{background:#2d6fd6}nav .tg{margin-left:20px;font-size:13px;color:#4a5261}nav .tg button{margin-right:4px;padding:5px 10px;font-size:13px}nav button.sm{padding:5px 10px;font-size:13px}nav button:disabled{opacity:.4;cursor:default}
#app{display:flex;gap:32px;align-items:flex-start}#side{flex:0 0 min(380px,30vw);min-width:260px}#main{flex:1 1 0;min-width:0}
#side{font:13px/1.4 system-ui,-apple-system,"Segoe UI",Roboto,"Noto Sans",sans-serif;color:#1d2330;overflow-y:auto;padding-right:6px}
h1{margin:0 0 14px;font-size:17px;line-height:1.3;font-weight:650;color:#1d2330}
#side .sc{font-size:12px;color:#4a5261;margin:0 0 2px;overflow-wrap:anywhere}
#side .big{font-size:34px;line-height:1.1;font-weight:700;font-variant-numeric:tabular-nums;white-space:nowrap}#side .big small{font-size:14px;font-weight:600;margin-left:8px;color:#2b3342}
#side .sub{margin:4px 0 0;color:#4a5261;font-variant-numeric:tabular-nums}#side .sub span{white-space:nowrap}
#side .bar{display:flex;height:10px;margin:10px 0 0;border:1px solid #5b6472;border-radius:2px;overflow:hidden;background:#fff}#side .bar i{display:block;min-width:2px}
#side h2,#side summary{margin:20px 0 6px;padding-bottom:4px;border-bottom:1px solid #cfd4dc;font-size:11px;line-height:1.4;font-weight:700;letter-spacing:.06em;text-transform:uppercase;color:#4a5261}
#side summary{cursor:pointer}#side summary span{font-weight:400;letter-spacing:0;text-transform:none;margin-left:6px}
#side table{width:100%%;border-collapse:collapse}#side th,#side td{padding:4px 0 4px 10px;text-align:left;vertical-align:top;font-weight:400}#side th:first-child,#side td:first-child{padding-left:0}
#side thead th{font-size:11px;color:#4a5261;padding-top:0;padding-bottom:2px;vertical-align:bottom}#side tbody tr+tr>*{border-top:1px solid #e1e4ea}
#side .n{text-align:right;white-space:nowrap;font-variant-numeric:tabular-nums}#side td small{display:block;font-size:12px;line-height:1.35;color:#4a5261}#side td b{font-weight:600}
#side .sw{display:block;width:14px;height:14px;margin-top:2px;border:1px solid #5b6472;border-radius:2px}#side td.w{width:14px}#side tr.sub2 td{border-top:0;padding-top:0}
#side .hint{margin:0 0 4px;font-size:12px;color:#4a5261}#side summary:focus-visible{outline:2px solid #00639c;outline-offset:1px}
#side tr.sf td{cursor:pointer}#side tr.sf.on td{background:#00639c;color:#fff}#side tr.sf.on small{color:#e6eef5}#side button.rb{all:unset;cursor:pointer;font-weight:700}#side button.rb:focus-visible{outline:2px solid #00639c;outline-offset:2px}#side button.clr{margin-left:8px;font:inherit;font-size:11px;text-transform:none;letter-spacing:0;padding:0 6px;border:1px solid #5b6472;border-radius:3px;background:#fff;cursor:pointer}a.pl{}.links .pt{display:inline-flex;align-items:center;flex:none;margin:0 1px}.links button.pb{font:inherit;font-weight:650;color:#00639c;background:none;border:0;border-radius:3px;padding:2px 3px 2px 6px;cursor:pointer}.links button.pb:hover{text-decoration:underline}.links button.pb.on{background:#00639c;color:#fff}.links button.pb:disabled{opacity:.5;cursor:default}.links a.pl{padding:2px 4px;font-size:12px}.links button.pclr{flex:none;font:inherit;border:1px solid #5b6472;border-radius:3px;background:#fff;padding:0 6px;margin-left:6px;cursor:pointer}#pf tr.on td{background:#00639c;color:#fff;font-weight:600}#pf td:first-child{padding-left:6px}#pf td:last-child{padding-right:6px}
#side tr.g th{padding-top:7px;padding-bottom:0;font-weight:600}#side tr.g+tr td{border-top:0}#side td.v{white-space:nowrap;font-variant-numeric:tabular-nums;padding-left:10px}#side td.m{color:#4a5261;font-size:12px}
#side ul{margin:0;padding:0 0 0 16px}#side li{margin:0 0 6px;font-size:12px;line-height:1.45;color:#2b3342}
#cr{margin:0 0 12px;font-size:17px;line-height:1.4;min-height:24px}#cr a{color:#2d6fd6;cursor:pointer;text-decoration:underline}#cr b{color:#1d2330}
#tip{position:fixed;display:none;max-width:min(620px,90vw);background:#10151f;color:#f2f4f8;font:13px/1.4 monospace;white-space:pre-wrap;word-break:break-word;padding:9px 11px;border-radius:4px;pointer-events:none;z-index:9;box-shadow:0 2px 8px #0006}
svg{display:block}.note{margin-top:16px;font-size:13px;color:#555}
@media (max-width:1100px){#app{display:block}#side{min-width:0;margin-bottom:20px}}:root.sl-theme-dark{color-scheme:dark}:root.sl-theme-dark body{background:#111418;color:#e8eaee}:root.sl-theme-dark .links{background:#1a1e24;border-bottom-color:#353c47}:root.sl-theme-dark .links a,:root.sl-theme-dark .links button.pb{color:#56B4E9}:root.sl-theme-dark .links a.on,:root.sl-theme-dark .links button.pb.on,:root.sl-theme-dark .links select.on{background:#56B4E9;border-color:#56B4E9;color:#111418}:root.sl-theme-dark .links i.sep{background:#353c47}:root.sl-theme-dark .links span,:root.sl-theme-dark .links label.pf{color:#a9b1bd}:root.sl-theme-dark .links select,:root.sl-theme-dark .links button.pclr,:root.sl-theme-dark #side button.clr,:root.sl-theme-dark .links button.thm{background:#242a32;color:#e8eaee;border-color:#7f8896}:root.sl-theme-dark .links select option{background:#242a32;color:#e8eaee}:root.sl-theme-dark #side,:root.sl-theme-dark h1,:root.sl-theme-dark #cr b,:root.sl-theme-dark #side li,:root.sl-theme-dark #side .big small{color:#e8eaee}:root.sl-theme-dark #side .sc,:root.sl-theme-dark #side .sub,:root.sl-theme-dark #side thead th,:root.sl-theme-dark #side td small,:root.sl-theme-dark #side .hint,:root.sl-theme-dark #side td.m,:root.sl-theme-dark #side h2,:root.sl-theme-dark #side summary,:root.sl-theme-dark .note{color:#a9b1bd}:root.sl-theme-dark #side .bar{background:#242a32;border-color:#7f8896}:root.sl-theme-dark #side .sw{border-color:#7f8896}:root.sl-theme-dark #side h2,:root.sl-theme-dark #side summary{border-bottom-color:#353c47}:root.sl-theme-dark #side tbody tr+tr>*{border-top-color:#2a3039}:root.sl-theme-dark #side tr.sf.on td,:root.sl-theme-dark #pf tr.on td{background:#56B4E9;color:#111418}:root.sl-theme-dark #side tr.sf.on small{color:#1a1e24}:root.sl-theme-dark #side summary:focus-visible,:root.sl-theme-dark #side button.rb:focus-visible,:root.sl-theme-dark .links select:focus-visible{outline-color:#56B4E9}:root.sl-theme-dark #cr a{color:#56B4E9}:root.sl-theme-dark #tip{background:#242a32;color:#e8eaee;border:1px solid #7f8896}:root.sl-theme-dark #map rect[fill="#F4F5F7"]{fill:#111418}:root.sl-theme-dark #map rect[stroke="#10151f"]{stroke:#e8eaee}:root.sl-theme-dark #map rect[stroke="#fff"]{stroke:#111418}.links button.thm{flex:none;margin-left:8px;font:inherit;font-weight:600;padding:1px 8px;border:1px solid #5b6472;border-radius:3px;background:#fff;color:#1d2330;cursor:pointer}
</style><script data-theme>(function(){var t='auto';try{t=localStorage.getItem('nx-theme')||'auto';}catch(e){}if(t==='dark'||(t==='auto'&&window.matchMedia&&matchMedia('(prefers-color-scheme:dark)').matches))document.documentElement.classList.add('sl-theme-dark');})();</script></head><body>
%(links)s<nav id="nav"></nav><div id="app"><div id="side"><div id="hd"></div><div id="lg"></div></div><div id="main"><div id="cr"></div><div id="mb"><svg id="map" xmlns="http://www.w3.org/2000/svg" font-family="Helvetica,Arial,sans-serif"></svg></div></div></div>
<div class="note">Local only. Names come from the user's own dump: do not publish or commit. Click a cell to zoom in; Esc or the browser back button goes up. Small cells are grouped into one "other" cell per block (hover for the members, click to zoom into them).</div><div id="tip"></div><script data-theme>(function(){function get(){try{return localStorage.getItem("nx-theme")||"auto";}catch(e){return "auto";}}function apply(){var t=get(),d=t==="dark"||(t==="auto"&&window.matchMedia&&matchMedia("(prefers-color-scheme:dark)").matches);var was=document.documentElement.classList.contains("sl-theme-dark");document.documentElement.classList.toggle("sl-theme-dark",d);if(b)b.textContent="Theme: "+t;if(window.__thm&&was!==d)location.reload();window.__thm=1;}var L=document.querySelector(".links"),b=null;if(L){b=document.createElement("button");b.type="button";b.className="thm";L.appendChild(b);b.addEventListener("click",function(){var o=["auto","light","dark"],t=get();try{localStorage.setItem("nx-theme",o[(o.indexOf(t)+1)%%3]);}catch(e){}apply();});}if(window.matchMedia)matchMedia("(prefers-color-scheme:dark)").addEventListener("change",apply);apply();})();</script>
<script type="application/octet-stream" id="D">%(data)s</script>
<script>
var ZM='bytes',ZMS='bytes',GM=0,UN=0,DESC={},STAT={},D,S,G,PP,ST,COL,LAB,SL,FG,OPEN={lb:window.innerWidth>1100,nt:false},SCR=0,PN=[],LIBS=[],PF=0,V=0,P=[],shown=[],FS=14,GUT=2,PT=6,DARK='#1A1A1A',LIGHT='%(light)s',HATCH2='#D7EFE0',W=1200,H=700,MINH=320,redo=0;
var svg=document.getElementById('map'),tip=document.getElementById('tip'),mb=document.getElementById('mb'),cv=document.createElement('canvas').getContext('2d');
function esc(s){return String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;');}
function fmt(x){return String(x).replace(/\B(?=(\d{3})+(?!\d))/g,',');}
function pc(a,b){if(!b)return '0%%';var p=100*a/b;return (p>0&&p<1?p.toFixed(3):p.toFixed(1))+'%%';}
function lin(c){c/=255;return c<=0.04045?c/12.92:Math.pow((c+0.055)/1.055,2.4);}
function lum(h){return 0.2126*lin(parseInt(h.substr(1,2),16))+0.7152*lin(parseInt(h.substr(3,2),16))+0.0722*lin(parseInt(h.substr(5,2),16));}
function con(a,b){var x=lum(a),y=lum(b);if(x<y){var t=x;x=y;y=t;}return (x+0.05)/(y+0.05);}
function worst(f,fills){var m=99,i;for(i=0;i<fills.length;i++)m=Math.min(m,con(f,fills[i]));return m;}
function fgHalo(fills){var f=worst(DARK,fills)>=worst(LIGHT,fills)?DARK:LIGHT;return [f,worst(f,fills)>=4.5?null:(f==DARK?'#FFFFFF':'#10151F')];}
/* data: strings S, name trie (G segments, PP parents), records: group [0,name,kids,x,og] leaf [1,tid,z,s|cand<<3,cnt,nso,addr,tail,mod,label] other [2,-1,head,parentTotal,what,members]: ONE group-like node per group, members carry their own states */
function full(t){var a=[];while(t>=0){a.push(G[t]);t=PP[t];}return a.reverse().join('::');}
function splitLast(d){var depth=0,i,last=0,ch;for(i=0;i<d.length;i++){ch=d.charAt(i);if(ch=='<'||ch=='['||ch=='(')depth++;else if((ch=='>'||ch==']'||ch==')')&&depth>0)depth--;if(depth==0&&d.substr(i,2)=='::'){last=i+2;i++;}}return d.substr(last);}
function defLab(d){var l=splitLast(d),dp=0,i,ch;for(i=0;i<l.length;i++){ch=l.charAt(i);if(ch=='<'||ch=='[')dp++;else if((ch=='>'||ch==']')&&dp>0)dp--;else if(ch=='('&&dp==0)return l.substr(0,i);}return l;}
function mkLeaf(r){var d=full(r[1]),ca=(r[3]&7)==4&&(r[3]>>3)>0,ef=+r[12]||0;return {cb:ca?r[2]:0,cc:ca?r[4]:0,ce:ca?ef:0,e:ef,zb:(ef||(r[3]&7)==5)?0:r[2],pm:r[11]|0,r:r,z:r[2],s:r[3]&7,cnt:r[4],n:r[9]>=0?S[r[9]]:defLab(d),d:d,mod:r[8]>=0?S[r[8]]:''};}
function expand(c){if(c[0]==1)return mkLeaf(c);
 if(c[0]==2){var m=[],i;for(i=0;i<c[5].length;i++){var l=mkLeaf(c[5][i]);if(c[5][i][10]>=0)l.d=S[c[5][i][10]]+l.d;m.push(l);}
  return mkOther(m,S[c[2]],c[3],S[c[4]]);}
 var n={n:c[1],k:[],x:c[3]>=0?S[c[3]]:'',og:c[4],gm:c[5]|0},i2;for(i2=0;i2<c[2].length;i2++)n.k.push(expand(c[2][i2]));
 return aggG(n);}
/* group totals: b bytes, c functions, e effort (estimate) per state; zb = bytes with zero effort (stays lifted by design, tier D, game code); cb/cc/ce = candidate share */
function aggG(n){var i,j,k;n.b=[0,0,0,0,0,0,0];n.c=[0,0,0,0,0,0,0];n.e=[0,0,0,0,0,0,0];n.zb=0;n.cb=0;n.cc=0;n.ce=0;
 for(i=0;i<n.k.length;i++){k=n.k[i];if(k.z!==undefined){n.b[k.s]+=k.z;n.c[k.s]+=k.cnt;n.e[k.s]+=k.e;}else{for(j=0;j<7;j++){n.b[j]+=k.b[j];n.c[j]+=k.c[j];n.e[j]+=k.e[j];}}n.zb+=k.zb;n.cb+=k.cb;n.cc+=k.cc;n.ce+=k.ce;}return agg(n,n.k);}
/* the map without the game-code module (Show game code off) and / or the unnamed-internal-code group (gm flag 1 = game, 2 = unnamed): same children, totals recomputed; RR[GM+2*UN] */
function mkR(r,g,u){var k=r.k.filter(function(x){return !x.gm||((x.gm&1)&&g)||((x.gm&2)&&u);});if(k.length==r.k.length)return r;return aggG({n:r.n,k:k,x:r.x,og:r.og,gm:0});}
function mkR0(r){return mkR(r,0,0);}
/* size measure (Size by): bytes | count (functions) | effort (estimate) */
function zeff(){var sm=D.views[V].sum||{};return sm.kind=='svc'?'bytes':ZMS;}
function lv(c){return ZM=='count'?c.cnt:ZM=='effort'?c.e:c.z;}
function A(n){return ZM=='count'?n.c:ZM=='effort'?n.e:n.b;}
function cmv(n){return ZM=='count'?n.cc:ZM=='effort'?n.ce:n.cb;}
function mf(x){return ZM=='effort'?x.toFixed(1):fmt(Math.round(x));}
var MU={bytes:'bytes',count:'functions',effort:'effort units (estimate)'};
/* port sets: pm = bit mask of ports (bit i = D.ports[i]), pb = bytes per port (leaf bytes at the mean size over the ports that have it) */
function agg(n,ch){var NP=PN.length,i,j,pb=[];for(i=0;i<NP;i++)pb.push(0);n.pm=0;if(NP)for(j=0;j<ch.length;j++){var k=ch[j];n.pm|=k.pm|0;if(k.pb){for(i=0;i<NP;i++)pb[i]+=k.pb[i];}else for(i=0;i<NP;i++)if((k.pm>>i)&1)pb[i]+=k.z;}n.pb=pb;return n;}
function popc(m){var c=0;while(m){c+=m&1;m>>=1;}return c;}
function pnames(m){var r=[],i;for(i=0;i<PN.length;i++)if((m>>i)&1)r.push(PN[i]);return r;}
function portTip(c,modn){if(PN.length<2||!c.pm)return '';var L=['','Used by '+popc(c.pm)+' of '+PN.length+' ports: '+pnames(c.pm).join(', ')],i,q=[];
 if(c.z===undefined){for(i=0;i<PN.length;i++)if(c.pb[i])q.push([c.pb[i],PN[i]]);q.sort(function(a,b){return b[0]-a[0];});L.push('bytes per port (mean-size basis): '+q.map(function(x){return x[1]+' '+fmt(x[0]);}).join(', '));}
 var lm=(modn||'').toLowerCase(),li=[],g={},j;if(lm)for(i=0;i<LIBS.length;i++){if(lm.indexOf(LIBS[i][0].toLowerCase())>=0||LIBS[i][0].toLowerCase().indexOf(lm)>=0){(g[LIBS[i][0]]=g[LIBS[i][0]]||[]).push(LIBS[i][1]+' ('+pnames(LIBS[i][2]).join(', ')+')');}}
 for(j in g)li.push(j+' '+g[j].join('; '));if(li.length)L.push('libsig versions: '+li.join(' | '));
 L.push('Membership is by symbol names in each port dump: stripped ports (some A64, the A32 ones) can hide middleware, so "not listed" is not "not used".');return L.join('\n');}
var CDEF='',CHKBG='';
function isCand(c){return c.s==4&&c.r&&(c.r[3]>>3)>0;}
function swbg(s){return s==1?'repeating-linear-gradient(45deg,'+COL[0]+' 0 3px,'+HATCH2+' 3px 6px)':COL[s];}
function size(n){if(n.z!==undefined)return lv(n);var a=A(n);return a[0]+a[1]+a[2]+a[3]+a[4]+a[5]+a[6];}
function leafTip(c){var r=c.r,L;if(r[5]>=0)L=[c.d,'module: '+c.mod,'guest bytes: '+fmt(r[2])+'   ('+S[r[5]]+' @ 0x'+r[6].toString(16)+')','state: '+(c.s==3?'STAYS LIFTED BY DESIGN':ST[c.s].toUpperCase())+((r[3]>>3)?' (candidate: host-native version likely)':'')].concat(S[r[7]].split('\n'),['effort (estimate): '+(c.e?c.e.toFixed(2):'0 (stays lifted)')]);
 else L=[c.d].concat(S[r[7]]===''?[]:S[r[7]].split('\n'));return L.join('\n');}
function squarify(items,x,y,w,h){var out=[],tot=0,i;for(i=0;i<items.length;i++)tot+=items[i][0];
 if(tot<=0||w<=0||h<=0)return out;var k=w*h/tot,it=[];for(i=0;i<items.length;i++)it.push([items[i][0]*k,items[i][1]]);
 function worstr(row,side){var s=0,j,m=0;for(j=0;j<row.length;j++)s+=row[j][0];for(j=0;j<row.length;j++){var a=row[j][0],r=Math.max(side*side*a/(s*s),s*s/(side*side*a));if(r>m)m=r;}return m;}
 i=0;while(i<it.length){var side=Math.min(w,h),row=[it[i]];i++;
  while(i<it.length){var t=row.concat([it[i]]);if(worstr(t,side)<=worstr(row,side)){row=t;i++;}else break;}
  var s=0,j;for(j=0;j<row.length;j++)s+=row[j][0];
  if(w>=h){var cw=s/h,cy=y;for(j=0;j<row.length;j++){var ch=row[j][0]/cw;out.push([x,cy,cw,ch,row[j][1]]);cy+=ch;}x+=cw;w-=cw;}
  else{var ch2=s/w,cx=x;for(j=0;j<row.length;j++){var cw2=row[j][0]/ch2;out.push([cx,y,cw2,ch2,row[j][1]]);cx+=cw2;}y+=ch2;h-=ch2;}}
 return out;}
var DPR=1;function sn(v){return Math.round(v*DPR)/DPR;}
function layout(items,x,y,w,h){var r=squarify(items,x,y,w,h),o=[],i;for(i=0;i<r.length;i++){var x0=sn(r[i][0]),y0=sn(r[i][1]),x1=sn(r[i][0]+r[i][2]),y1=sn(r[i][1]+r[i][3]);o.push([x0,y0,x1-x0,y1-y0,r[i][4]]);}return o;}
function body(r){var gi=Math.min(GUT/2,r[2]/3,r[3]/3);return [r[0]+gi,r[1]+gi,r[2]-2*gi,r[3]-2*gi];}
function tw(s){cv.font=FS+'px Helvetica,Arial,sans-serif';return cv.measureText(s).width*1.03;}
function bnd(t){var r=[],i,a,b;for(i=1;i<t.length;i++){a=t.charAt(i-1);b=t.charAt(i);if(a==' '||a=='_'||(a==':'&&t.substr(i-2,2)=='::')||(/[a-z0-9]/.test(a)&&/[A-Z]/.test(b)))r.push(i);}return r;}
function ell(t,aw){var k,c;if(tw(t)<=aw)return t;for(k=t.length-1;k>2;k--){c=t.substr(0,k).replace(/\s+$/,'')+'…';if(tw(c)<=aw)return c;}return '';}
function fit(name,prog,w,h,lines){var aw=w-2*PT,pitch=FS+3,two,b,bs,i,l2,e;
 if(aw<tw('abc…')||h<FS+8)return [];two=lines>1&&h>=2*pitch+8;
 if(prog){if(tw(name+'  '+prog)<=aw)return [name+'  '+prog];if(two&&tw(name)<=aw)return tw(prog)<=aw?[name,prog]:[name];}
 if(tw(name)<=aw)return [name];
 if(two){bs=bnd(name);for(i=bs.length-1;i>=0;i--){b=bs[i];if(tw(name.substr(0,b).replace(/\s+$/,''))<=aw){l2=ell(name.substr(b).replace(/^\s+/,''),aw);if(l2)return [name.substr(0,b).replace(/\s+$/,''),l2];break;}}}
 e=ell(name,aw);return e?[e]:[];}
function lab(x,y,ls,fg,halo){var r='',i,ty;for(i=0;i<ls.length;i++){ty=y+4+FS+i*(FS+3);r+='<text x="'+(x+PT).toFixed(2)+'" y="'+ty.toFixed(2)+'" font-size="'+FS+'" fill="'+fg+'"'+(halo?' stroke="'+halo+'" stroke-width="3" paint-order="stroke"':'')+' pointer-events="none">'+esc(ls[i])+'</text>';}return r;}
function fillsOf(j){return j==1?[COL[1],HATCH2]:[COL[j]];}
function modInfo(m){var o=[],q=DESC[m];if(q)o.push('What it is: '+q[0]+(q[1]?' (unsure)':''));if(STAT[m])o.push('Status: '+STAT[m]);return o;}
function nodeTip(n,pth,parent){var z=size(n),L=[pth.slice(1).join(' > ')||n.n,'guest bytes: '+fmt(z)+' ('+pc(z,parent)+' of the level above), functions: '+fmt(n.c.reduce(function(a,b){return a+b;},0))],i;
 for(i=0;i<6;i++)if(n.c[i])L.push('  '+LAB[i]+': '+fmt(n.b[i])+' bytes ('+pc(n.b[i],z)+'), '+fmt(n.c[i])+' fn');
 L.push('re-implemented (green): '+pc(n.b[0],z)+(n.b[1]?'   pending: '+pc(n.b[1],z):''));var ez=n.e[0]+n.e[1]+n.e[2]+n.e[3]+n.e[4]+n.e[5]+n.e[6];L.push('effort (estimate): '+ez.toFixed(1)+' units, done (green) '+pc(n.e[0],ez)+'; stays lifted by design or bypassed: 0 effort ('+fmt(n.zb)+' bytes)');var mi=modInfo(pth.length>1?pth[1]:n.n);for(i=0;i<mi.length;i++)L.splice(1+i,0,mi[i]);if(n.x)L.push(n.x);L.push('(click to zoom in)');return L.join('\n');}
function baseRoot(){var v=D.views[V];return v.RR[GM+2*UN];}
function so(n){return n.src||n;}
function keepLeaf(c){return (!PF||V!=0||(c.pm&PF))&&(!SF.length||sfLeaf(c));}
/* filters re-lay out the map: non-matching leaves are removed, group totals recomputed, empty groups dropped (clones carry src = the original node) */
function filtN(n){var k,i,r,same;
 if(n.z!==undefined)return keepLeaf(n)?n:null;
 k=[];same=true;for(i=0;i<n.k.length;i++){r=filtN(n.k[i]);if(r){k.push(r);if(r!==n.k[i])same=false;}else same=false;}
 if(!k.length)return null;if(same)return n;
 if(n.o){r=mkOther(k,n.hd,n.pt,n.wh);r.src=so(n);return r;}
 return aggG({n:n.n,k:k,x:n.x,og:n.og,gm:n.gm,src:so(n)});}
/* small-item bucketing, the same rules as bucket_tree (python): bytes, thresholds from the blob (D.bk), on the filtered tree */
function nb(n){return n.z!==undefined?n.z:n.b[0]+n.b[1]+n.b[2]+n.b[3]+n.b[4]+n.b[5]+n.b[6];}
function leavesOf(n,out){var i;if(n.z!==undefined){out.push(n);return;}for(i=0;i<n.k.length;i++)leavesOf(n.k[i],out);}
function mkOther(m,hd,pt,wh){var cn=0,z=0,i,s2,L,n;for(i=0;i<m.length;i++){cn+=m[i].cnt;z+=m[i].z;}
 n=aggG({n:'other ('+cn+')',k:m,o:1,hd:hd,pt:pt,wh:wh,x:''});
 s2=m.slice().sort(function(a,b){return b.z-a.z;});L=['OTHER '+hd+': '+fmt(cn)+' functions, '+fmt(z)+' bytes ('+pc(z,pt)+' of '+wh+')','largest '+Math.min(30,s2.length)+':'];
 for(i=0;i<s2.length&&i<30;i++)L.push('  '+s2[i].d+'  '+fmt(s2[i].z)+' B');if(s2.length>30)L.push('+'+fmt(s2.length-30)+' more');
 n.x=L.join('\n');return n;}
function ogTip(small,tot){var bb=[0,0,0,0,0,0,0],cc=[0,0,0,0,0,0,0],i,j,mem=[],sz=0,ls,s2;for(i=0;i<small.length;i++)leavesOf(small[i],mem);
 for(i=0;i<mem.length;i++){bb[mem[i].s]+=mem[i].z;cc[mem[i].s]+=mem[i].cnt;sz+=mem[i].z;}
 ls=['OTHER MODULES: '+small.length+' modules under '+D.bk.mm+'%% of the total bytes','guest bytes: '+fmt(sz)+' ('+pc(sz,tot)+' of the total), functions: '+fmt(cc[0]+cc[1]+cc[2]+cc[3]+cc[4]+cc[5]+cc[6])];
 for(i=0;i<6;i++)if(cc[i])ls.push('  '+(ST[i]+'        ').substr(0,8)+' '+fmt(bb[i])+' bytes ('+pc(bb[i],sz)+'), '+fmt(cc[i])+' fn');
 s2=small.slice().sort(function(a,b){return nb(b)-nb(a);});ls.push('largest '+Math.min(30,small.length)+' modules:');
 for(j=0;j<s2.length&&j<30;j++)ls.push('  '+s2[j].n+'  '+fmt(nb(s2[j]))+' B  done '+(s2[j].b?pc(s2[j].b[0]+s2[j].b[1],nb(s2[j])):''));
 if(s2.length>30)ls.push('+'+(s2.length-30)+' more');return ls.join('\n');}
function bkt(n,top,path){var BK=D.bk,tot=nb(n),i,k,cands,small=[],acc=0,cap,thr,ppb,keep,set,where=path.join(' > ')||'all modules',mem;
 if(top)for(i=0;i<n.k.length;i++)if(n.k[i].gm)tot-=nb(n.k[i]);tot=tot||1;
 ppb=BK.w*BK.h/tot;thr=top?BK.mm/100*tot:Math.max(BK.mp/100*tot,BK.px/ppb);cap=BK.om/100*tot;
 cands=n.k.filter(function(x){return nb(x)<thr&&!x.gm;}).sort(function(a,b){return nb(a)-nb(b);});
 for(i=0;i<cands.length;i++){if(acc+nb(cands[i])>cap)break;small.push(cands[i]);acc+=nb(cands[i]);}
 set=new Set(small);keep=n.k.filter(function(x){return !set.has(x);});
 function sub(x,p){return x.k&&!x.og&&!x.gm?bkt(x,false,p):x;}
 if(small.length>1){
  if(top){var og=small.map(function(x){return sub(x,path.concat(['other modules',x.n]));});keep.push(aggG({n:'other modules',k:og,x:ogTip(small,tot),og:1}));}
  else if(n.o&&small.length>=n.k.length)keep=keep.concat(small);/* re-bucketing an other must shrink the set */
  else{mem=[];for(i=0;i<small.length;i++)leavesOf(small[i],mem);keep.push(mkOther(mem,'in '+where,tot,'the node'));}
 }else keep=keep.concat(small);
 keep=keep.map(function(x){return x.og?x:sub(x,path.concat([nm(x)]));});
 return aggG({n:n.n,k:keep,x:n.x,og:n.og,gm:n.gm,o:n.o,hd:n.hd,pt:n.pt,wh:n.wh,src:so(n)});}
function rootOf(){var v=D.views[V],b=baseRoot(),key=GM+'.'+UN+'|'+(V==0?PF:0)+'|'+SF.join(','),r,bk=D.bk&&D.bk.on&&(v.sum||{}).kind=='sdk';
 if(!bk&&!(V==0&&PF)&&!SF.length)return b;v.fc=v.fc||{};
 if(!(key in v.fc)){r=(PF&&V==0)||SF.length?filtN(b):b;if(!r)r=aggG({n:b.n,k:[],x:b.x,gm:0,src:b});else if(bk)r=bkt(r,true,[]);v.fc[key]=r;}
 return v.fc[key];}
/* run a state change (filters, game toggle) and keep the drill path where the node still exists, else the nearest surviving ancestor */
function applyChange(fn){var old=rootOf(),oldP=P,n0=old,n1,np=[],i,j,q,kid;fn();n1=rootOf();
 for(i=0;i<oldP.length;i++){kid=n0.k&&n0.k[oldP[i]];if(!kid||kid.z!==undefined)break;j=-1;for(q=0;q<n1.k.length;q++)if(so(n1.k[q])===so(kid)||(kid.og&&n1.k[q].og)||(kid.o&&n1.k[q].o)){j=q;break;}if(j<0)break;np.push(j);n0=kid;n1=n1.k[j];}
 P=np;}
function fixP(){var n=rootOf(),i,np=[];for(i=0;i<P.length;i++){if(!n.k||!n.k[P[i]]||n.k[P[i]].z!==undefined)break;np.push(P[i]);n=n.k[P[i]];}P=np;}
function cur(){var n=rootOf(),i;for(i=0;i<P.length;i++)n=n.k[P[i]];return n;}
function nm(n){return n.o?'other':n.n;}
function nkey(n){return n.o?'~other':n.n;}
function names(){var n=rootOf(),r=[n.n],i;for(i=0;i<P.length;i++){n=n.k[P[i]];r.push(nm(n));}return r;}
function measure(){var side=document.getElementById('side'),wide=window.innerWidth>1100;side.style.maxHeight='';var bs=getComputedStyle(document.body),pad=(parseFloat(bs.paddingTop)||0)+(parseFloat(bs.paddingBottom)||0),
 nt=document.querySelector('.note'),nav=document.getElementById('nav'),cr=document.getElementById('cr'),
 top=(document.querySelector('.links')?document.querySelector('.links').offsetHeight+8:0)+nav.offsetHeight+(parseFloat(getComputedStyle(nav).marginBottom)||0)+cr.offsetHeight+(parseFloat(getComputedStyle(cr).marginBottom)||0),
 bot=nt.offsetHeight+(parseFloat(getComputedStyle(nt).marginTop)||0),above=wide?0:side.offsetHeight+(parseFloat(getComputedStyle(side).marginBottom)||0);
 W=Math.max(320,Math.floor(mb.clientWidth));DPR=window.devicePixelRatio||1;
 H=Math.max(MINH,Math.floor(window.innerHeight-pad-top-bot-above-2));
 svg.setAttribute('width',W);svg.setAttribute('height',H);svg.setAttribute('viewBox','0 0 '+W+' '+H);
 /* wide: the summary panel scrolls inside the map's height, the page itself does not grow */
 side.style.maxHeight=wide?(H+cr.offsetHeight+(parseFloat(getComputedStyle(cr).marginBottom)||0))+'px':'';side.scrollTop=SCR;}
function filtLine(){var on=(PF&&V==0)||SF.length;if(!on)return '<div class="hint" id="fl" style="visibility:hidden" aria-hidden="true">Filtered: 0 of 0 bytes shown <button class="clr" type="button" tabindex="-1">clear filters</button></div>';var b=baseRoot(),r=rootOf();return '<div class="hint" id="fl">Filtered: '+fmt(r.b[0]+r.b[1]+r.b[2]+r.b[3]+r.b[4]+r.b[5]+r.b[6])+' of '+fmt(b.b[0]+b.b[1]+b.b[2]+b.b[3]+b.b[4]+b.b[5]+b.b[6])+' bytes shown <button class="clr" type="button" data-clrall="1">clear filters</button></div>';}
/* effort and game-code lines of the summary panel */
function extraPanel(n,a,z,svc){var o=[],r1,r0,g,gb,sb,by,ta,e0,ez,sm0=D.views[V].sum||{};
 if(svc)return '';
 if(ZM=='effort'){ez=n.e[0]+n.e[1]+n.e[2]+n.e[3]+n.e[4]+n.e[5]+n.e[6];
  o.push('<h2>Effort (estimate)</h2><div class="hint">'+pc(n.e[0],ez)+' of the estimated effort is done (green)'+(n.e[1]?', plus '+pc(n.e[1],ez)+' pending (hatched)':'')+'. Effort = tier weight x (imported ? 1 : 0.1) x ports factor x oracle factor; every number here is an estimate.</div>');
  o.push('<div class="hint">Stays lifted by design or bypassed: 0 effort ('+fmt(n.zb)+' bytes), not drawn.</div>');}
 if(sm0.unn&&V==0&&!P.length)o.push('<div class="hint" id="un">Unnamed internal code: '+fmt(sm0.unn.b)+' bytes ('+pc(sm0.unn.b,sm0.unn.t)+' of SDK text) in '+sm0.unn.n+' modules.</div>');
 if(GM){r1=D.views[V].RR[1];r0=D.views[V].R0;g=r1.b[0]+r1.b[1]+r1.b[2]+r1.b[3]+r1.b[4]+r1.b[5]-(r0.b[0]+r0.b[1]+r0.b[2]+r0.b[3]+r0.b[4]+r0.b[5]);
  by=r0.b[6];sb=r0.b[0]+r0.b[1]+r0.b[2]+r0.b[3]+r0.b[4]+r0.b[5];ta=g+sb;
  if(g>0&&ta>0){o.push('<h2>Game code vs SDK</h2><table><tbody><tr><td>Game code</td><td class="n"><b>'+fmt(g)+'</b><small>'+pc(g,ta)+' of all lifted code (bytes)</small></td></tr>'+
   '<tr><td>SDK code</td><td class="n"><b>'+fmt(sb)+'</b><small>'+pc(sb,ta)+' of all lifted code</small></td></tr>'+
   '<tr><td>SDK native / pending / still lifted</td><td class="n"><b>'+pc(r0.b[0],sb)+' / '+pc(r0.b[1],sb)+' / '+pc(r0.b[2]+r0.b[3]+r0.b[4],sb)+'</b><small>still lifted = partial + by design + unimplemented</small></td></tr>'+(by>0?'<tr><td>Bypassed / not used</td><td class="n"><b>'+fmt(by)+'</b><small>in the dump but never run, not lifted code: not in the shares above</small></td></tr>':'')+'</tbody></table>'+
   '<div class="hint">Unlifts remove '+pc(r0.b[0],ta)+' of all lifted code (guest bytes; a proxy for build time)'+(r0.b[1]?', '+pc(r0.b[0]+r0.b[1],ta)+' with the pending ones':'')+'. Combined map: game code is the mean over ports.</div>');}}
 return o.join('');}
function chrome(){var pth=names(),vw=D.views[V],i;
 var cr=['<a data-up="0">'+esc(pth[0])+'</a>'];for(i=1;i<pth.length;i++)cr.push(i==pth.length-1?'<b>'+esc(pth[i])+'</b>':'<a data-up="'+i+'">'+esc(pth[i])+'</a>');
 document.getElementById('cr').innerHTML=cr.join(' &gt; ')+(P.length?'  &nbsp;(Esc: up)':'');
 ZM=zeff();var n=cur(),a=A(n),z=size(n),fn=0,sm=vw.sum||{},root=!P.length,svc=sm.kind=='svc',FW=svc?'commands':'functions',o=[],k,s,q,el,ids=['lb','nt'];
 for(k=0;k<ids.length;k++){el=document.getElementById(ids[k]);if(el)OPEN[ids[k]]=el.open;}
 SCR=document.getElementById('side').scrollTop;for(k=0;k<6;k++)fn+=n.c[k];
 document.getElementById('hd').innerHTML='<h1>'+esc(vw.title)+'</h1>';
 o.push('<div class="sc">'+(root?(svc?'All services':'Whole SDK')+(sm.mods?' · '+fmt(sm.mods)+(svc?' services':' modules'):''):esc(pth.slice(1).join(' > ')))+'</div>');
 o.push('<div class="big">'+pc(a[0],z)+'<small>'+(svc?'implemented':'re-implemented')+(ZM=='effort'?' of the estimated effort':ZM=='count'?' of the functions':'')+'</small></div>');
 o.push(filtLine());
 o.push('<div class="sub"><span>'+mf(a[0])+' of '+mf(z)+' '+MU[ZM]+'</span> · <span>'+(ZM=='count'?fmt(n.b[0])+' of '+fmt(n.b[0]+n.b[1]+n.b[2]+n.b[3]+n.b[4]+n.b[5]+n.b[6])+' bytes':fmt(n.c[0])+' of '+fmt(fn)+' '+FW)+'</span></div><div class="bar" role="img" aria-label="share of bytes per state">');
 for(k=0;k<vw.states.length;k++){s=vw.states[k];if(s==5&&!UN)continue;if(a[s]>0)o.push('<i title="'+esc(SL[s][0])+' '+pc(a[s],z)+'" style="flex:'+(1000*a[s]/z).toFixed(3)+' 0 0;background:'+swbg(s)+'"></i>');}
 o.push('</div><h2>State'+'<button class="clr" type="button" data-clr="1"'+(SF.length?'':' style="visibility:hidden" tabindex="-1" aria-hidden="true"')+'>clear</button>'+'</h2><div class="hint">Click states to show only those; the map is laid out again from what is left.</div><table><thead><tr><th colspan="2">'+(svc?'sized by handler source bytes':ZM=='count'?'sized by function count':ZM=='effort'?'sized by effort (estimate)':'sized by guest code bytes')+'</th><th class="n">'+(ZM=='effort'?'effort (est.)':MU[ZM])+'</th><th class="n">'+(ZM=='count'?'bytes':FW)+'</th></tr></thead><tbody>');
 for(k=0;k<vw.states.length;k++){s=vw.states[k];if(s==5&&!UN&&SF.indexOf(ST[5])<0)continue;o.push('<tr class="sf'+(SF.indexOf(ST[s])>=0?' on':'')+'" data-sf="'+ST[s]+'"><td class="w"><i class="sw" style="background:'+swbg(s)+'"></i></td><td><button class="rb" type="button" aria-pressed="'+(SF.indexOf(ST[s])>=0)+'" data-sf="'+ST[s]+'">'+esc(SL[s][0])+'</button>'+(SL[s][1]?'<small>'+esc(SL[s][1])+'</small>':'')+'</td><td class="n"><b>'+pc(a[s],z)+'</b><small>'+mf(a[s])+'</small></td><td class="n">'+fmt(ZM=='count'?n.b[s]:n.c[s])+'</td></tr>');
  if(s==4&&cmv(n))o.push('<tr class="sub2 sf'+(SF.indexOf('cand')>=0?' on':'')+'" data-sf="cand"><td class="w"><i class="sw" style="background:'+CHKBG+'"></i></td><td><button class="rb" type="button" aria-pressed="'+(SF.indexOf('cand')>=0)+'" data-sf="cand">of which candidates</button><small>host-native version likely faster</small></td><td class="n"><b>'+pc(cmv(n),z)+'</b><small>'+mf(cmv(n))+'</small></td><td class="n">'+fmt(ZM=='count'?n.cb:n.cc)+'</td></tr>');}
 o.push('</tbody></table>');
 o.push(extraPanel(n,a,z,svc));
 var nts=(sm.notes||[]).slice();if(ZM=='effort')nts.push('Effort is an estimate from a local tier table (A host library exists 0.2, B thin wrapper over an OS service 0.5, C SDK logic without host equivalent 2, D middleware stays lifted 0), x (imported ? 1 : 0.1) x (1 + 0.1 per extra port) x 0.7 with a behaviour oracle. Intentionally lifted code has effort 0 and is not drawn.');
 if(PN.length>1&&V==0){o.push('<h2>Ports</h2><div class="hint">'+(PF?'Map filtered to '+esc(pnames(PF).join(', '))+': cells none of them use are removed.':'Click ports in the top bar to keep only the cells they use.')+'</div><table id="pf"><thead><tr><th>port</th><th class="n">bytes</th><th class="n">of this view</th></tr></thead><tbody>');
  for(q=0;q<PN.length;q++){var pb=n.pb?n.pb[q]:0;o.push('<tr'+((PF>>q)&1?' class="on"':'')+'><td>'+esc(PN[q])+'</td><td class="n">'+(pb?fmt(pb):'–')+'</td><td class="n">'+(pb?pc(pb,z):'')+'</td></tr>');}
  o.push('</tbody></table>');
  if(LIBS.length){var gl={},go_=[],nm;for(q=0;q<LIBS.length;q++){nm=LIBS[q][0];if(!gl[nm]){gl[nm]=[];go_.push(nm);}gl[nm].push(LIBS[q]);}
   o.push('<details id="lb"'+(OPEN.lb?' open':'')+'><summary>Libraries<span>libsig version hits, '+go_.length+'</span></summary><table><thead><tr><th>version</th><th>ports</th></tr></thead><tbody>');
   for(q=0;q<go_.length;q++){o.push('<tr class="g"><th colspan="2">'+esc(go_[q])+'</th></tr>');for(k=0;k<gl[go_[q]].length;k++){var L=gl[go_[q]][k];o.push('<tr><td class="v">'+esc(L[1])+'</td><td class="m">'+(popc(L[2])==PN.length?'all '+PN.length+' ports':esc(pnames(L[2]).join(', ')))+'</td></tr>');}}
   o.push('</tbody></table></details>');}
  nts.push('Port membership is by symbol names in each port dump: stripped ports (some A64, the A32 ones) can hide middleware, so "not listed" does not mean "not used".');
  nts.push('Per-port bytes count each function at its mean size over the ports that have it.');}
 if(root&&sm.facts&&sm.facts.length){o.push('<h2>Not in the map</h2><table><thead><tr><th></th><th class="n">bytes</th></tr></thead><tbody>');for(k=0;k<sm.facts.length;k++)o.push('<tr><td>'+esc(sm.facts[k][0])+(sm.facts[k][2]?'<small>'+esc(sm.facts[k][2])+'</small>':'')+'</td><td class="n">'+fmt(sm.facts[k][1])+'</td></tr>');o.push('</tbody></table>');}
 if(nts.length){o.push('<details id="nt"'+(OPEN.nt?' open':'')+'><summary>Notes<span>'+nts.length+'</span></summary><ul>');for(k=0;k<nts.length;k++)o.push('<li>'+esc(nts[k])+'</li>');o.push('</ul></details>');}
 document.getElementById('lg').innerHTML=o.join('');
 syncPF();
 var nav=[];for(k=0;k<D.views.length;k++)nav.push('<button class="'+(k==V?'on':'')+'" data-v="'+k+'">'+esc(D.views[k].name)+'</button>');var sv=(vw.sum||{}).kind=='svc',dis=sv?' disabled':'';nav.push('<span class="tg">Size by: '+['bytes|Bytes','count|Functions','effort|Effort'].map(function(x){var p=x.split('|');return '<button class="sm'+(ZM==p[0]?' on':'')+'" data-z="'+p[0]+'" aria-pressed="'+(ZM==p[0])+'"'+dis+'>'+p[1]+'</button>';}).join('')+'</span><span class="tg"><button class="sm'+(GM?' on':'')+'" data-gm="1" aria-pressed="'+(!!GM)+'"'+dis+'>Show game code</button><button class="sm'+(UN?' on':'')+'" data-un="1" aria-pressed="'+(!!UN)+'"'+dis+'>Unnamed internal code</button></span>');
 document.getElementById('nav').innerHTML=nav.join('');}
function draw(){var n=cur(),items=[],i,j,o=[],w0,sz0;
 chrome();measure();w0=mb.clientWidth;n=cur();
 for(i=0;i<n.k.length;i++){sz0=size(n.k[i]);if(ZM=='effort'){if(sz0<=0)continue;}else sz0=Math.max(sz0,1);items.push([sz0,i]);}
 items.sort(function(a,b){return b[0]-a[0];});
 var rc=layout(items,GUT/2,GUT/2,W-GUT,H-GUT);shown=[];
 o.push('<defs>'+CDEF+'<pattern id="hatch" width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(45)"><rect width="6" height="6" fill="'+COL[0]+'"/><rect width="3" height="6" fill="'+HATCH2+'"/></pattern></defs>');
 for(i=0;i<rc.length;i++){var r=rc[i],c=n.k[r[4]],bd=body(r),bx=bd[0],by=bd[1],bw=bd[2],bh=bd[3],leaf=c.z!==undefined,ls,fh,cbv=leaf?cmv(c):0,zv=leaf?lv(c):0;
  shown.push(c);
  if(leaf){o.push('<rect data-i="'+i+'" x="'+(bx+.5).toFixed(2)+'" y="'+(by+.5).toFixed(2)+'" width="'+(bw-1).toFixed(2)+'" height="'+(bh-1).toFixed(2)+'" fill="'+(c.s==1?'url(#hatch)':cbv>=zv&&zv>0?'url(#chk)':COL[c.s])+'" stroke="#fff" stroke-opacity=".6" stroke-width="1"/>');
   if(cbv>0&&cbv<zv)o.push('<rect data-i="'+i+'" x="'+(bx+.5).toFixed(2)+'" y="'+(by+.5).toFixed(2)+'" width="'+((bw-1)*cbv/zv).toFixed(2)+'" height="'+(bh-1).toFixed(2)+'" fill="url(#chk)"/>');
   ls=fit(c.n,null,bw,bh,2);o.push(lab(bx,by,ls,cbv>0&&cbv*2>=zv?DARK:FG[c.s],null));}
  else{var cz=size(c)||1,e=[bx],cum=0,ac=A(c),prog=pc(ac[0],cz);
   for(j=0;j<7;j++){cum+=ac[j];e.push(j==6?bx+bw:sn(bx+bw*cum/cz));}
   for(j=0;j<7;j++)if(e[j+1]>e[j]){var sw_=e[j+1]-e[j],cw_=0;
    if(j==4&&cmv(c)&&ac[4])cw_=Math.min(sw_,sw_*cmv(c)/ac[4]);
    if(cw_>0)o.push('<rect data-i="'+i+'" x="'+e[j].toFixed(2)+'" y="'+by.toFixed(2)+'" width="'+cw_.toFixed(2)+'" height="'+bh.toFixed(2)+'" fill="url(#chk)"/>');
    if(sw_-cw_>0)o.push('<rect data-i="'+i+'" x="'+(e[j]+cw_).toFixed(2)+'" y="'+by.toFixed(2)+'" width="'+(sw_-cw_).toFixed(2)+'" height="'+bh.toFixed(2)+'" fill="'+(j==1?'url(#hatch)':COL[j])+'"/>');}
   for(j=1;j<7;j++)if(e[j]>bx&&e[j]<bx+bw&&ac[j-1]>0){var rest=0,q;for(q=j;q<7;q++)rest+=ac[q];if(rest>0)o.push('<rect x="'+(e[j]-.5).toFixed(2)+'" y="'+by.toFixed(2)+'" width="1" height="'+bh.toFixed(2)+'" fill="#F4F5F7" pointer-events="none"/>');}
   o.push('<rect data-i="'+i+'" x="'+(bx+1).toFixed(2)+'" y="'+(by+1).toFixed(2)+'" width="'+(bw-2).toFixed(2)+'" height="'+(bh-2).toFixed(2)+'" fill="none" stroke="#10151f" stroke-width="2" style="pointer-events:all;cursor:pointer"/>');
   ls=fit(c.n,prog,bw,bh,2);var mx=0,fl=[];for(j=0;j<ls.length;j++)mx=Math.max(mx,tw(ls[j]));
   for(j=0;j<7;j++)if(e[j+1]>e[j]&&e[j]<bx+PT+mx&&e[j+1]>bx+PT)fl=fl.concat(fillsOf(j));
   fh=fgHalo(fl.length?fl:[COL[4]]);o.push(lab(bx,by,ls,fh[0],fh[1]));}
  }
 svg.innerHTML=o.join('');
 if(!redo&&mb.clientWidth!==w0){redo=1;draw();redo=0;}
}
function go(p,v,push){P=p;if(v!==undefined)V=v;draw();if(push)history.pushState({p:P.slice(),v:V},'',hashStr());else writeHash();}
svg.addEventListener('click',function(e){var i=e.target.getAttribute&&e.target.getAttribute('data-i');if(i===null||i===undefined)return;
 var c=shown[+i];if(c.z!==undefined)return;var n=cur(),idx=n.k.indexOf(c);P.push(idx);go(P,V,true);tip.style.display='none';});
/* port filter (combined page): the port entries in the top bar are multi-select toggles; PF = bit mask of selected ports (cells used by ANY stay full); URL hash #port=A,B (names URL-encoded, a single old #port=<name> still works) */
function hparam(k){var a=location.hash.replace(/^#/,'').split('&'),i,p;for(i=0;i<a.length;i++){p=a[i].indexOf('=');if(p>0&&a[i].substr(0,p)==k)return a[i].substr(p+1);}return null;}
function hashPF(){var m=hparam('port'),a,i,k,nm,r=0;if(m===null)return 0;a=m.split(',');for(i=0;i<a.length;i++){try{nm=decodeURIComponent(a[i]);}catch(e){continue;}for(k=0;k<PN.length;k++)if(PN[k]==nm)r|=1<<k;}return r;}
/* state filter (multi-select): SF = selected state names plus 'cand'; hash #state=gray,cand (combines with #port=) */
var SF=[];
function hashSF(){var m=hparam('state'),a,r=[],i;if(!m)return r;a=m.split(',');for(i=0;i<a.length;i++)if((ST.indexOf(a[i])>=0||a[i]=='cand')&&r.indexOf(a[i])<0)r.push(a[i]);return r;}
function sfLeaf(c){return SF.indexOf(ST[c.s])>=0||(c.cb>0&&SF.indexOf('cand')>=0);}
function hashZ(){var m=hparam('size');return m=='count'||m=='effort'?m:'bytes';}
function hashGM(){return hparam('game')=='1'?1:0;}
function hashUN(){return hparam('unnamed')=='1'?1:0;}
function hashV(){var m=hparam('view'),i,q;if(m===null)return 0;try{q=decodeURIComponent(m);}catch(e){return 0;}for(i=0;i<D.views.length;i++)if(D.views[i].name==q)return i;return 0;}
/* drill path: names (an other cell is ~other), resolved against the current (filtered, re-bucketed) tree; the part that no longer exists is dropped */
function hashPath(){var m=hparam('path'),a,r=[],n=rootOf(),i,j,q,f;if(!m)return r;a=m.split('/');for(i=0;i<a.length;i++){try{q=decodeURIComponent(a[i]);}catch(e){break;}f=-1;if(!n.k)break;for(j=0;j<n.k.length;j++)if(n.k[j].z===undefined&&nkey(n.k[j])==q){f=j;break;}if(f<0)break;r.push(f);n=n.k[f];}return r;}
function pathHash(){var n=rootOf(),r=[],i;for(i=0;i<P.length;i++){n=n.k[P[i]];r.push(encodeURIComponent(nkey(n)));}return r.join('/');}
function hashStr(){var a=[];if(PF)a.push('port='+pnames(PF).map(encodeURIComponent).join(','));if(SF.length)a.push('state='+SF.join(','));if(GM)a.push('game=1');if(UN)a.push('unnamed=1');if(ZMS!='bytes')a.push('size='+ZMS);if(V)a.push('view='+encodeURIComponent(D.views[V].name));if(P.length)a.push('path='+pathHash());return a.length?'#'+a.join('&'):location.pathname+location.search;}
function writeHash(){history.replaceState(history.state,'',hashStr());}
function clearAll(){applyChange(function(){PF=0;SF=[];});syncPF();writeHash();draw();}
function setSF(k){applyChange(function(){var i=SF.indexOf(k);if(k===null)SF=[];else if(i>=0)SF=SF.filter(function(x){return x!=k;});else SF=SF.concat([k]);});writeHash();draw();var b=k&&document.querySelector('#lg button.rb[data-sf="'+k+'"]');if(b)b.focus();}
document.getElementById('lg').addEventListener('click',function(e){var t=e.target,r;if(!t.closest)return;if(t.closest('[data-clr]')){setSF(null);return;}if(t.closest('[data-clrall]')){clearAll();return;}r=t.closest('tr[data-sf]');if(r)setSF(r.getAttribute('data-sf'));});
function syncPF(){var lk=document.querySelector('.links'),b,i,c;if(!lk||PN.length<2)return;b=lk.querySelectorAll('button.pb');for(i=0;i<b.length;i++){var q=+b[i].getAttribute('data-p'),on=(PF>>q)&1;b[i].setAttribute('aria-pressed',on?'true':'false');b[i].className='pb'+(on?' on':'');b[i].disabled=V!=0;}
 c=lk.querySelector('button.pclr');if(c){c.style.visibility=PF?'':'hidden';c.tabIndex=PF?0:-1;c.setAttribute('aria-hidden',PF?'false':'true');c.disabled=V!=0;}}
function setPF(q){applyChange(function(){if(q===null)PF=0;else PF^=1<<q;});syncPF();writeHash();draw();}
function mkFilter(){if(PN.length<2)return;var lk=document.querySelector('.links'),a,i,k,sp,nm,q,bi;
 if(!lk){lk=document.createElement('div');lk.className='links';document.body.insertBefore(lk,document.body.firstChild);}
 a=lk.querySelectorAll('a');for(i=0;i<a.length;i++){nm=a[i].textContent;q=PN.indexOf(nm);if(q<0)continue;
  sp=document.createElement('span');sp.className='pt';sp.innerHTML='<button class="pb" type="button" data-p="'+q+'" aria-pressed="false" title="Show only the cells '+esc(nm)+' uses (click more ports to add)">'+esc(nm)+'</button><a class="pl" href="'+esc(a[i].getAttribute('href'))+'" title="Open '+esc(nm)+' page" aria-label="Open '+esc(nm)+' page">&#8599;</a>';
  a[i].parentNode.replaceChild(sp,a[i]);}
 if(!lk.querySelector('button.pb')){for(q=0;q<PN.length;q++){sp=document.createElement('span');sp.className='pt';sp.innerHTML='<button class="pb" type="button" data-p="'+q+'" aria-pressed="false">'+esc(PN[q])+'</button>';lk.insertBefore(sp,lk.querySelector('span.bi'));}}
 bi=document.createElement('button');bi.className='pclr';bi.type='button';bi.textContent='clear ports';bi.style.visibility='hidden';bi.tabIndex=-1;lk.insertBefore(bi,lk.querySelector('span.bi'));
 lk.addEventListener('click',function(e){var t=e.target;if(!t.closest)return;if(t.closest('button.pclr')){setPF(null);return;}var b=t.closest('button.pb');if(b&&!b.disabled){var p=+b.getAttribute('data-p');setPF(p);var nb=lk.querySelector('button.pb[data-p="'+p+'"]');if(nb)nb.focus();}});
 PF=hashPF();syncPF();}
window.addEventListener('hashchange',function(){var q=hashPF(),t=hashSF(),z=hashZ(),g=hashGM(),u=hashUN();if(q!=PF||t.join()!=SF.join()||z!=ZMS||g!=GM||u!=UN){applyChange(function(){PF=q;SF=t;GM=g;UN=u;});ZMS=z;syncPF();draw();}
 if(hparam('path')!==null||hparam('view')!==null){var v2=hashV(),p2=hashPath();if(v2!=V||p2.join()!=P.join()){V=v2;P=p2;syncPF();draw();}}});
function setGM(g){if(g==GM)return;applyChange(function(){GM=g;});}
function setUN(u){if(u==UN)return;applyChange(function(){UN=u;});}
document.getElementById('cr').addEventListener('click',function(e){var u=e.target.getAttribute&&e.target.getAttribute('data-up');if(u===null||u===undefined)return;go(P.slice(0,+u),V,true);});
document.getElementById('nav').addEventListener('click',function(e){var t=e.target,z=t.getAttribute&&t.getAttribute('data-z');if(z){ZMS=z;writeHash();draw();return;}if(t.getAttribute&&t.getAttribute('data-gm')){setGM(GM?0:1);writeHash();draw();return;}if(t.getAttribute&&t.getAttribute('data-un')){setUN(UN?0:1);writeHash();draw();return;}var v=t.getAttribute&&t.getAttribute('data-v');if(v===null||v===undefined)return;go([],+v,true);});
window.addEventListener('popstate',function(e){var s=e.state||{p:[],v:V};P=s.p;V=s.v;PF=hashPF();SF=hashSF();ZMS=hashZ();GM=hashGM();UN=hashUN();fixP();syncPF();draw();});
var rt=null;window.addEventListener('resize',function(){clearTimeout(rt);rt=setTimeout(draw,150);});
document.addEventListener('keydown',function(e){if(e.key=='Escape'&&P.length){go(P.slice(0,-1),V,true);}});
document.addEventListener('mousemove',function(e){var i=e.target.getAttribute&&e.target.getAttribute('data-i'),t;
 if(i===null||i===undefined||!shown[+i]){tip.style.display='none';return;}var c=shown[+i];
 t=c.z!==undefined?leafTip(c):nodeTip(c,names().concat([nm(c)]),size(cur()));t+=portTip(c,P.length?names()[1]:c.n);tip.textContent=t;tip.style.display='block';
 var tw_=tip.offsetWidth,th=tip.offsetHeight,x=e.clientX+16,y=e.clientY+16;
 if(x+tw_>window.innerWidth-8)x=e.clientX-tw_-16;if(y+th>window.innerHeight-8)y=window.innerHeight-th-8;
 tip.style.left=Math.max(x,8)+'px';tip.style.top=Math.max(y,8)+'px';});
function darkPal(){var dk={'#009E73':'#00664A','#0072B2':'#004F7C','#CC79A7':'#8A3D6A','#C8C8C8':'#5B616B','#5A6270':'#2E333B','#E69F00':'#8A5A00'},i;COL=COL.map(function(c){return dk[c.toUpperCase()]||c;});HATCH2='#0B3D2C';function ck(x){return x.replace(/#E6E6E6/gi,'#3B414A').replace(/#FFFFFF/gi,'#4D545E');}CDEF=ck(CDEF);CHKBG=ck(CHKBG);DARK='#FFFFFF';FG=COL.map(function(){return '#FFFFFF';});}
function boot(){var i,b=atob(document.getElementById('D').textContent.trim()),u=new Uint8Array(b.length),i;for(i=0;i<b.length;i++)u[i]=b.charCodeAt(i);
 return new Response(new Blob([u]).stream().pipeThrough(new DecompressionStream('gzip'))).json().then(function(d){
  D=d;S=d.S;G=d.G;PP=d.P;PN=d.ports||[];LIBS=d.libs||[];CDEF=d.cdef||'';CHKBG=d.cbg||'';DESC=d.desc||{};STAT=d.stat||{};ST=d.st;COL=d.col;LAB=d.lab;SL=d.sl||d.lab.map(function(x){return [x,''];});FG=d.fg;if(document.documentElement&&document.documentElement.classList&&document.documentElement.classList.contains('sl-theme-dark'))darkPal();
  for(i=0;i<D.views.length;i++){D.views[i].root=expand(D.views[i].root);D.views[i].R0=mkR0(D.views[i].root);D.views[i].RR=[D.views[i].R0,mkR(D.views[i].root,1,0),mkR(D.views[i].root,0,1),D.views[i].root];}
  mkFilter();SF=hashSF();ZMS=hashZ();GM=hashGM();UN=hashUN();V=hashV();P=hashPath();history.replaceState({p:P.slice(),v:V},'');draw();}).catch(function(e){document.getElementById('hd').textContent='cannot decode the embedded data (needs a browser with DecompressionStream): '+e;});}
boot();
</script></body></html>"""

def tip_text(T, lt):
    return T if isinstance(T, str) else '\n'.join(lt[x] if isinstance(x, int) else x for x in T)

def seg_fg(bounds, states, x0, x1):
    """label colour over the segments of a stacked bar that the text covers"""
    fills = []
    for j, st in enumerate(states):
        if bounds[j + 1] > bounds[j] and bounds[j] < x1 and bounds[j + 1] > x0:
            fills.append(COL[STATES[st]]); 
            if STATES[st] == 'pending': fills.append(HATCH2)
    return fg_halo(fills or [COL['gray']])

def stack_bounds(bx, bw, b, dpr=1.0):
    """edges of the state segments of a stacked bar, snapped to device pixels -> (bounds[6], state idx per segment)"""
    z = sum(b) or 1; e = [bx]; cum = 0
    for j in range(len(b)):
        cum += b[j]; e.append(bx + bw if j == len(b) - 1 else snap(bx + bw * cum / z, dpr))
    return e

def render_level(vd, path, W, H, dpr=1.0):
    """static SVG of one drill level (the algorithm of the HTML page's draw()); path = child names from the root"""
    n = vd['root']
    for nm in path:
        n = next(k for k in n['k'] if k['n'] == nm or (nm == 'other' and k.get('o')))
    M = MARGIN; TW = W + 2 * M; TH = H + 2 * M + 30
    o = ['<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d" font-family="Helvetica,Arial,sans-serif">' % (TW, TH, TW, TH),
         '<defs>%s<pattern id="hatch" width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(45)"><rect width="6" height="6" fill="%s"/><rect width="3" height="6" fill="#D7EFE0"/></pattern></defs>' % (cand_defs(CAND_PATTERN)[0], COL['green']),
         '<rect width="%d" height="%d" fill="#f4f5f7"/>' % (TW, TH),
         '<text x="%d" y="%d" font-size="16" fill="#1d2330">%s</text><g transform="translate(%d,%d)">' % (M, M + 6, esc(' > '.join([vd['name']] + list(path))), M, M + 30)]
    items = sorted([(max(nsize(k), 1), k) for k in n['k']], key=lambda t: -t[0])
    for (x, y, w, h, c) in layout(items, GUT / 2, GUT / 2, W - GUT, H - GUT, dpr):
        bx, by, bw, bh = body(x, y, w, h)
        leaf = 'z' in c
        if leaf:
            st = STATES[c['s']]; cb_ = c['z'] if st == 'gray' and c.get('cand') else 0
            cand = cb_ >= c['z'] and c['z'] > 0
            o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="%s" stroke="#fff" stroke-opacity=".6" stroke-width="1"><title>%s</title></rect>' % (bx + .5, by + .5, bw - 1, bh - 1, 'url(#hatch)' if c['s'] == 1 else ('url(#chk)' if cand else COL[st]), esc(tip_text(c['T'], vd.get('lt', [])))))
            if 0 < cb_ < c['z']: o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="url(#chk)"/>' % (bx + .5, by + .5, (bw - 1) * cb_ / c['z'], bh - 1))
            o += label_svg(bx, by, bw, bh, fit_label(c['n'], None, bw, bh, FS_LABEL, 2), FS_LABEL, FGC if cand else FG[st])
        else:
            e = stack_bounds(bx, bw, c['b'], dpr)
            for j in range(NS):
                if e[j + 1] > e[j]:
                    sw = e[j + 1] - e[j]; cw = min(sw, sw * c.get('cb', 0) / c['b'][4]) if j == 4 and c.get('cb') and c['b'][4] else 0   # candidate part of the gray segment
                    if cw > 0: o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="url(#chk)"/>' % (e[j], by, cw, bh))
                    if sw - cw > 0: o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="%s"/>' % (e[j] + cw, by, sw - cw, bh, 'url(#hatch)' if j == 1 else COL[STATES[j]]))
            for j in range(1, NS):
                if bx < e[j] < bx + bw and c['b'][j - 1] and sum(c['b'][j:]): o.append('<rect x="%.2f" y="%.2f" width="1" height="%.2f" fill="#F4F5F7"/>' % (e[j] - .5, by, bh))
            z = nsize(c)
            prog = pct(c['b'][0], z)
            lines = fit_label(c['n'], prog, bw, bh, FS_LABEL, 2)
            fg, halo = seg_fg(e, range(NS), bx + PT, bx + PT + max([tw(l, FS_LABEL) for l in lines] or [0]))
            o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="none" stroke="#10151f" stroke-width="2"><title>%s</title></rect>' % (bx + 1, by + 1, bw - 2, bh - 2, esc(c['x'] if c.get('o') else c['n'] + '\n' + str(c['c']) + '\n' + str(c['b']))))
            o += label_svg(bx, by, bw, bh, lines, FS_LABEL, fg, halo)
    o.append('</g></svg>')
    return '\n'.join(o)

# ---------------------------------------------------------------- compact data (columnar, string table, name trie, gzip+base64)
def split_dem(d):
    out = []; cur = []; depth = 0; i = 0
    while i < len(d):
        ch = d[i]
        if ch in '<[(': depth += 1
        elif ch in '>])' and depth > 0: depth -= 1
        if depth == 0 and d.startswith('::', i): out.append(''.join(cur)); cur = []; i += 2; continue
        cur.append(ch); i += 1
    out.append(''.join(cur)); return out

def default_label(dem):
    last = split_dem(dem)[-1]; d = 0
    for i, ch in enumerate(last):
        if ch in '<[': d += 1
        elif ch in '>]' and d > 0: d -= 1
        elif ch == '(' and d == 0: return last[:i]
    return last

def state_line(s, cand):
    return 'state: %s%s' % (STATES[s].upper() if STATES[s] != 'design' else 'STAYS LIFTED BY DESIGN', ' (candidate: host-native version likely)' if cand else '')

GRE = re.compile(r'guest bytes: ([\d,]+)   \((\S+) @ 0x([0-9a-f]+)\)$')

class Packer:
    """strings (shared), name trie (every function name is a trie path: node = parent id + own segment), leaf / group / other records"""
    def __init__(self): self.S = []; self.si = {}; self.G = []; self.P = []; self.ti = {}
    def st(self, x):
        if x not in self.si: self.si[x] = len(self.S); self.S.append(x)
        return self.si[x]
    def tr(self, dem):
        par = -1
        for seg in split_dem(dem):
            k = (par, seg)
            if k not in self.ti: self.ti[k] = len(self.G); self.G.append(seg); self.P.append(par)
            par = self.ti[k]
        return par
    def leaf(self, n, lt):
        T = tip_text(n['T'], lt); lines = T.split('\n'); z = n['z']; sidx = n['s']; cand = 1 if n.get('cand') else 0
        tid = self.tr(lines[0]); m = GRE.match(lines[2]) if len(lines) > 4 else None
        lab = -1 if default_label(lines[0]) == n['n'] else self.st(n['n'])
        if m and lines[1].startswith('module: ') and int(m.group(1).replace(',', '')) == z and lines[3] == state_line(sidx, cand) and n.get('f', '').endswith(lines[0]):
            return [1, tid, z, sidx | cand << 3, n.get('cnt', 1), self.st(m.group(2)), int(m.group(3), 16), self.st('\n'.join(lines[4:])), self.st(lines[1][8:]), lab, -1, n.get('pm', 0), round(n.get('e', 0.0), 3)]
        return [1, tid, z, sidx | cand << 3, n.get('cnt', 1), -1, 0, self.st('\n'.join(lines[1:])), -1, lab, -1, n.get('pm', 0), round(n.get('e', 0.0), 3)]
    def member(self, m, lt):
        r = self.leaf(m, lt); d = m['T'].split('\n')[0]
        if m['f'] != d:
            assert m['f'].endswith(d), 'member name'
            r[10] = self.st(m['f'][:len(m['f']) - len(d)])
        return r
    def node(self, n, lt):
        if n.get('o'):   # [2, -1 (state unused: members carry theirs), head, parentTotal, what, members]
            return [2, -1, self.st(n['hd']), n['pt'], self.st(n['wh']), [self.member(m, lt) for m in n['k']]]
        if 'z' in n: return self.leaf(n, lt)
        return [0, n['n'], [self.node(k, lt) for k in n['k']], self.st(n['x']) if n.get('x') else -1, 1 if n.get('og') else 0, n.get('gm', 0)]

def pack_views(views):
    pk = Packer(); out = []
    for v in views:
        out.append(dict(name=v['name'], title=v['title'], lines=v['lines'], sum=v.get('sum', {}), states=v['states'], root=pk.node(v.get('raw', v['root']), v.get('lt', []))))
    return dict(S=pk.S, G=pk.G, P=pk.P, views=out)

def roundtrip_diff(views, doc):
    """'' if the compact document expands to exactly the original tree (names, sizes, states, hover text, totals), else the first difference"""
    ex = expand_views(json.loads(json.dumps(doc)))
    def cmp(a, b, path):
        if ('z' in a) != ('z' in b): return path + ': kind'
        if a['n'] != b['n']: return '%s: name %r != %r' % (path, a['n'], b['n'])
        if 'z' in a:
            ta = tip_text(a['T'], lt); tb = b['T']
            if (a['z'], a['s']) != (b['z'], b['s']) or ta != tb or abs(a.get('e', 0.0) - b.get('e', 0.0)) > 1e-3: return '%s: leaf %r' % (path, a['n'])
            return ''
        if a['b'] != b['b'] or a['c'] != b['c'] or (a.get('x') or '') != (b.get('x') or ''): return path + ': totals'
        if len(a['k']) != len(b['k']): return path + ': children'
        for x, y in zip(a['k'], b['k']):
            r = cmp(x, y, path + '>' + a['n'])
            if r: return r
        return ''
    for v, e in zip(views, ex):
        lt = v.get('lt', [])
        r = cmp(v.get('raw', v['root']), e['root'], v['name'])
        if r: return r
    return ''

def blob_of(doc):
    return gzip.compress(json.dumps(doc, separators=(',', ':'), ensure_ascii=False).encode('utf-8'), 9, mtime=0)

def decode_blob(raw):
    return json.loads(gzip.decompress(raw).decode('utf-8'))

def expand_views(doc):
    """the compact document -> the fat view dicts (the same shape view_data returns, T as text): used by the tests and render_level"""
    S, G, P = doc['S'], doc['G'], doc['P']
    def full(t):
        a = []
        while t >= 0: a.append(G[t]); t = P[t]
        return '::'.join(reversed(a))
    def leaf(r, pf=''):
        dem = full(r[1]); s = r[3] & 7; cand = r[3] >> 3
        if r[5] >= 0:
            lines = [dem, 'module: ' + S[r[8]], 'guest bytes: %s   (%s @ 0x%x)' % (fmt(r[2]), S[r[5]], r[6]), state_line(s, cand)] + S[r[7]].split('\n')
        else: lines = [dem] + (S[r[7]].split('\n') if S[r[7]] != '' else [])
        return {'n': default_label(dem) if r[9] < 0 else S[r[9]], 'z': r[2], 's': s, 'T': '\n'.join(lines), 'f': pf + dem, 'cnt': r[4], 'cand': cand, 'pm': r[11], 'e': r[12], '_mod': S[r[8]] if r[8] >= 0 else ''}
    def ex(c):
        if c[0] == 1: return leaf(c)
        if c[0] == 2:
            mem = []
            for r in c[5]:
                m = leaf(r)
                if r[10] >= 0: m['f'] = S[r[10]] + m['f']
                mem.append(m)
            return other_cell(mem, S[c[2]], c[3], S[c[4]])
        d = {'n': c[1], 'k': [ex(k) for k in c[2]]}
        if c[3] >= 0: d['x'] = S[c[3]]
        if c[4]: d['og'] = 1
        if c[5]: d['gm'] = c[5]
        return d
    out = []
    for v in doc['views']:
        r = ex(v['root']); finish(r)
        out.append(dict(name=v['name'], title=v['title'], lines=v['lines'], sum=v.get('sum', {}), states=v['states'], root=r, lt=[]))
    return out

def load_descriptions(path):
    """local descriptions.tsv (key, kind, text, confidence ok|?) -> {key: [text, unsure]}; missing file = {}"""
    out = {}
    try:
        for ln in open(path, encoding='utf-8'):
            f = ln.rstrip('\n').split('\t')
            if ln.startswith('#') or len(f) < 3 or not f[0]: continue
            out[f[0]] = [f[2], 1 if len(f) > 3 and f[3].strip() == '?' else 0]
    except OSError: pass
    return out

def unlift_status(path, names, only=None):
    """unlifts.tsv (date, family, library, state, branch_or_commit, rows, ports, report, note) -> {module name: status text}.
    A row applies to a module when the module name (or its library name without 'lib' / parentheses) or an nn::<ns> token of the family text matches."""
    rows = {}
    try:
        for ln in open(path, encoding='utf-8'):
            f = ln.rstrip('\n').split('\t') + [''] * 9
            if ln.startswith('#') or f[0] == 'date_et' or not f[1]: continue
            if only and not only(f): continue
            rows[(f[1], f[2])] = f
    except OSError: return {}
    def keys(m):
        k = {m.lower()}
        b = re.sub(r'\s*\(.*?\)', '', m).lower()
        k.add(b)
        if b.startswith('lib') and len(b) > 4: k.add(b[3:])
        return {x for x in k if len(x) > 2 and not x.startswith('c++') and x != 'c'}
    out = {}
    for m in names:
        ks = keys(m); hit = []
        for f in rows.values():
            fam = f[1].lower(); toks = set(re.findall(r'nn::(\w+)', fam))
            for g in re.findall(r'\(([^)]*)\)', fam): toks |= {w.strip('.') for w in re.split(r'[,/ ]+', g) if w.strip('.')} if 'nn::*' in fam else set()
            ok = m.lower().startswith('nn::') and m.lower()[4:] in toks
            ok = ok or any(re.search(r'(?<![\w:])' + re.escape(k) + r'(?![\w])', fam) for k in ks if not k.startswith('nn::'))
            if not ok: continue
            md = f[0][5:] if len(f[0]) >= 10 else f[0]
            rep = (', report ' + f[7]) if f[7] not in ('', '-') else ''
            ib = '; import binding only' if 'import binding only' in f[8] else ''
            if f[3] == 'landed': hit.append('replaced by %s (landed %s%s%s)' % (f[2], md, ib, rep))
            else: hit.append('pending: %s (%s%s)' % (f[4].split(' ')[0] if f[4] not in ('', '-') else f[1], f[3], rep))
        if hit: out[m] = ' | '.join(hit[:3]) + (' | +%d more' % (len(hit) - 3) if len(hit) > 3 else '')
    return out

# ---------------------------------------------------------------- main
def load_port(args, port, dump, bind, pending, services, hle_dirs=None):
    pol = Policy(args.policy); byp = Bypass(args.bypass)
    mods = []
    for nso in sorted(os.listdir(dump)):
        p = os.path.join(dump, nso)
        if nso in ('main.npdm',) or not os.path.isfile(p): continue
        try: m = read_nso(p)
        except Exception as e:
            print('sdkmap: skip %s: %s' % (nso, e), file=sys.stderr); continue
        m['nso'] = nso; mods.append(m)
    if not mods: sys.exit('sdkmap: no NSO modules in %s' % dump)
    if not args.rows:   # default: this checkout's sys-host rows (row file:line in the hovers)
        dr = os.path.join(HERE, '..', '..', 'modules', 'sys-host', 'src', 'sdk')
        if os.path.isdir(dr): args.rows = [dr]
    rows, fams = scan_rows(args.rows or []); prows, pfams = scan_rows(args.pending_rows or [])
    imports_main = set().union(*[m['imports'] for m in mods if m['nso'] == 'main'] or [set()])
    libsig = read_libsig([os.path.join(os.path.dirname(dump.rstrip('/')), 'libsig-sdk.tsv')] + (args.libsig or []))
    funcs = classify(port, mods, args, pol, rows, fams, prows, pfams, read_bind(bind), read_bind(pending), read_refusals(bind), read_refusals(pending), libsig, imports_main,
                      scan_hle(hle_dirs or []), byp)
    for m in mods:
        named = sum(f['size'] for f in funcs if f['nso'] == m['nso'])
        m['named'] = named; m['named_n'] = sum(1 for f in funcs if f['nso'] == m['nso'])
    return funcs, mods, pol

def unnamed_by_module(per):
    """per-port unnamed internal code (SDK module text not covered by a named function) -> [(nso, bytes, est. functions, port mask)]; combined = mean over the ports that have the module"""
    acc = collections.OrderedDict()
    for i, (_, _, mods, *_r) in enumerate(per):
        for m in mods:
            if m['nso'] == 'main': continue
            u = m['text_size'] - m['named']
            if u <= 0: continue
            nn = m.get('named_n', 0)
            est = max(1, int(round(u * nn / float(m['named'])))) if nn and m['named'] else 1   # bytes / mean function size of the module
            acc.setdefault((m['nso'], bool(m.get('bypass'))), []).append((u, est, i, m.get('bypass')))
    multi = len(per) > 1
    return [(nso, sum(x[0] for x in v) // len(v), sum(x[1] for x in v) // len(v), sum(1 << x[2] for x in v) if multi else 0, v[0][3]) for (nso, _b), v in acc.items()]

def unnamed_totals(per):
    """(unnamed bytes, SDK text bytes), each the mean over the ports that have them: for the panel line"""
    u = []; t = []
    for _, _, mods, *_r in per:
        sdk = [m for m in mods if m['nso'] != 'main']
        u.append(sum(max(0, m['text_size'] - m['named']) for m in sdk)); t.append(sum(m['text_size'] for m in sdk))
    return sum(u) // len(u), sum(t) // len(t)

def portname(a, code):
    """display name of a port from --port-names (local TSV); falls back to the code"""
    if not hasattr(a, '_pn'):
        a._pn = {}
        try:
            for l in open(a.port_names):
                f = l.rstrip('\n').split('\t')
                if len(f) >= 2 and not f[0].startswith('#'): a._pn[f[0].strip()] = f[1].strip()
        except (OSError, TypeError): pass
    return a._pn.get(code, code)

def links_html(a):
    if not a.links and not a.build_info: return ''
    o = ['<div class="links" role="navigation" aria-label="SDK map pages">']
    cur = (a.nav_current or '').strip()
    for it in (a.links or '').split(','):
        if '|' in it:
            l, h = it.split('|', 1)
            if l == '-': o.append('<i class="sep"></i>'); continue
            on = cur and l == cur
            o.append('<a href="%s"%s>%s</a>' % (esc(h), ' class="on" aria-current="page"' if on else '', esc(l)))
    if a.build_info: o.append('<span class="bi" tabindex="0" title="%s" aria-label="Build info: %s">&#9432; build</span>' % (esc(a.build_info), esc(a.build_info)))
    return ''.join(o) + '</div>'

def hle_dirs(port, row):
    """HLE source dirs of a port from the 5th ports.tsv column ('-' = none); default ~/<port>/src/runtime when it exists."""
    e = os.path.expanduser
    if len(row) > 4 and row[4].strip():
        return [] if row[4] == '-' else [e(x) for x in row[4].split(',')]
    d = e('~/%s/src/runtime' % port)
    return [d] if os.path.isdir(d) else []

def main():
    ap = argparse.ArgumentParser(prog='sdkmap', description=__doc__.split('\n')[1])
    ap.add_argument('--port', help='port name(s), comma list, looked up in the ports file')
    ap.add_argument('--ports-file', default=os.environ.get('SDKMAP_PORTS', os.path.expanduser('~/.config/sdkmap/ports.tsv')),
                    help='tsv: port, dump exefs dir, sdkbind.local dir (or -), services source dir (or -), HLE runtime dir (or -; default ~/<port>/src/runtime)')
    ap.add_argument('--dump', help='the module folder (main, sdk, ...) of the dump (instead of --port)')
    ap.add_argument('--bind', help='sdkbind.local dir (landed binds)')
    ap.add_argument('--pending', help='sdkbind.local dir of the unlanded branch (rows shown as pending)')
    ap.add_argument('--pending-as-landed', action='store_true', help='count pending rows as green')
    ap.add_argument('--rows', action='append', help='source dir/file of sys-host SDK rows (file:line in hovers); repeatable')
    ap.add_argument('--pending-rows', action='append', help='source dir of the unlanded branch rows')
    ap.add_argument('--services', action='append', help='port source dir with IPC service handlers; repeatable')
    ap.add_argument('--hle', action='append', help='port runtime dir with HLE_FUNC / hle_symbols.txt (names already host-native); repeatable')
    ap.add_argument('--libsig', action='append', help='libsig tsv (addr, lib, version, name ...)')
    ap.add_argument('--policy', default=os.path.join(HERE, 'policy.tsv'))
    ap.add_argument('--bypass', default=os.path.join(HERE, 'bypass.tsv'), help='bypassed / not used rules (bypass.tsv): components present in the dump that never run')
    ap.add_argument('--with-game', action='store_true', help='game code also in the SVG export / text totals (the HTML always carries it; its "Show game code" toggle shows or hides it)')
    ap.add_argument('--effort', default=os.environ.get('SDKMAP_EFFORT', os.path.expanduser('~/.config/sdkmap/effort.tsv')), help='local effort tiers TSV key<TAB>tier A|B|C|D<TAB>weight<TAB>note (keyed by SDK names: keep local)')
    ap.add_argument('--out', default=os.environ.get('SDKMAP_OUT', os.path.expanduser('~/sdkmap-out')))
    ap.add_argument('--name'); ap.add_argument('--date', default=datetime.date.today().isoformat())
    ap.add_argument('--min-pct', type=float, default=0.15, help='bucket functions under this %% of their module bytes into one "other" cell per block')
    ap.add_argument('--min-px', type=float, default=64.0, help='... or whose cell would be under this many px^2 at the render size (whichever groups more)')
    ap.add_argument('--min-module-pct', type=float, default=0.5, help='modules under this %% of the total bytes go into an "other modules" group')
    ap.add_argument('--view', help='also write <name>-view.svg: one drill level of the HTML page, path as names joined by >  ("" = top)')
    ap.add_argument('--other-max-pct', type=float, default=10.0, help='the "other" cells of a block never exceed this %% of the block bytes (smallest children first)')
    ap.add_argument('--no-bucket', action='store_true', help='full detail: no "other" cells (large files)')
    ap.add_argument('--size', default='1700x1000')
    ap.add_argument('--svg', action='store_true', help='also write the static SVG exports (<name>.svg, -services.svg, --view); off by default, the HTML is the output')
    ap.add_argument('--links', help='nav links on the page: label|href,label|href (relative hrefs)')
    ap.add_argument('--nav-current', help='label of the --links entry that is this page (highlighted); label - = separator')
    ap.add_argument('--port-names', default=os.environ.get('SDKMAP_NAMES', os.path.expanduser('~/.config/sdkmap/names.tsv')), help='TSV code<TAB>display name; display only (local config)')
    ap.add_argument('--cand-pattern', choices=['checker', 'stripes'], default=CAND_PATTERN, help='fill of the gray candidate cells (host-native version likely): light-gray/white checkerboard or diagonal stripes')
    ap.add_argument('--descriptions', default=os.environ.get('SDKMAP_DESC', os.path.expanduser('~/.config/sdkmap/descriptions.tsv')), help='local TSV key<TAB>kind<TAB>text<TAB>ok|?: a "What it is" line per module / library in the hover (keyed by SDK names: keep local)')
    ap.add_argument('--unlifts', default=os.environ.get('SDKMAP_UNLIFTS', os.path.expanduser('~/.config/sdkmap/unlifts.tsv')), help='unlift log (read if readable): a "Status" line per module / library in the hover, built at render time')
    ap.add_argument('--build-info', default='', help='text for the page note (build date, commit)')
    a = ap.parse_args()
    globals()['CAND_PATTERN'] = a.cand_pattern
    ports = []
    if a.dump: ports.append((a.port or 'port', a.dump, a.bind, a.pending, a.services or [], a.hle or []))
    else:
        if not a.port: ap.error('--port or --dump needed')
        table = {}
        if os.path.exists(a.ports_file):
            for ln in open(a.ports_file, encoding='utf-8'):
                f = ln.rstrip('\n').split('\t')
                if len(f) >= 2 and not ln.startswith('#'): table[f[0]] = f
        for p in (list(table) if a.port == 'all' else a.port.split(',')):
            if p not in table: sys.exit('sdkmap: port %s not in %s' % (p, a.ports_file))
            f = table[p] + ['-'] * 5
            e = os.path.expanduser
            ports.append((p, e(f[1]), e(a.bind or f[2]) if (a.bind or f[2]) != '-' else None, e(a.pending) if a.pending else None,
                          a.services or ([e(f[3])] if f[3] != '-' else []),
                          a.hle or hle_dirs(p, table[p])))
    W, H = map(int, a.size.split('x'))
    per = []; libs = []
    tiers = load_effort(a.effort)
    for p, dump, bind, pend, svc, hd in ports:
        funcs, mods, pol = load_port(a, p, dump, bind, pend, svc, hd)
        for f in funcs: f['ports'] = {p}; f['pm'] = 1 << len(per)
        per.append((p, funcs, mods, svc, pol)); libs.append(read_libs([os.path.join(os.path.dirname(dump.rstrip('/')), n) for n in ('libsig-sdk.tsv', 'libsig-main.tsv')] + [os.path.expanduser(x) for x in (a.libsig or [])]))
    gper = [(sum(f['size'] for f in fs if f['module'] == 'game code'), sum(1 for f in fs if f['module'] == 'game code')) for _, fs, *_ in per]
    if len(per) == 1:
        port, funcs, mods, svcdirs, pol = per[0]; label = port
    else:   # combined: by (module, mangled name); size = mean over ports, state = best state, imports = port set
        port = 'combined'; label = '+'.join(p for p, *_ in per) if len(per) <= 4 else 'combined-%d-ports' % len(per); merged = {}
        for p, funcs, mods, _, pol in per:
            for f in funcs:
                if f['module'] == 'game code': continue   # one cell per port, mean below
                k = (f['module'], f['name'])
                if k not in merged: merged[k] = dict(f, sizes=[f['size']], ports={p}, imported_by=set([p]) if f['imported'] else set())
                else:
                    g = merged[k]; g['sizes'].append(f['size']); g['ports'].add(p); g['pm'] |= f['pm']
                    if f['imported']: g['imported_by'].add(p)
                    if STATES.index(f['state']) < STATES.index(g['state']): g['state'], g['why'], g['tier'], g['row'] = f['state'], f['why'], f['tier'], f['row']
        funcs = []
        for g in merged.values():
            g['size'] = sum(g['sizes']) // len(g['sizes']); g['imported'] = bool(g['imported_by']); g['nso'] = 'sdk/main of %d port(s): %s' % (len(g['ports']), ','.join(sorted(g['ports'])))
            funcs.append(g)
        mods = per[0][2]; pol = per[0][4]; svcdirs = per[0][3]
    ga = sum(x[0] for x in gper) // len(gper); gc = sum(x[1] for x in gper) // len(gper)
    game = (ga, gc, ((1 << len(per)) - 1) if len(per) > 1 else 0) if ga else None
    mn0 = sorted({f['module'] for f in funcs})
    oracle = set(unlift_status(a.unlifts, mn0, only=lambda f: 'mode F' in f[8]) if os.access(a.unlifts, os.R_OK) else {})
    unn = unnamed_by_module(per)
    allcells = build_sdk_cells(funcs, a, port, game, tiers, oracle, unn)
    cells = [c for c in allcells if not c.gm or (a.with_game and c.gm == 1)]
    name = a.name or '%s-%s' % (label, a.date)
    if len(per) > 1: hdr_extra = ' Combined view: functions merged by name across %d ports (size = mean, state = best), SDK builds differ per port.' % len(per)
    else: hdr_extra = ''
    hl, b, n, tot = totals_lines(cells, 'Pending rows %s.%s' % ('counted as green' if a.pending_as_landed else 'hatched', hdr_extra))
    gm = ga; gn = gc
    if gm: hl.insert(1, 'Game code (main, not SDK): %s bytes, %s functions %s.' % (fmt(gm), fmt(gn), 'shown as one cell' if a.with_game else 'hidden unless the page toggle Show game code is on'))
    unn_t = unnamed_totals(per)
    if unn: hl.insert(1, 'Unnamed internal code (SDK module text with no exported symbol, state unknown; one cell per module, hidden unless the page toggle Unnamed internal code is on): ' + ', '.join('%s %s bytes' % (x[0], fmt(x[1])) for x in unn) + '.')
    full_cells = [c for c in allcells if not c.gm]; cells = bucketize(cells, a, W, H)
    # structured summary for the HTML side panel (the lines in hl stay for the SVG export and stdout)
    facts = []
    if gm: facts.append(['Game code (main, not SDK)', gm, '%s functions, %s' % (fmt(gn), 'toggle Show game code on the page')])
    notes = ['Cells are sized by guest code bytes (function size from the dump symbol table).',
             'Pending rows (on an unlanded branch) are %s.' % ('counted as green' if a.pending_as_landed else 'hatched')]
    if len(per) > 1: notes.append('Combined view: functions are merged by name across %d ports (size = mean, state = best). SDK builds differ per port.' % len(per))
    if not a.no_bucket: notes.append('Small cells are grouped: functions under %g%% of their module bytes or %g px^2 go into one "other" cell per block (click it to list them; never more than %g%% of a block), modules under %g%% of the total into "other modules". The totals count every function.' % (a.min_pct, a.min_px, a.other_max_pct, a.min_module_pct))
    if unn: notes.append('Unnamed internal code = SDK module text not covered by any named function (static or internal code without a symbol). It has one cell per module (toggle Unnamed internal code, hash #unnamed=1); state unknown (lifted today, some would go native with its module); function count is estimated from bytes / mean function size of the module; effort 0. Combined map: size = mean over the ports that have the module.')
    ssum = dict(kind='sdk', mods=len(full_cells), cand=sum(k.cand for c in full_cells for k in c.kids), facts=facts, notes=notes)
    if unn: ssum['unn'] = dict(b=unn_t[0], t=unn_t[1], n=len(unn))
    if not a.no_bucket: hl.append('Bucketing: functions under %g%% of their module bytes or %g px^2 (smallest first, never more than %g%% of a block) are grouped into one "other" cell per block; modules under %g%% of the total into "other modules". Totals above count all functions.' % (a.min_pct, a.min_px, a.other_max_pct, a.min_module_pct))
    svg = render('SDK re-implementation progress: ' + label + ' (' + a.date + ')', hl, cells, W, H, 'title', states=STATES[:5] + (['bypassed'] if b['bypassed'] else [])) if a.svg else None
    vsdk = view_data('SDK functions', 'SDK re-implementation progress: ' + label + ' (' + a.date + ')', hl, full_cells + [c for c in allcells if c.gm], a, W, H, [0, 1, 2, 3, 4] + ([5] if unn else []) + ([6] if b['bypassed'] else []))
    vsdk['sum'] = ssum
    views = [vsdk]
    if not a.no_bucket:
        hl.append('Largest "other" share of any block (HTML tree): %.1f%% (cap %g%%), at %s.' % (vsdk['osh'][0], a.other_max_pct, vsdk['osh'][1]))
        mo = max([(sum(k.size for k in c.kids if k.label.startswith('other')) * 100.0 / (c.size or 1), c.name) for c in cells if c.name != 'other modules'] + [(0.0, '-')])
        og = [c.size * 100.0 / (sum(x.size for x in cells) or 1) for c in cells if c.name == 'other modules']
        hl.append('SVG: largest other cell share inside a module %.1f%% (%s); other modules group %.1f%% of the total.' % (mo[0], mo[1], og[0] if og else 0.0))
    svcfiles = []
    sdirs = []
    for _, _, _, sd, _ in per: sdirs += [d for d in (sd or []) if d not in sdirs]
    if sdirs:
        svc = scan_services(sdirs, pol); sc = build_svc_cells(svc)
        if sc:
            sl, sb, sn, st = totals_lines(sc, '', False)
            sl[0] = 'IPC services of the port runtime (service -> command), sized by handler source bytes. %d services, %d commands.' % (len(sc), sum(len(c.kids) for c in sc))
            SS = ['green', 'blue']; svc_svg = render('IPC service HLE: ' + label + ' (' + a.date + ')', sl, sc, W, H, 'title', states=SS) if a.svg else None
            a2 = argparse.Namespace(**dict(vars(a), no_bucket=True))
            views.append(view_data('IPC services', 'IPC service HLE: ' + label + ' (' + a.date + ')', sl, sc, a2, W, H, [0, 2]))
            views[-1]['sum'] = dict(kind='svc', mods=len(sc), notes=['IPC services of the port runtime (service > command), sized by handler source bytes: %d services, %d commands.' % (len(sc), sum(len(c.kids) for c in sc)), 'Re-implemented = the command is implemented; partial = a stub that answers ok.'])
            if a.svg: svcfiles.append((name + '-services.svg', svc_svg))
    os.makedirs(a.out, exist_ok=True)
    if a.svg: open(os.path.join(a.out, name + '.svg'), 'w', encoding='utf-8').write(svg)
    for fn, s in svcfiles: open(os.path.join(a.out, fn), 'w', encoding='utf-8').write(s)
    doc = pack_views(views)
    bad = roundtrip_diff(views, doc)
    if bad: sys.exit('sdkmap: compact data does not reproduce the tree: ' + bad)
    if len(per) > 1:
        lm = {}
        for i, L in enumerate(libs):
            for k in L: lm[k] = lm.get(k, 0) | 1 << i
        doc.update(ports=[portname(a, x[0]) for x in per], libs=[[k[0], k[1], m] for k, m in sorted(lm.items())])
    else: doc.update(ports=[], libs=[])
    mn = sorted({f['module'] for f in funcs if f['module'] != 'game code'} | {k[0] for L in libs for k in L})
    dd = load_descriptions(a.descriptions); us = unlift_status(a.unlifts, mn) if os.access(a.unlifts, os.R_OK) else {}
    doc.update(bk=dict(on=0 if a.no_bucket else 1, w=W, h=H, mm=a.min_module_pct, mp=a.min_pct, px=a.min_px, om=a.other_max_pct))
    doc.update(cdef=cand_defs(a.cand_pattern)[0], cbg=cand_defs(a.cand_pattern)[1])
    doc.update(desc={k: dd[k] for k in mn if k in dd}, stat=us)
    doc.update(st=STATES, col=[COL[x] for x in STATES], lab=[LABEL[x] for x in STATES], sl=[SHORT[x] for x in STATES], fg=[FG[x] for x in STATES])
    raw = blob_of(doc)
    open(os.path.join(a.out, name + '.json.gz'), 'wb').write(raw)
    open(os.path.join(a.out, name + '.html'), 'w', encoding='utf-8').write(HTML % dict(title=esc(label + ' ' + a.date), links=links_html(a), data=base64.b64encode(raw).decode(), light=LIGHT))
    if a.view is not None and not a.svg: sys.exit('sdkmap: --view writes an SVG: add --svg')
    if a.view is not None:
        try: vs = render_level(views[0], [p for p in a.view.split('>') if p], W, H)
        except StopIteration: sys.exit('sdkmap: --view path not found (it may be inside an "other" cell)')
        open(os.path.join(a.out, name + '-view.svg'), 'w', encoding='utf-8').write(vs)
    print('\n'.join(hl)); print('wrote %s/%s.html%s' % (a.out, name, '+svg' if a.svg else ''))

if __name__ == '__main__': main()
