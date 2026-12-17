#!/usr/bin/env python3
"""idiff: per-instruction differential test, lifter A vs lifter B (behaviour oracle layer 0). SPDX-License-Identifier: MIT

Both lifters serve the lift-one protocol (glgen lift-one: `pc word` lines in, one JSON answer per line out). The
encodings are sampled from our own fixtures (tests/fixtures f*/d*.s for a64, a*.s for a32) and from random words of
each instruction class; capstone (BSD-3) is the validity filter (a word it cannot decode is skipped: an unallocated
encoding may legitimately lift differently). Every word A lifts as a fall-through instruction without a runtime call
is compiled once as A's C and once as B's C into one harness per host (tests/oracle/idiff_harness.c), and both run on
the same seeded states (registers, flags, FP control, V/D registers, a 64 KB memory window). Any difference in a
compared field, in the memory window or in the crash status is a FAIL. A word A lifts and B refuses is a coverage gap:
listed, and a FAIL only with --strict. No Unicorn: the reference is lifter A (tests/oracle/test_lift32.py keeps the
local Unicorn check of the Python lifter itself).

  idiff.py --arch a64|a32 --lift-b L [--lift-a L] [--hosts x86,a64] [--n N] [--cases K] [--seed S] [--cls a,b]
           [--source fixtures,random] [--dead f,g] [--strict] [--keep DIR] [--show N] [--py PY]
A lifter L is a guest-lifter tree (its build/glgen-cpp lift-one), a .py file (run with --py) or a shell-quoted command; it is
run as `L --arch A --simd S` (S = c on an x86 host, asm on an aarch64 host for a64; host `a64c` = aarch64 with c).
Hosts other than this machine's run under qemu-user or DT_RUNNER_<HOST> (tests/difftest/remote-run.sh: a board).
Exit 0 = no difference, 1 = a difference (or a B compile error), 2 = setup error."""
import argparse
import json
import os
import random
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
ROOT = os.path.dirname(TESTS)
sys.path.insert(0, HERE)
sys.path.insert(0, TESTS)
sys.path.insert(0, os.path.join(TESTS, 'difftest'))
import difftest  # noqa: E402  (HOSTS, runner)

INC = os.path.join(ROOT, 'include', 'guestlifter')
HOSTS = {'x86': ('x86', 'c'), 'a64': ('a64', 'asm'), 'a64c': ('a64', 'c')}  # host id -> (difftest host, a64 simd form)
A64_MEM, A64_CODE, A32_MEM, A32_CODE, MEMSZ = 0x7200000000, 0x7100000000, 0x10000000, 0x20000000, 0x10000
A64_ST = struct.Struct('<31Q Q Q Q Q 64Q')           # x0-x30 sp nzcv fpcr fpsr v[32] (lo, hi)
A32_ST = struct.Struct('<15I I I I I I 32Q')         # r0-r14 nzcv ge q fpscr pad d0-d31
A64_FIELDS = [f'x{i}' for i in range(31)] + ['sp', 'nzcv', 'fpcr', 'fpsr'] + \
    [f'v{i}.{h}' for i in range(32) for h in ('lo', 'hi')]
A32_FIELDS = [f'r{i}' for i in range(15)] + ['nzcv', 'ge', 'q', 'fpscr', 'pad'] + [f'd{i}' for i in range(32)]
# a64 random classes: op0 (bits 28:25) forced into each group, the other bits random
A64_CLASSES = {'dpimm': (0b1110, 0b1000), 'ldst': (0b0101, 0b0100), 'dpreg': (0b0111, 0b0101), 'fpsimd': (0b0111, 0b0111)}
A64_SPECIAL = [0, 1, 2, 0xFFFFFFFFFFFFFFFF, 0x7FFFFFFFFFFFFFFF, 0x8000000000000000, 0xFFFFFFFF, 0x7FFFFFFF,
               0x80000000, 0x100000000, 0x3F800000, 0x3FF0000000000000, 0xFF, 0xFFFF, 63, 64, 31, 32]
FPCR_PICK = [0] * 6 + [1 << 24, 1 << 25, 1 << 22, 2 << 22, 3 << 22, 3 << 24]   # (a64 FPCR / a32 FPSCR: FZ, DN, RMode)
RT = re.compile(r'\brt(32)?_\w+\s*\(')


def lift_cmd(spec, py):
    if os.path.isdir(spec):
        from glgen_tree import tree_glgen
        return [tree_glgen(spec, 'idiff'), 'lift-one']  # (the tree's glgen; never its Python lifter)
    if spec.endswith('.py') and os.path.isfile(spec):
        return [py, os.path.abspath(spec)]
    return shlex.split(spec)


def lift_all(cmd, arch, simd, words):
    """[(pc, w)] -> [(ok, text)] through one run of the lift-one command."""
    inp = ''.join(f'{pc:x} {w:08x}\n' for pc, w in words)
    r = subprocess.run(cmd + ['--arch', arch, '--simd', simd], input=inp, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'lifter {" ".join(cmd)}: rc {r.returncode}: {r.stderr[-1500:]}')
    out = []
    for line in r.stdout.splitlines():
        if line.strip():
            j = json.loads(line)
            out.append((bool(j.get('ok')), j.get('c') if j.get('ok') else j.get('why', '')))
    if len(out) != len(words):
        raise RuntimeError(f'lifter {" ".join(cmd)}: {len(out)} answers for {len(words)} words')
    return out


_CS = {}


def valid(arch, w):
    if arch not in _CS:
        import capstone as cs
        a = getattr(cs, 'CS_ARCH_ARM64', None) or getattr(cs, 'CS_ARCH_AARCH64')
        _CS[arch] = cs.Cs(a, cs.CS_MODE_ARM) if arch == 'a64' else cs.Cs(cs.CS_ARCH_ARM, cs.CS_MODE_ARM | cs.CS_MODE_V8)
    d = next(_CS[arch].disasm(struct.pack('<I', w), 0), None)
    return (d.mnemonic + ' ' + d.op_str) if d else None


def fixture_words(arch):
    """The text words of our own fixtures (never a game's)."""
    out = []
    with tempfile.TemporaryDirectory() as t:
        if arch == 'a64':
            import mknso
            fx = sorted(f for f in os.listdir(os.path.join(TESTS, 'fixtures')) if re.match(r'[fd]\d\d_.*\.s$', f))
            for f in fx:
                p = os.path.join(t, f + '.nso')
                mknso.build(os.path.join(TESTS, 'fixtures', f), p)
                out += nso_text(p)
        else:
            import mknso32
            for f in sorted(x for x in os.listdir(os.path.join(TESTS, 'fixtures', 'a32')) if x.endswith('.s')):
                p = os.path.join(t, f + '.nso')
                mknso32.build(os.path.join(TESTS, 'fixtures', 'a32', f), p)
                out += nso_text(p)
    return out


def nso_text(path):
    d = open(path, 'rb').read()
    foff, _, size = struct.unpack_from('<III', d, 0x10)
    return list(struct.unpack_from(f'<{size // 4}I', d, foff))


def pick_words(a, rng):
    """[(class, word)]: fixture words first (deduplicated), then random words per class, up to a.n."""
    seen, picks = set(), []
    srcs = a.source.split(',')
    if 'fixtures' in srcs:
        fw = fixture_words(a.arch)
        rng.shuffle(fw)
        for w in fw:
            if w not in seen and len(picks) < a.n // 3:
                seen.add(w)
                picks.append(('fixture', w))
    if 'random' in srcs:
        if a.arch == 'a64':
            classes = {k: v for k, v in A64_CLASSES.items() if not a.cls or k in a.cls.split(',')}
        else:
            from a32enc import CLASSES
            classes = {k: v for k, v in CLASSES.items() if not a.cls or k in a.cls.split(',')}
        names = sorted(classes)
        tries = 0
        while len(picks) < a.n and tries < a.n * 40:
            tries += 1
            cl = names[tries % len(names)]
            if a.arch == 'a64':
                m, f = classes[cl]
                w = (rng.getrandbits(32) & ~(m << 25)) | (f << 25)
            else:
                m, f = rng.choice(classes[cl])
                w = f | (rng.getrandbits(32) & m)
                if cl == 'dp' and (w >> 28) == 0:
                    w = (w & 0x0FFFFFFF) | (rng.randrange(0, 15) << 28)
            if w not in seen:
                seen.add(w)
                picks.append((cl, w))
    return picks


def a64_is_mem(w):
    return (w >> 27) & 1 and not (w >> 25) & 1


def rand64(rng):
    k = rng.random()
    if k < 0.3:
        return rng.choice(A64_SPECIAL)
    if k < 0.5:
        return rng.getrandbits(8)
    if k < 0.6:
        return struct.unpack('<I', struct.pack('<f', rng.uniform(-1000, 1000)))[0] | (rng.getrandbits(32) << 32)
    return rng.getrandbits(64)


def rand_fp(rng, wide):
    """A 64-bit lane: two floats, a double, specials or raw bits."""
    k = rng.random()
    if k < 0.45:
        fs = [rng.uniform(-100, 100) for _ in range(2)]
        if rng.random() < 0.1:
            fs[rng.randrange(2)] = rng.choice([0.0, -0.0, float('inf'), float('-inf'), float('nan'), 1e-40])
        return struct.unpack('<Q', struct.pack('<2f', *fs))[0]
    if k < 0.7:
        x = rng.uniform(-1e6, 1e6) if rng.random() < 0.9 else rng.choice([0.0, -0.0, float('inf'), float('nan'), 5e-324])
        return struct.unpack('<Q', struct.pack('<d', x))[0]
    return rng.getrandbits(64)


def a64_state(rng, w):
    mid = A64_MEM + MEMSZ // 2
    if a64_is_mem(w) or (w & 0xFFFFF000) == 0xD508B000:
        x = [mid + rng.randrange(-0x100, 0x100, 8) for _ in range(31)]
        rm = (w >> 16) & 31
        if (w >> 21) & 1 and (w >> 10) & 3 == 2 or (w & 0xBFA00000) == 0x0C800000:
            if rm != (w >> 5) & 31 and rm < 31:
                x[rm] = rng.randrange(0, 0x100)
    else:
        x = [rand64(rng) for _ in range(31)]
    sp = mid + rng.randrange(-0x100, 0x100, 16)
    v = [rand_fp(rng, True) for _ in range(64)]
    return A64_ST.pack(*x, sp, rng.getrandbits(4) << 28, rng.choice(FPCR_PICK), 0, *v)


def a32_state(rng, w):
    r = []
    for i in range(15):
        k = rng.random()
        if k < 0.45:
            r.append(A32_MEM + 0x4000 + rng.randrange(0, 0x8000) & ~(0 if rng.random() < 0.2 else 3))
        elif k < 0.75:
            r.append(rng.randrange(0, 64))
        else:
            r.append(rng.getrandbits(32))
    r[13] = A32_MEM + 0x8000
    d = [rand_fp(rng, False) for _ in range(32)]
    return A32_ST.pack(*r, rng.getrandbits(4) << 28, rng.getrandbits(4) << 16, rng.getrandbits(1),
                       rng.choice(FPCR_PICK), 0, *d)


def write_bodies(path, arch, simd, items, bad_b):
    """items: [(w, bodyA, bodyB)]; bad_b: indexes whose B body does not compile (replaced by a runtime call).
    Returns {line number: index} for the lines of each B body."""
    if arch == 'a64':
        out = ['#include "cpu.h"'] + (['#include "simd.h"'] if simd == 'c' else [])
        ty, crash = 'Cpu', 'rt_udf(c, 0);'
    else:
        out, ty, crash = ['#include "cpu32.h"'], 'Cpu32', 'rt32_udf(c, 0);'
    lines = {}
    for k, (w, ba, bb) in enumerate(items):
        out.append(f'static void a_{k}({ty} *c) {{ {ba} }}')
        out.append(f'static void b_{k}({ty} *c) {{')
        body = (crash if k in bad_b else bb).split('\n')
        for j in range(len(body) + 1):
            lines[len(out) + 1 + j] = k
        out += body + ['}']
    out.append(f'typedef void (*IFn)({ty} *);')
    out.append('const IFn IA[] = {' + ','.join(f'a_{k}' for k in range(len(items))) + '};')
    out.append('const IFn IB[] = {' + ','.join(f'b_{k}' for k in range(len(items))) + '};')
    out.append('const uint32_t IW[] = {' + ','.join(f'0x{w:08x}u' for w, _, _ in items) + '};')
    out.append(f'const int NI = {len(items)};')
    open(path, 'w').write('\n'.join(out) + '\n')
    return lines


def build(arch, host, simd, items, work):
    """Compile the harness; B bodies that do not compile are found from the compiler's line numbers and replaced
    (each such word is a B compile error). Returns (exe, set of bad B indexes)."""
    h = difftest.HOSTS[host]
    bad = set()
    inc = [os.path.join(INC, 'a32')] if arch == 'a32' else []
    flags = ['-std=gnu11', '-O1', '-ffp-contract=off', '-fno-strict-aliasing', '-w'] + \
        (['-DIDIFF_A32'] if arch == 'a32' else []) + (['-DIDIFF_SIMD_C'] if simd == 'c' else [])
    src, exe = os.path.join(work, 'bodies.c'), os.path.join(work, 'harness')
    for _ in range(20):
        lines = write_bodies(src, arch, simd, items, bad)
        cmd = h['cc'] + flags + sum((['-I', d] for d in inc + [INC]), []) + \
            ['-o', exe, os.path.join(HERE, 'idiff_harness.c'), src, '-lm']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode == 0:
            return exe, bad
        new = {lines[int(m)] for m in re.findall(r'bodies\.c:(\d+):\d+: error', r.stderr) if int(m) in lines}
        if not new - bad:
            raise RuntimeError(f'compile ({host}): {r.stderr[-2000:]}')
        bad |= new
    raise RuntimeError(f'compile ({host}): too many B compile errors')


def compare(arch, a, b, dead):
    st, names = (A64_ST, A64_FIELDS) if arch == 'a64' else (A32_ST, A32_FIELDS)
    va, vb = st.unpack(a), st.unpack(b)
    out = []
    for n, x, y in zip(names, va, vb):
        if x != y and n not in dead and n.split('.')[0] not in dead and n != 'pad':
            out.append(f'{n} A={x:x} B={y:x}')
    return out


def run_host(a, hid, picks, rng_seed, la, lb):
    host, simd = HOSTS[hid]
    if a.arch == 'a32':
        simd = 'c'
    pre = difftest.runner(host)
    if pre is None:
        print(f'idiff {a.arch} {hid}: SKIP (no way to run {host} code here: no qemu, no DT_RUNNER_{host.upper()})')
        return None
    pc = A64_CODE if a.arch == 'a64' else A32_CODE
    words = [(pc, w) for _, w in picks]
    ra, rb = lift_all(la, a.arch, simd, words), lift_all(lb, a.arch, simd, words)
    stat, gaps, items, cls_of = Counter(), [], [], []
    for (cl, w), (oka, ta), (okb, tb) in zip(picks, ra, rb):
        dis = valid(a.arch, w)
        if not dis:
            stat['invalid (capstone)'] += 1
            continue
        if not oka:
            stat['A: ' + ta.split(' ')[0]] += 1
            continue
        if RT.search(ta):
            stat['A: runtime call'] += 1
            continue
        if a.arch == 'a32':
            from a32enc import UNPRED_PC, unpredictable
            if cl in UNPRED_PC and re.search(r'\bpc\b', dis) or unpredictable(cl if cl != 'fixture' else 'dp', w):
                stat['unpredictable'] += 1
                continue
        if not okb:
            gaps.append((w, dis, tb))
            continue
        items.append((w, ta, tb))
        cls_of.append(cl)
    if not items:
        print(f'idiff {a.arch} {hid}: no testable words')
        return False
    work = tempfile.mkdtemp(prefix=f'idiff-{a.arch}-{hid}-', dir=a.keep)
    try:
        exe, bad = build(a.arch, host, simd, items, work)
        rng = random.Random(rng_seed)
        cases = os.path.join(work, 'cases.bin')
        n = 0
        with open(cases, 'wb') as f:
            for k, (w, _, _) in enumerate(items):
                for _ in range(a.cases):
                    s = a64_state(rng, w) if a.arch == 'a64' else a32_state(rng, w)
                    f.write(struct.pack('<QQ', k, rng.getrandbits(64)) + s)
                    n += 1
        r = subprocess.run(pre + [exe, cases], capture_output=True, timeout=3600)
        if r.returncode:
            raise RuntimeError(f'harness ({hid}) rc {r.returncode}: {r.stderr.decode(errors="replace")[-800:]}')
        st = A64_ST if a.arch == 'a64' else A32_ST
        rec = struct.Struct(f'<iiq{st.size}s{st.size}s')
        data = r.stdout
        if len(data) != n * rec.size:
            raise RuntimeError(f'harness ({hid}): {len(data) // rec.size} results for {n} cases')
        fails, ran, crash_both = {}, Counter(), 0
        dead = set(x for x in a.dead.split(',') if x)
        for i in range(n):
            k = i // a.cases
            ca, cb, md, sa, sb = rec.unpack_from(data, i * rec.size)
            ran[cls_of[k]] += 1
            if k in bad:
                fails.setdefault(k, ['B does not compile'])
                continue
            if ca and cb:
                crash_both += 1
            if ca != cb:
                fails.setdefault(k, [f'crash A={ca} B={cb}'])
                continue
            d = compare(a.arch, sa, sb, dead) if not ca else []
            if md >= 0:
                d.append(f'memory @+{md:#x}')
            if d:
                fails.setdefault(k, d)
        tested = Counter(cls_of)
        badc = Counter(cls_of[k] for k in fails)
        print(f'idiff {a.arch} {hid}: {len(items)} words, {n} cases ({crash_both} faulted in both), '
              f'{len(fails)} words differ, {len(gaps)} B coverage gaps; skipped {dict(stat)}')
        print(f'idiff {a.arch} {hid}: per class (differ/tested) ' +
              ' '.join(f'{c}:{badc[c]}/{tested[c]}' for c in sorted(tested)))
        for k, d in list(fails.items())[:a.show]:
            w = items[k][0]
            print(f'  DIFF {hid} {w:08x} {valid(a.arch, w):40} {"; ".join(d[:4])}')
            if a.v:
                print(f'       A: {items[k][1][:300]}\n       B: {items[k][2][:300]}')
        for w, dis, why in gaps[:a.show]:
            print(f'  GAP  {hid} {w:08x} {dis:40} B: {why[:120]}')
        return not fails and not (a.strict and gaps)
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--arch', choices=('a64', 'a32'), default='a64')
    ap.add_argument('--lift-a', default=ROOT, help='lifter A (default: this tree, build/glgen-cpp lift-one)')
    ap.add_argument('--lift-b', required=True, help='lifter B: a tree, a .py file or a command')
    ap.add_argument('--hosts', default=None, help='comma list of x86, a64, a64c (default: x86,a64)')
    ap.add_argument('--n', type=int, default=3000, help='words')
    ap.add_argument('--cases', type=int, default=3, help='seeded states per word')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--cls', default='', help='random classes (default all)')
    ap.add_argument('--source', default='fixtures,random')
    ap.add_argument('--dead', default='', help='fields never compared (e.g. fpsr)')
    ap.add_argument('--strict', action='store_true', help='a B coverage gap is a failure')
    ap.add_argument('--keep', help='parent folder for the work folders (kept)')
    ap.add_argument('--show', type=int, default=12)
    ap.add_argument('--py', default=os.environ.get('GUESTLIFTER_PY', sys.executable))
    ap.add_argument('-v', action='store_true')
    a = ap.parse_args()
    if a.keep:
        os.makedirs(a.keep, exist_ok=True)
    rng = random.Random(a.seed)
    try:
        picks = pick_words(a, rng)
        la, lb = lift_cmd(a.lift_a, a.py), lift_cmd(a.lift_b, a.py)
        res = {h: run_host(a, h, picks, a.seed * 7919 + i, la, lb)
               for i, h in enumerate((a.hosts or 'x86,a64').split(','))}
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as e:
        print(f'idiff: ERROR {e}')
        return 2
    ok = all(v is not False for v in res.values()) and any(v for v in res.values())
    print(f'idiff {a.arch}: ' + ', '.join(f'{h} {"PASS" if v else "SKIP" if v is None else "FAIL"}' for h, v in res.items())
          + f' -> {"PASS" if ok else "FAIL"}')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
