"""Differential test of the A32 lifter against unicorn (QEMU's ARM core): random encodings of each instruction class
(synthetic, not taken from any game), run once lifted (C, include/guestlifter/a32/cpu32.h) and once in unicorn, compare r0-r14,
NZCV, GE, Q, s0-s31 / d0-d31 and a 64 KB memory window.

    python3 tests/oracle/test_lift32.py [--n 4000] [--seed 1] [--cls dp,mul,...] [--cc clang]

unicorn is GPL-2: used here as a test oracle only (a separate process, never linked into or shipped with the port).
"""
import argparse
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "guestlifter", "a32"))
try:
    import unicorn as uc  # noqa: E402
    from unicorn import arm_const as U  # noqa: E402
except ImportError:
    print("SKIP: unicorn not installed (optional local test oracle)")
    sys.exit(0)

from lift32 import Lifter, Unsupported  # noqa: E402
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from a32enc import CLASSES, UNPRED_PC, unpredictable, disasm  # noqa: E402,F401
from vfp32 import VfpLifter  # noqa: E402

MEM, MEMSZ = 0x10000000, 0x10000
from a32enc import CODE  # noqa: E402
NREG = 15
STATE = struct.Struct('<15I I I I 32Q')  # r0-r14, nzcv, ge, q, d0-d31
HERE = os.path.dirname(os.path.abspath(__file__))
RUNTIME = os.path.join(ROOT, 'include', 'guestlifter', 'a32')

HARNESS = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include "cpu32.h"
static sigjmp_buf jb;
static void on_sig(int s) { siglongjmp(jb, s); }
volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t l, uint64_t x) { (void)a; (void)l; (void)x; }
void rt32_dispatch(Cpu32 *c) { (void)c; abort(); }
// (the per-site cache of cpu32_state.h GL_IC32_*: here every site takes rt32_dispatch)
const GlIcEnt32 rt32_ic_none = {~0ull, rt32_dispatch};
const GlIcEnt32 *rt32_ic_miss(Cpu32 *c, const GlIcEnt32 **site) { (void)c; (void)site; return &rt32_ic_none; }
void rt32_svc(Cpu32 *c, uint32_t i, uint32_t p) { (void)c; (void)i; (void)p; abort(); }
void rt32_brk(Cpu32 *c, uint32_t i, uint32_t p) { (void)c; (void)i; (void)p; abort(); }
void rt32_udf(Cpu32 *c, uint32_t p) { (void)c; (void)p; abort(); }
uint64_t rt_ticks(void) { return 0; }
typedef struct __attribute__((packed)) { uint32_t r[15], nzcv, ge, q; uint64_t d[32]; } St;
%(fns)s
static void (*const T[])(Cpu32 *) = { %(tab)s };
static const uint32_t W[] = { %(words)s };
int main(int argc, char **argv) {
    uint8_t *m = mmap((void *)%(mem)s, %(memsz)s, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != (void *)%(mem)s) { perror("mmap"); return 1; }
    // the code page, as the oracle maps it: the instruction at its start, zeros after (pc-relative loads read it)
    uint32_t *code = mmap((void *)%(code)s, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (code != (void *)%(code)s) { perror("mmap code"); return 1; }
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) {
        St s; Cpu32 c; memset(&c, 0, sizeof c);
        if (fread(&s, sizeof s, 1, in) != 1 || fread(m, %(memsz)s, 1, in) != 1) return 2;
        code[0] = W[i]; c.excl_addr = ~0u;  // (no exclusive reservation, as after reset)
        memcpy(c.r, s.r, sizeof s.r); c.nzcv = s.nzcv; c.ge = s.ge; c.q = s.q; memcpy(c.v.d, s.d, sizeof s.d);
        struct sigaction sa = {0}; sa.sa_handler = on_sig; sa.sa_flags = SA_NODEFER;
        sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGABRT, &sa, 0); sigaction(SIGFPE, &sa, 0);
        if (sigsetjmp(jb, 1)) { memset(&c, 0, sizeof c); c.r[0] = 0xDEADDEAD; c.r[1] = 0xC0FFEEu; }
        else T[i](&c);
        memcpy(s.r, c.r, sizeof s.r); s.nzcv = c.nzcv; s.ge = c.ge; s.q = c.q; memcpy(s.d, c.v.d, sizeof s.d);
        fwrite(&s, sizeof s, 1, out); fwrite(m, %(memsz)s, 1, out);
    }
    fclose(out); return 0;
}
'''


def rand_state(rng):
    r = []
    for i in range(NREG):
        x = rng.random()
        if x < 0.45:
            r.append(MEM + 0x4000 + rng.randrange(0, 0x8000) & ~(0 if rng.random() < 0.2 else 3))
        elif x < 0.75:
            r.append(rng.randrange(0, 64))
        else:
            r.append(rng.getrandbits(32))
    r[13] = MEM + 0x8000
    nzcv = rng.getrandbits(4) << 28
    ge = rng.getrandbits(4) << 16
    d = []
    for i in range(32):
        k = rng.random()
        if k < 0.6:
            lo = struct.unpack('<I', struct.pack('<f', rng.uniform(-1000, 1000)))[0]
            hi = struct.unpack('<I', struct.pack('<f', rng.uniform(-1000, 1000)))[0]
            d.append(hi << 32 | lo)
        elif k < 0.8:
            d.append(struct.unpack('<Q', struct.pack('<d', rng.uniform(-1e6, 1e6)))[0])
        else:
            d.append(rng.getrandbits(64))
    mem = bytes(rng.getrandbits(8) for _ in range(MEMSZ))
    return r, nzcv, ge, 0, d, mem


def run_unicorn(word, st):
    r, nzcv, ge, q, d, mem = st
    mu = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
    try:  # the newest core the oracle has (crypto, v8 VFP); older unicorn builds keep their default
        mu.ctl_set_cpu_model(U.UC_CPU_ARM_MAX)
    except (AttributeError, uc.UcError):
        pass
    mu.mem_map(MEM, MEMSZ)
    mu.mem_write(MEM, mem)
    mu.mem_map(CODE, 0x1000)
    mu.mem_write(CODE, struct.pack('<I', word))
    mu.reg_write(U.UC_ARM_REG_C1_C0_2, mu.reg_read(U.UC_ARM_REG_C1_C0_2) | (0xF << 20))  # CPACR cp10/11
    mu.reg_write(U.UC_ARM_REG_FPEXC, 0x40000000)
    for i in range(13):
        mu.reg_write(U.UC_ARM_REG_R0 + i, r[i])
    mu.reg_write(U.UC_ARM_REG_SP, r[13])
    mu.reg_write(U.UC_ARM_REG_LR, r[14])
    cpsr = mu.reg_read(U.UC_ARM_REG_CPSR)
    mu.reg_write(U.UC_ARM_REG_CPSR, (cpsr & 0x07F0FFFF & ~0x08000000) | nzcv | ge)
    for i in range(32):
        mu.reg_write(U.UC_ARM_REG_D0 + i, d[i])
    mu.emu_start(CODE, CODE + 4, count=1)
    if mu.reg_read(U.UC_ARM_REG_PC) != CODE + 4:
        raise RuntimeError('pc moved')
    rr = [mu.reg_read(U.UC_ARM_REG_R0 + i) for i in range(13)] + [mu.reg_read(U.UC_ARM_REG_SP),
                                                                 mu.reg_read(U.UC_ARM_REG_LR)]
    cp = mu.reg_read(U.UC_ARM_REG_CPSR)
    dd = [mu.reg_read(U.UC_ARM_REG_D0 + i) for i in range(32)]
    return rr, cp & 0xF0000000, cp & 0x000F0000, (cp >> 27) & 1, dd, bytes(mu.mem_read(MEM, MEMSZ))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--n', type=int, default=3000)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--cls', default=','.join(CLASSES))
    ap.add_argument('--cc', default='clang')
    ap.add_argument('--show', type=int, default=12)
    args = ap.parse_args()
    rng = random.Random(args.seed)
    lifter = Lifter(VfpLifter())
    classes = args.cls.split(',')
    cases = []
    tries = 0
    from collections import Counter
    stat = Counter()
    while len(cases) < args.n and tries < args.n * 60:
        tries += 1
        cl = classes[tries % len(classes)]
        mask, fixed = rng.choice(CLASSES[cl])
        w = fixed | (rng.getrandbits(32) & mask)
        if cl == 'dp' and (w >> 28) == 0:
            w = (w & 0x0FFFFFFF) | (rng.randrange(0, 15) << 28)
        try:
            ins = lifter.lift(w, CODE)
        except Unsupported:
            stat[cl + ':unsupported'] += 1
            continue
        if cl in UNPRED_PC and re.search(r'\bpc\b', disasm(w)) or unpredictable(cl, w):
            stat[cl + ':pc-unpredictable'] += 1  # (the architecture leaves these UNPREDICTABLE: no oracle value)
            continue
        if ins.kind != 'op' or ins.name in ('svc', 'mrc tls', 'mcr tls', 'hint', 'pld') or 'rt_' in ins.code:
            continue
        st = rand_state(rng)
        try:
            ref = run_unicorn(w, st)
        except (uc.UcError, RuntimeError):
            stat[cl + ':oracle-skip'] += 1
            continue
        cases.append((cl, w, ins, st, ref))
        stat[cl] += 1
    print(f'{len(cases)} cases from {tries} encodings: {dict(stat)}')
    with tempfile.TemporaryDirectory() as td:
        fns = '\n'.join(f'static void t_{i}(Cpu32 *c) {{ {ins.code} }}' for i, (_, _, ins, _, _) in enumerate(cases))
        src = HARNESS % {'fns': fns, 'tab': ', '.join(f't_{i}' for i in range(len(cases))), 'mem': hex(MEM),
                         'memsz': hex(MEMSZ), 'code': hex(CODE),
                         'words': ', '.join(f'0x{w:08x}u' for _, w, _, _, _ in cases)}
        cpath, exe = os.path.join(td, 't.c'), os.path.join(td, 't')
        open(cpath, 'w').write(src)
        res = subprocess.run([args.cc, '-std=gnu11', '-O1', '-ffp-contract=off', '-fno-strict-aliasing', '-w',
                              '-I', RUNTIME, cpath, '-o', exe, '-lm'], capture_output=True, text=True)
        if res.returncode:
            print(res.stderr[:4000])
            return 1
        inp, outp = os.path.join(td, 'in'), os.path.join(td, 'out')
        with open(inp, 'wb') as f:
            for _, _, _, (r, nzcv, ge, q, d, mem), _ in cases:
                f.write(STATE.pack(*r, nzcv, ge, q, *d))
                f.write(mem)
        res = subprocess.run([exe, inp, outp], capture_output=True, text=True)
        if res.returncode:
            print('harness failed', res.returncode, res.stderr)
            return 1
        data = open(outp, 'rb').read()
    bad = Counter()
    shown = 0
    rec = STATE.size + MEMSZ
    for i, (cl, w, ins, st, ref) in enumerate(cases):
        got = STATE.unpack_from(data, i * rec)
        gmem = data[i * rec + STATE.size:(i + 1) * rec]
        gr, gn, gge, gq, gd = list(got[:15]), got[15], got[16], got[17], list(got[18:])
        rr, rn, rge, rq, rd, rmem = ref
        diffs = []
        if gr[0] == 0xDEADDEAD and gr[1] == 0xC0FFEE:
            diffs.append('CRASH in lifted code')
        elif gr != rr:
            diffs.append('r' + ','.join(f'{j}:{gr[j]:x}/{rr[j]:x}' for j in range(15) if gr[j] != rr[j]))
        if gn != rn:
            diffs.append(f'nzcv {gn >> 28:x}/{rn >> 28:x}')
        if gge != rge:
            diffs.append(f'ge {gge >> 16:x}/{rge >> 16:x}')
        if (gq & 1) != rq and (gq or rq):
            diffs.append(f'q {gq}/{rq}')
        if gd != rd:
            diffs.append('d' + ','.join(f'{j}:{gd[j]:x}/{rd[j]:x}' for j in range(32) if gd[j] != rd[j])[:200])
        if gmem != rmem:
            k = next(j for j in range(MEMSZ) if gmem[j] != rmem[j])
            diffs.append(f'mem @{MEM + k:x}')
        if diffs:
            bad[cl] += 1
            if shown < args.show:
                shown += 1
                import capstone as cs
                md = cs.Cs(cs.CS_ARCH_ARM, cs.CS_MODE_ARM | cs.CS_MODE_V8)
                d = next(md.disasm(struct.pack('<I', w), CODE), None)
                print(f'MISMATCH [{cl}] {w:08x} {d.mnemonic + " " + d.op_str if d else "?"}: {"; ".join(diffs)}')
                print(f'    C: {ins.code[:300]}')
    total = Counter(c[0] for c in cases)
    print('per class (bad/total):', {k: f'{bad[k]}/{total[k]}' for k in total})
    print(f'{sum(bad.values())} mismatches of {len(cases)}')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
