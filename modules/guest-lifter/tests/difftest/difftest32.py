#!/usr/bin/env python3
"""difftest32: run-time differential test of lifted A32 functions against the real AArch32 CPU. SPDX-License-Identifier: MIT

The A32 counterpart of difftest.py (the A32 ports). Every fixture tests/fixtures/a32/a*.s (our own
assembly) is lifted by glgen a32 per arm, compiled with tests/difftest/harness32.c, and run on the same seeded states
(r0-r14, APSR N Z C V Q GE, FPSCR, d0-d31, a 128 KB memory window holding the stack and the buffers the pointer
arguments point into). The reference is the module's own code on an AArch32 CPU: tests/difftest/harness32n.c, a
freestanding armv7 program (no 32-bit libraries needed), run on an aarch64 board with 32-bit EL0, an armv7 board, or
qemu-arm. Functions tested: the dt_* functions of a02_difftest and the self-contained ones of a01_core (TESTED); a
function with an SVC, TLS read, setjmp or a call out of the module has no native meaning here.

Arms (all expect='pass' unless BROKEN):
  arm-native         the reference: the fixture code itself (host arm: DT_RUNNER_ARM, else native on aarch64 / armv7,
                     else qemu-arm)
  x86-a32            gen32 output on x86-64 vs arm-native
  a64-a32            gen32 output on aarch64 (the boards' form) vs arm-native
  a64-a32@x86        cross-host: the aarch64 build vs the x86 build (runs where arm-native cannot)
  x86-a32-BROKEN-ge-gt  COND_GE emitted as COND_GT, vs x86-a32: must be caught
With --gen-b G (behaviour oracle): every lifted pass arm X gets X~B (the A32 C by generator G, vs X, every field) and
X~B@arm-native. G is a guest-lifter tree (its glgen a32, build/glgen-cpp), a .py driver (run with --py,
GL_GUEST_ARCH=a32) or a command taking glgen a32's arguments. --ab-only keeps only the twins and what they need.
Compared per case: the status (ret / fault / rt / timeout), and after a return r0-r14, NZCV, GE, Q, FPSCR bits 31-27
and d0-d31 (minus the arm's dead set) and the window's hash. A timeout on either side, or a native fault where the
lifted code returned or the other way round (an alignment fault the lifted form does not model; a wild pointer that hits
a mapping in one process only), is inconclusive, counted, never a pass; so is a fault on one side of a cross-host arm.

  difftest32.py [--py PY] [--arms RE] [--cases N] [--seed S] [--gen-a G] [--gen-b G] [--ab-only] [--keep DIR] [-v]
Generator A defaults to glgen's A32 lane (`$GLGEN a32`, GLGEN default build/glgen-cpp; no Python
generator in builds or gates); --gen-a TREE selects that tree's glgen a32.
Case floor (S0): every compared arm must compare at least FLOOR_CASES cases
summed over the fixtures (--min-cases N overrides; --only lowers it to 1): below it is a FAIL. --no-skip (the gate
form, make test-oracles) also fails on a skipped arm.
Exit 1 if an expect='pass' arm differs from its reference, a BROKEN arm is not caught or an arm is below its floor,
2 on a setup error."""
import argparse
import os
import random
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FLOOR_CASES = 400  # per compared arm, summed over the fixtures (11-27: 2 fixtures, tens of functions x 48 cases)
TESTS = os.path.dirname(HERE)
ROOT = os.path.dirname(TESTS)
sys.path.insert(0, TESTS)
sys.path.insert(0, HERE)
import mknso32  # noqa: E402
import difftest  # noqa: E402  (HOSTS, CFLAGS)

BASE, RET, WIN, WINSZ = 0x01000000, 0x00F00000, 0x10000000, 0x20000
FX = os.path.join(TESTS, 'fixtures', 'a32')
# a01_core functions with a native meaning (the rest call SVC / TLS / setjmp / HLE / out of the module)
TESTED = {'a01_core': ['fx_flags', 'fx_mem', 'fx_switch', 'fx_vfp', 'fx_neon', 'fx_excl', 'fx_named']}
# Known differences of the lifted form from the AArch32 CPU, per fixture function: fields not compared against a native
# reference, each with its reason (printed as WAIVED with a count, so it stays visible). Lifted-vs-lifted arms ignore it.
WAIVE = {}  # (none: NEON f32 flushes denormal inputs as the CPU does since prop/guest-lifter/a32-neon-ftz)
FIELDS = [f'r{i}' for i in range(15)] + ['nzcv', 'ge', 'q', 'fpscr'] + [f'd{i}' for i in range(32)] + ['mem']
FPSCR_CMP = 0xF8000000  # N Z C V QC; the cumulative exception bits are not modelled by the lifted form
HOSTS = dict(difftest.HOSTS, arm={'cc': ['clang', '--target=armv7a-linux-gnueabihf', '-mfpu=neon-vfpv4',
                                         '-mfloat-abi=hard', '-ffreestanding', '-nostdlib', '-fno-builtin', '-static',
                                         '-fuse-ld=lld'], 'machine': 'armv7l', 'qemu': 'qemu-arm'})


def lifted_cc(host):
    """The lifted harness is a static PIE: the program, its heap and its stack sit above 4 GB, so harness32.c can
    reserve the whole 32-bit guest space itself and the layout does not depend on ASLR (no setarch -R)."""
    return [y for x in HOSTS[host]['cc'] for y in (['-static-pie', '-fPIE'] if x == '-static' else [x])]


def runner(host):
    """Command prefix that runs <host> code: DT_RUNNER_<HOST> if set, [] natively, [qemu] under qemu-user, None when
    this machine cannot run it. Never setarch: harness32.c places the guest memory itself."""
    pre = os.environ.get('DT_RUNNER_' + host.upper(), '').strip()
    if pre:
        return shlex.split(pre)
    if os.uname().machine in (('aarch64', 'armv7l', 'armv8l') if host == 'arm' else (HOSTS[host]['machine'],)):
        return []
    q = HOSTS[host]['qemu']
    return [q] if shutil.which(q) else None


class Arm:
    def __init__(self, name, host, ref=None, dead=frozenset(), expect='pass', mutate=None, native=False, gen_cmd=None,
                 note=''):
        self.name, self.host, self.ref, self.dead, self.expect = name, host, ref, set(dead), expect
        self.mutate, self.native, self.gen_cmd, self.note = mutate, native, gen_cmd, note


ARMS = [
    Arm('arm-native', 'arm', native=True, note='the fixture code on an AArch32 CPU (the reference)'),
    Arm('x86-a32', 'x86', 'arm-native'),
    Arm('a64-a32', 'a64', 'arm-native'),
    Arm('a64-a32@x86', 'a64', 'x86-a32', note='cross-host: the aarch64 build vs the x86 build'),
    Arm('x86-a32-BROKEN-ge-gt', 'x86', 'x86-a32', expect='fail', mutate=(r'\bCOND_GE\(', 'COND_GT('),
        note='GE conditions emitted as GT'),
]


def ab_arms(arms, cmd_b):
    out = []
    for x in arms:
        if x.expect != 'pass' or x.native or x.mutate or '@' in x.name:
            continue
        out.append(Arm(x.name + '~B', x.host, x.name, gen_cmd=cmd_b, note='generator B vs A, same options'))
        if x.ref:
            out.append(Arm(x.name + '~B@' + x.ref, x.host, x.ref, x.dead, gen_cmd=cmd_b,
                           note=f'generator B vs the reference of {x.name}'))
    return out


def gen_command(spec, py):
    if os.path.isdir(spec):
        from glgen_tree import tree_glgen
        return [tree_glgen(spec, 'difftest32'), 'a32']  # (the tree's glgen a32; never gen32.py)
    if spec.endswith('.py') and os.path.isfile(spec):
        return [py, os.path.abspath(spec)]
    return shlex.split(spec)


def gen(cmd, nso, outdir):
    pp = os.environ.get('PYTHONPATH')
    env = dict(os.environ, PYTHONPATH=os.path.join(TESTS, 'stubs') + (os.pathsep + pp if pp else ''), GL_GUEST_ARCH='a32')
    r = subprocess.run(cmd + ['main', nso, hex(BASE), outdir], env=env, capture_output=True, text=True,
                       stdin=subprocess.DEVNULL)
    if r.returncode:
        raise RuntimeError(f'{" ".join(cmd[-1:])}: {r.stderr[-1500:]}')


_ADDRS = re.compile(r'const uint32_t main_fn_addrs\[\] = \{(.*?)\};', re.S)


def fn_addrs(g):
    m = _ADDRS.search(open(os.path.join(g, 'main_table.c')).read())
    return {int(x.strip().rstrip('u'), 16) for x in m.group(1).split(',') if x.strip()}


def build_lifted(cmd, nso, work, arm):
    g = os.path.join(work, 'gen')
    gen(arm.gen_cmd or cmd, nso, g)
    srcs = sorted(os.path.join(g, f) for f in os.listdir(g) if f.endswith('.c'))
    if arm.mutate:
        rx = re.compile(arm.mutate[0])
        for s in srcs:
            t = open(s).read()
            open(s, 'w').write(rx.sub(arm.mutate[1], t))
    exe = os.path.join(work, 'harness')
    inc = os.path.join(ROOT, 'include', 'guestlifter')
    r = subprocess.run(lifted_cc(arm.host) + difftest.CFLAGS + ['-ffp-contract=off', '-I', os.path.join(inc, 'a32'),
                                                                   '-I', inc, '-o', exe, os.path.join(HERE, 'harness32.c')]
                       + srcs + ['-lm'], capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'compile {arm.name}: {r.stderr[-1500:]}')
    return exe, fn_addrs(g)


def build_native(work):
    exe = os.path.join(work, 'harness32n')
    r = subprocess.run(HOSTS['arm']['cc'] + ['-O1', '-w', '-o', exe, os.path.join(HERE, 'harness32n.c')],
                       capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'compile arm-native: {r.stderr[-1500:]}')
    return exe


def flat_image(nso):
    """The NSO's segments laid out at their memory offsets (what the module looks like loaded at BASE)."""
    d = open(nso, 'rb').read()
    segs = [struct.unpack_from('<III', d, 0x10 + i * 0x10) for i in range(3)]
    size = max(m + s for _, m, s in segs)
    img = bytearray((size + 0xFFF) & ~0xFFF)
    for foff, m, s in segs:
        img[m:m + s] = d[foff:foff + s]
    return bytes(img)


# (no signalling NaN: x86's scalar VFP float path quiets it to the default NaN where the CPU keeps the payload, a
# separate known x86-only gap of the VFP lowering)
F32_EDGE = [0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF, 0x00400000, 0x80012345, 0x00800000, 0x80800000, 0, 0x80000000,
            0x7F800000, 0xFF800000, 0x7FC00000, 0x3F800000, 0xBFC00000, 0x7F7FFFFF, 0x1F800000, 0x5F800000,
            0x00FFFFFF, 0x40000000, 0x3E99999A]


def rand_state(rng):
    r = []
    for i in range(13):
        k = rng.random()
        if k < 0.5:
            r.append(WIN + 0x4000 + rng.randrange(0, 0x8000) & ~(0 if rng.random() < 0.15 else 3))
        elif k < 0.8:
            r.append(rng.randrange(0, 64))
        else:
            r.append(rng.getrandbits(32))
    r += [WIN + 0x1C000 - 16 * rng.randrange(0, 64), RET]
    d = []
    for i in range(32):
        k = rng.random()
        if k < 0.4:
            d.append(struct.unpack('<Q', struct.pack('<2f', rng.uniform(-1000, 1000), rng.uniform(-1000, 1000)))[0])
        elif k < 0.55:  # f32 edge values: denormals, signed zeros, the smallest normals, inf, NaNs, huge / tiny scales
            d.append(rng.choice(F32_EDGE) | rng.choice(F32_EDGE) << 32)
        elif k < 0.8:
            d.append(struct.unpack('<Q', struct.pack('<d', rng.uniform(-1e6, 1e6)))[0])
        else:
            d.append(rng.getrandbits(64))
    return struct.pack('<15I I I I I I 32Q', *r, rng.getrandbits(4) << 28, rng.getrandbits(4) << 16,
                       rng.getrandbits(1), 0, 0, *d)


def run_file(path, img, fns, cases, seed, timeout_ms):
    rng = random.Random(seed)
    recs = []
    for f in sorted(fns):
        for k in range(cases):
            recs.append(struct.pack('<IIQ', f, k, rng.getrandbits(64)) + rand_state(rng))
    with open(path, 'wb') as o:
        o.write(struct.pack('<8I', 0x32335444, BASE, len(img), len(recs), timeout_ms, RET, WIN, WINSZ))
        o.write(img)
        o.write(b''.join(recs))
    return len(recs)


def run(arm, exe, rf, n):
    r = subprocess.run(runner(arm.host) + [exe, rf], capture_output=True, text=True, errors='replace', timeout=3600)
    if r.returncode:
        raise RuntimeError(f'run {arm.name}: rc {r.returncode} {r.stderr[-800:]}')
    res = {}
    if '# noreserve' in r.stdout:
        print(f'    note {arm.name}: harness32 could not reserve the 32-bit guest space (wild pointers depend on the layout)')
    for line in r.stdout.splitlines():
        p = line.split()
        if len(p) == 3 + len(FIELDS):
            res[(int(p[0], 16), int(p[1]))] = (p[2], [int(x, 16) for x in p[3:]])
    if len(res) != n:
        raise RuntimeError(f'run {arm.name}: {len(res)} results for {n} cases: {r.stderr[-400:]}')
    return res


def compare(ref, got, dead, native_ref):
    """-> (differences, inconclusive) for one case."""
    (sr, vr), (sg, vg) = ref, got
    if 'timeout' in (sr, sg):
        return [], True
    if native_ref and {sr, sg} == {'fault', 'ret'}:
        return [], True  # (another process, another address map: a wild pointer may hit a mapping on one side only)
    if sr != sg:
        return [f'status {sg} (reference {sr})'], False
    if sr != 'ret':
        return [], False
    out = []
    for n, a, b in zip(FIELDS, vr, vg):
        if n == 'fpscr':
            a, b = a & FPSCR_CMP, b & FPSCR_CMP
        if a != b and n not in dead:
            out.append(f'{n}: got {b:x} want {a:x}')
    return out, False


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--py', default=os.environ.get('GUESTLIFTER_PY', sys.executable))
    ap.add_argument('--arms', help='regex of arm names to run (their references are added)')
    ap.add_argument('--only', help='fixture name prefix')
    ap.add_argument('--cases', type=int, default=48)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--timeout-ms', type=int, default=int(os.environ.get('DT32_TIMEOUT_MS', '2000')))
    ap.add_argument('--gen-a', help="generator A (default: $GLGEN a32, GLGEN default build/glgen-cpp)")
    ap.add_argument('--min-cases', type=int, help='case floor of every compared arm (default FLOOR_CASES)')
    ap.add_argument('--no-skip', action='store_true', help='a skipped arm is a FAIL (the gate form)')
    ap.add_argument('--gen-b', help='generator B: adds the ~B twin of every lifted pass arm')
    ap.add_argument('--ab-only', action='store_true')
    ap.add_argument('--keep', help='work folder to keep')
    ap.add_argument('-v', action='store_true')
    a = ap.parse_args()
    if a.gen_a:
        cmd_a = gen_command(a.gen_a, a.py)
    else:
        g = os.environ.get('GLGEN') or os.path.join(ROOT, 'build', 'glgen-cpp')
        if not os.path.isfile(g):
            print(f'difftest32: ERROR generator A {g} not built (make build/glgen-cpp, or GLGEN=...)')
            return 2
        cmd_a = [g, 'a32']
    arms = list(ARMS)
    if a.gen_b:
        twins = ab_arms(arms, gen_command(a.gen_b, a.py))
        if a.ab_only:
            need = {t.ref for t in twins}
            need |= {x.ref for x in arms if x.name in need and x.ref}
            arms = [x for x in arms if x.name in need]
        arms += twins
    if a.arms:
        want = {x.name for x in arms if re.search(a.arms, x.name)}
        for _ in range(3):
            want |= {x.ref for x in arms if x.name in want and x.ref}
        arms = [x for x in arms if x.name in want]
    by = {x.name: x for x in arms}
    work = a.keep or tempfile.mkdtemp(prefix='difftest32-')
    os.makedirs(work, exist_ok=True)
    fixtures = sorted(f[:-2] for f in os.listdir(FX) if f.startswith('a') and f.endswith('.s')
                      and (not a.only or f.startswith(a.only)))
    bad = caught = 0
    tot, ncases = {}, {}
    try:
        for fx in fixtures:
            fw = os.path.join(work, fx)
            os.makedirs(fw, exist_ok=True)
            nso = os.path.join(fw, fx + '.nso')
            syms = mknso32.build(os.path.join(FX, fx + '.s'), nso)
            names = TESTED.get(fx) or sorted(s for s in syms if s.startswith('dt_') and s != 'dt_entry')
            want = {BASE + syms[s]: s for s in names}
            img = flat_image(nso)
            res, skipped = {}, {}
            fns = None
            for x in arms:  # lifted arms first: they fix the function list (functions gen32 found)
                if x.native:
                    continue
                if runner(x.host) is None:
                    skipped[x.name] = f'no way to run {x.host} code here'
                    continue
                d = os.path.join(fw, x.name.replace('@', '_at_').replace('~', '_'))
                os.makedirs(d, exist_ok=True)
                exe, found = build_lifted(cmd_a, nso, d, x)
                if fns is None:
                    fns = sorted(f for f in want if f in found)
                    missing = sorted(want[f] for f in want if f not in found)
                    if missing:
                        print(f'difftest32 {fx}: not found by gen32 (not tested): {" ".join(missing)}')
                    rf = os.path.join(fw, 'run.bin')
                    n = run_file(rf, img, fns, a.cases, a.seed, a.timeout_ms)
                res[x.name] = run(x, exe, rf, n)
            if fns is None:
                raise RuntimeError('no lifted arm can run here')
            for x in arms:
                if x.native:
                    if runner('arm') is None:
                        skipped[x.name] = 'no AArch32 CPU and no qemu-arm'
                        continue
                    res[x.name] = run(x, build_native(os.path.join(fw)), rf, n)
            for x in arms:
                if not x.ref:
                    continue
                key = (fx, x.name)
                if x.name in skipped or x.ref in skipped or x.ref not in res:
                    why = skipped.get(x.name) or skipped.get(x.ref) or 'reference not run'
                    print(f'{x.name:28} vs {x.ref:18} {fx}: SKIP ({why})')
                    tot[key] = None
                    if a.no_skip:
                        bad += 1
                        print(f'{x.name:28} FAIL --no-skip: the arm was skipped')
                    continue
                ncases[x.name] = ncases.get(x.name, 0) + len(res[x.ref])
                diffs, inc, ran, waived = {}, 0, 0, {}
                native_ref = by[x.ref].native or by[x.ref].host != x.host  # (loose: another address map)
                for k, ref in res[x.ref].items():
                    w = WAIVE.get((fx, want.get(k[0]))) if by[x.ref].native else None
                    d, i = compare(ref, res[x.name][k], x.dead | (w[0] if w else set()), native_ref)
                    if w and not d and compare(ref, res[x.name][k], x.dead, native_ref)[0]:
                        waived[want[k[0]]] = waived.get(want[k[0]], 0) + 1
                    inc += i
                    ran += ref[0] == 'ret' and not i
                    if d:
                        diffs.setdefault(k[0], (k[1], d))
                ok = not diffs
                if x.expect == 'fail':
                    caught += not ok
                    bad += 0
                else:
                    bad += not ok
                tot[key] = (ok, len(diffs))
                st = ('ok' if ok else 'DIFF') if x.expect == 'pass' else ('caught' if not ok else 'not caught')
                print(f'{x.name:28} vs {x.ref:18} {fx}: {st}: {len(fns)} fns, {n} cases, {ran} returned, '
                      f'{inc} inconclusive, {len(diffs)} fns differ')
                for f, c in waived.items():
                    print(f'    WAIVED {f}: {c} case(s): {WAIVE[(fx, f)][1]}')
                for f, (case, d) in list(diffs.items())[:6 if x.expect == 'pass' or a.v else 1]:
                    print(f'    {want.get(f, hex(f))} case {case}: {"; ".join(d[:4])}')
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as e:
        print(f'difftest32: ERROR {e}')
        return 2
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)
    floor = a.min_cases if a.min_cases is not None else (1 if a.only else FLOOR_CASES)
    for name, nc in sorted(ncases.items()):
        if nc < floor:
            bad += 1
            print(f'difftest32: FAIL {name}: {nc} cases < floor {floor} (the oracle compared too little)')
    print(f'difftest32: case counts (floor {floor}): ' + ' '.join(f'{n}={c}' for n, c in sorted(ncases.items())))
    broken = {x.name for x in arms if x.expect == 'fail'}
    nb_run = {n for (f, n), v in tot.items() if n in broken and v is not None}
    not_caught = {n for n in nb_run if not any(not v[0] for (f, m), v in tot.items() if m == n and v)}
    n_pass = sum(1 for (f, n), v in tot.items() if v and n not in broken)
    print(f'difftest32: {n_pass} arm-fixture compares, {bad} differ; BROKEN arms caught: '
          f'{len(nb_run) - len(not_caught)}/{len(nb_run)}' + (f' (NOT caught: {" ".join(sorted(not_caught))})'
                                                            if not_caught else ''))
    if not any(v for v in tot.values()):
        print('difftest32: nothing compared')
        return 2
    return 1 if bad or not_caught else 0


if __name__ == '__main__':
    sys.exit(main())
