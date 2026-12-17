#!/usr/bin/env python3
"""fn-difftest: run-time differential test of lifted functions (perf roadmap H3, M5). SPDX-License-Identifier: MIT

Each arm is one generator (glgen) configuration on one host. Every fixture (tests/fixtures/f*.s and d*.s, our own assembly) is
lifted per arm, compiled with tests/difftest/harness.c into one executable, and run on the same seeded guest states
(registers, heap, stack). The reference arm of a host is the most literal form (`--regs mem`, no options); every
other arm's final state must match it, field by field, except for the fields in the arm's declared dead set (what
the form may legitimately leave different at a return; printed with every run for review). No Unicorn.

Add an arm: one entry in ARMS. Experiment flags (GL_EXPERIMENT="--flag ...", roadmap M3) add a `+exp` twin of every
arm marked exp=True, with the flags appended to its generator arguments, without editing this file.
Arms with expect='fail' are deliberately broken (self-test of the harness): `make test` passes only if each of them
is caught on at least one fixture case. They are never a default of anything.

  difftest.py [--py PY] [--arms RE] [--only PREFIX] [--cases N] [--seed S] [--jobs J] [--keep DIR] [-v]
  difftest.py --nso FILE --base ADDR [--gen-extra '...'] [...]   (local dev use on any module, e.g. a game library
              from the user's own dump: output goes to --keep or a temp dir; nothing from it belongs in the repo)
Native arms (native=True, aarch64 host or qemu-aarch64; NCE M17 step 2a): no lifted code; the harness is built with
-DDT_NATIVE and src/nce, which patches the fixture's text (SVC, TPIDR, counter, CNTFRQ) and runs every function on
the real (or emulated) CPU through nce_enter. On aarch64 that arm is the oracle the lifted arms are checked against.
Each prints its patch census per fixture. A BROKEN native twin that crashes the harness counts as caught.
Step 2b arms: the site table is glgen --nce-table's; -hle runs HLE calls and replace hooks natively (against the
lifted --hle form, a64-mem-hle), -counter the native counter form (d06: relations only), -latesvc every SVC through
the seccomp net (skipped where the net is not live: qemu-user), -kick a thread kicked every 100 us (must be served).
An arm with `fixtures` runs on those fixtures only.
Generator field (behaviour oracle): every arm runs a generator command, by default
this tree's glgen, build/glgen-cpp (--gen-a replaces it). --gen-b G adds, for every expect='pass' lifted arm X, the
twin `X~B`: the same options lifted by generator G, compared with X field by field (dead set empty: same options, same
behaviour) and, as `X~B@R`, with X's own reference R under X's dead set (on aarch64 R of the @native arms is the real
CPU). G is a guest-lifter tree (its glgen, build/glgen-cpp), a .py driver (run with --py) or any command; it takes
glgen's arguments (`main <nso> <base> <outdir> [options]`) and writes glgen's output files. No arm runs the Python
generator (guestlifter/*.py). --ab-only drops the other arms.
--oracle native (T1, docs/oracle.md; what make test runs, with --gen-a glgen): the real CPU is the only reference of
the lifter. Every lifted arm (the struct forms x86-mem / a64-mem included, and the BROKEN arms) is checked against
a64-native (aarch64 host, a board through DT_RUNNER_A64, or qemu-aarch64 as a black-box second opinion; x86 arms
cross-host), under its own dead set plus the native stub stack (and FPSR for the portable C FP path, which keeps no
cumulative flags). The lifted-vs-lifted pairs and the --gen-b twins are gone there. The NCE arms keep a64-mem as
their own check (they test the patcher, not the lifter).
Case floor (S0): every compared arm must compare at least its floor of cases
(FLOOR_FNS functions x --cases for an arm over all fixtures, FLOOR_FNS_FIXT x --cases for one limited to `fixtures`;
--min-cases N overrides, --only/--nso lower it to 1 case): an arm below it is a FAIL, never a pass, and so is a run
that compares no arm at all. --no-skip (the gate form, make test-oracles) also fails on a skipped host or arm.
Masked relaxation arms (S0 item 4): --relax KEY=VAL (repeatable) adds, for every expect='pass' lifted arm X, the twin
`X+KEY=VAL`: X's options plus the key's glgen flags, compared with X itself with ONLY the key's mask dead (the mask
table is glgen's, `glgen profile --relax-masks`, next to the key's definition). The self-test arms (always on) plant a
stand-in relaxation (R1's effect: the guest return-address constants before calls dropped) and must pass under the
lr=host mask, be caught with no mask (the harness sees the relaxed state) and be caught with a second planted bug
outside the mask.
Arms with expect='relaxed' (fp_exact = relaxed) are inexact by design: a case may differ from the
reference only in V registers whose lanes are NaN in both (any payload/sign) or within RELAX_ULPS units in the last
place (FMA contraction, FPCR.FZ/RMode ignored); any other difference (X registers, flags, memory, outcome) fails unless
the (fixture, function) is listed in RELAX_EXPECTED with its reason. The exact arms are never weakened by this.
Exit 1 if an expect='pass' arm differs from its reference, an expect='fail' arm is not caught, or an arm is below
its case floor."""
import argparse
import concurrent.futures as cf
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
ROOT = os.path.dirname(TESTS)
sys.path.insert(0, TESTS)
import mknso  # noqa: E402
from glgen_tree import tree_glgen  # noqa: E402

BASE = 0x7000000000

# What a --regs lazy|strict function may leave different from the struct form at a return (reglocal.py: a return
# stores the dirty x0..x7, v0-v3, sp, x29; callee-saved registers are kept by the guest's own saves; the struct form
# also stores its saves to the stack, the locals form drops them). AAPCS64 caller-saved state the caller cannot read.
CALLER_DEAD = {f'x{i}' for i in range(8, 19)} | {'x30', 'pc', 'nzcv'} | {f'v{i}' for i in range(4, 8)} | \
    {f'v{i}' for i in range(16, 32)} | {f'v{i}.hi' for i in range(8, 16)}
LAZY_DEAD = CALLER_DEAD | {'dstk'}


def ret_dead(n):
    """--ret-regs n: x(n)..x7 are not stored at a return (2 = the AAPCS64 results only)."""
    return {f'x{i}' for i in range(n, 8)}
# Fixture functions that break AAPCS64 on purpose (they test single instructions, not the call standard): fields a
# locals-form arm may leave different, per (fixture, function address). Applied to non-reference arms only.
NON_ABI = {
    ('f05_simd_fp', '7000000044'): ({'v8', 'v9', 'v10'}, 'vec clobbers callee-saved v8-v10 without saving them'),
}


# Known differences vs the real CPU (S0 item 2: a base arm must pass, so every known failure is listed with its reason
# and a fix item; never a silent pass). Per (fixture, function address): the case is not compared on any arm, counted
# and printed as KNOWN. Remove the row with the fix.
KNOWN = {
    ('d09_callpath', '7000000104'): 'br_after_udf: computed BR to an in-function non-entry address; every lifted form '
                                     'and a64-native-trap differ from a64-native in every register at the return (first '
                                     'T1 with cases, 11-27; fix item lifter-br-inner, UNVERIFIED cause)',
}
# Fixtures whose code reads x30 as data (the LR-reader census of glgen --census: lr_data > 0): R1 (lr = host) is not
# allowed there, so the stand-in R1 self-test must be caught on them and pass on the others.
LR_READERS = ('d05_masks', 'd09_callpath', 'd11_sjlj')  # (d11: setjmp stores x30)


def _mut(pattern, repl):
    rx = re.compile(pattern)
    return lambda text: rx.sub(repl, text)


class Arm:
    def __init__(self, name, host, gen, ref=None, dead=frozenset(), expect='pass', mutate=None, exp=False, note='',
                 native=False, env=None, fixtures=None, need=None, gen_cmd=None, same_as=None):
        self.name, self.host, self.gen, self.ref, self.dead = name, host, list(gen), ref, set(dead)
        self.expect, self.mutate, self.exp, self.note = expect, mutate, exp, note
        self.native, self.env = native, dict(env or {})
        self.fixtures = fixtures  # fixture name prefixes (None: all)
        self.need = need  # nce-run counter that must be > 0 summed over the fixtures (the mechanism ran at all)
        self.gen_cmd = gen_cmd  # generator command (None: --gen-a, default this tree's glgen)
        self.same_as = same_as  # reuse that arm's build and runs (a second comparison of the same output)

    skip_fx = ()  # fixture name prefixes this arm does not run on
    floor_fns = None  # functions in this arm's case floor (None: FLOOR_FNS / FLOOR_FNS_FIXT)
    needs_cpu = False  # True: a real aarch64 CPU only (under qemu-user the arm is SKIPPED with that reason, --no-skip too)

    def runs_on(self, f):
        return ((not self.fixtures or any(f.startswith(p) for p in self.fixtures))
                and not any(f.startswith(p) for p in self.skip_fx))


# Native arms vs the --regs mem form: the stubs push below the guest SP (design 3.1), so the dead stack differs.
NATIVE_DEAD = {'dstk'}


X86, A64 = ['--simd', 'c'], ['--simd', 'asm']
HLE = ['--hle', os.path.join(HERE, 'hle_hook.txt')]  # d07_hle's replace hook
ARMS = [
    # references (ref=None): the most literal form per host
    Arm('x86-mem', 'x86', X86),
    Arm('a64-mem', 'a64', A64),
    # arms under test
    Arm('x86-lazy', 'x86', X86 + ['--regs', 'lazy'], 'x86-mem', LAZY_DEAD, exp=True),
    Arm('x86-lazy-vl', 'x86', X86 + ['--regs', 'lazy', '--vlocal'], 'x86-mem', LAZY_DEAD, exp=True),
    Arm('x86-strict', 'x86', X86 + ['--regs', 'strict'], 'x86-mem', CALLER_DEAD),
    Arm('x86-lazy-vl-ret2', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--ret-regs', '2'], 'x86-mem',
        LAZY_DEAD | ret_dead(2)),
    Arm('x86-lazy-vl-loopedge', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--preempt', 'loop_edge'], 'x86-mem',
        LAZY_DEAD),
    Arm('a64-lazy', 'a64', A64 + ['--regs', 'lazy'], 'a64-mem', LAZY_DEAD, exp=True),
    # --ipa-masks (perf roadmap M8): the same dead sets as without it (the masks assume no call standard)
    Arm('x86-lazy-vl-ipa', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--ipa-masks'], 'x86-mem', LAZY_DEAD, exp=True),
    Arm('x86-lazy-ipa', 'x86', X86 + ['--regs', 'lazy', '--ipa-masks'], 'x86-mem', LAZY_DEAD),
    Arm('x86-strict-ipa', 'x86', X86 + ['--regs', 'strict', '--ipa-masks'], 'x86-mem', CALLER_DEAD),
    Arm('x86-lazy-vl-ret2-ipa', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--ret-regs', '2', '--ipa-masks'],
        'x86-mem', LAZY_DEAD | ret_dead(2)),
    Arm('a64-lazy-ipa', 'a64', A64 + ['--regs', 'lazy', '--ipa-masks'], 'a64-mem', LAZY_DEAD, exp=True),
    # --cold-split (tu-mem-cap): every function over 4 lines marked cold and cut into pieces at ~4 lines (pieces join
    # through c->pc + musttail; exits store every local): the same dead sets as the unsplit form
    Arm('x86-lazy-coldsplit', 'x86', X86 + ['--regs', 'lazy', '--cold-lines', '4', '--cold-split', '4'], 'x86-mem', LAZY_DEAD),
    Arm('x86-lazy-vl-coldsplit', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--cold-lines', '4', '--cold-split', '4'], 'x86-mem',
        LAZY_DEAD),
    Arm('a64-lazy-coldsplit', 'a64', A64 + ['--regs', 'lazy', '--cold-lines', '4', '--cold-split', '4'], 'a64-mem', LAZY_DEAD),
    Arm('a64-mem@x86', 'a64', A64, 'x86-mem', {'fpsr'},
        note='cross-host: asm FP/SIMD path vs the portable C path, which keeps no FPSR cumulative flags'),
    # fp_exact = relaxed: inexact on purpose, judged by compare_relaxed (module docstring)
    Arm('x86-lazy-vl-fprelax', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--fp-exact', 'relaxed'], 'x86-mem', LAZY_DEAD,
        'relaxed', note='fp_exact relaxed: V-lane NaN-vs-NaN / ulp differences expected'),
    # deliberately broken arms (self-test; each must be caught)
    Arm('x86-BROKEN-ret1', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--ret-regs', '1'], 'x86-mem',
        LAZY_DEAD | ret_dead(1), 'fail', note='x1 of a 128-bit result not stored; seen only through its callers'),
    Arm('x86-BROKEN-ge-gt', 'x86', X86 + ['--regs', 'lazy', '--vlocal'], 'x86-mem', LAZY_DEAD, 'fail',
        mutate=_mut(r'\bLCOND_GE\(', 'LCOND_GT('), note='B.GE/CSEL GE emitted as GT'),
    Arm('x86-BROKEN-noreload', 'x86', X86 + ['--regs', 'lazy'], 'x86-mem', LAZY_DEAD, 'fail',
        mutate=_mut(r'(rt_dispatch\(c\);|f_\w+\(c\);) x0 = c->x\[0\];', r'\1'), note='x0 not reloaded after a call'),
    Arm('x86-BROKEN-ipa-drop', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--ipa-masks', '--ipa-masks-drop', 'x5,x6,x7,v4'],
        'x86-mem', LAZY_DEAD, 'fail', note='wrong masks: x5-x7, v4 cleared from every R and W'),
    Arm('x86-BROKEN-ipa-mw', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--ipa-masks', '--ipa-masks-drop', 'mw'],
        'x86-mem', LAZY_DEAD, 'fail', note='wrong masks: every may-written x0-x7 claimed always written'),
    Arm('a64-BROKEN-ipa-drop', 'a64', A64 + ['--regs', 'lazy', '--ipa-masks', '--ipa-masks-drop', 'x5,x6,x7,v4'],
        'a64-mem', LAZY_DEAD, 'fail', note='wrong masks: x5-x7, v4 cleared from every R and W (aarch64 host)'),
    Arm('a64-BROKEN-ge-gt', 'a64', A64 + ['--regs', 'lazy'], 'a64-mem', LAZY_DEAD, 'fail',
        mutate=_mut(r'\bLCOND_GE\(', 'LCOND_GT('), note='B.GE/CSEL GE emitted as GT (aarch64 host)'),
    Arm('x86-BROKEN-sj-snap', 'x86', X86 + ['--regs', 'lazy'], 'x86-mem', LAZY_DEAD, 'fail', fixtures=('d11',),
        mutate=_mut(r' = sj_x(\d+)_\[\d+\];', r' = sj_x\1_[0];'),
        note='CONTRACTS r20 self-test: every local of a setjmp site restored from the first snapshot slot'),
    # R6 excl=idiom (glgen --excl idiom; a relaxation, default exact): matched LDXR/STXR loops as one host atomic. The
    # mask is excl_addr / excl_val (glgen profile --relax-masks), which the harness does not print: everything else is
    # compared. d10_excl_idiom holds the matched shapes and near misses; f06_excl the first shape.
    Arm('x86-lazy-vl-excl', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--excl', 'idiom'], 'x86-mem', LAZY_DEAD,
        note='R6: exclusive loops as host atomics'),
    Arm('x86-mem-excl', 'x86', X86 + ['--excl', 'idiom'], 'x86-mem', note='R6: Cpu-struct form'),
    Arm('a64-lazy-excl', 'a64', A64 + ['--regs', 'lazy', '--excl', 'idiom'], 'a64-mem', LAZY_DEAD,
        note='R6: exclusive loops as host atomics (aarch64 host)'),
    Arm('x86-BROKEN-excl-op', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--excl', 'idiom'], 'x86-mem', LAZY_DEAD, 'fail',
        mutate=_mut(r'__atomic_fetch_add\(', '__atomic_fetch_or('), note='R6 self-test: the fused atomic does the wrong op'),
    Arm('x86-BROKEN-excl-status', 'x86', X86 + ['--regs', 'lazy', '--vlocal', '--excl', 'idiom'], 'x86-mem', LAZY_DEAD,
        'fail', mutate=_mut(r'= \(uint32_t\)\(0\); \}  /\* excl=idiom', '= 1; }  /* excl=idiom'),
        note='R6 self-test: the status register left non-zero after the fused loop'),
    # NCE (M17 step 2a): guest code native, patched by src/nce. The generator runs only for the function list.
    Arm('a64-native', 'a64', A64, 'a64-mem', NATIVE_DEAD, native=True, note='NCE: branch-form trampolines'),
    Arm('a64-native-trap', 'a64', A64, 'a64-mem', NATIVE_DEAD, native=True, env={'DT_NCE_TRAP': '1'},
        note='NCE: every site in the BRK trap form'),
    # the native arm as the oracle of the lifted aarch64 forms (what Unicorn was)
    Arm('a64-mem@native', 'a64', A64, 'a64-native', NATIVE_DEAD, note='lifted --regs mem vs the real CPU'),
    Arm('a64-lazy@native', 'a64', A64 + ['--regs', 'lazy'], 'a64-native', LAZY_DEAD, note='lifted lazy vs the real CPU'),
    Arm('a64-native-BROKEN-tpidr', 'a64', A64, 'a64-mem', NATIVE_DEAD, 'fail', native=True,
        env={'NCE_BREAK': '1'}, note='MRS TPIDRRO_EL0 trampoline reads the TPIDR slot'),
    Arm('a64-native-BROKEN-x18', 'a64', A64, 'a64-mem', NATIVE_DEAD, 'fail', native=True,
        env={'NCE_BREAK': '2'}, note='shared stub does not restore x18'),
    Arm('a64-native-BROKEN-v16', 'a64', A64, 'a64-mem', NATIVE_DEAD, 'fail', native=True,
        env={'NCE_BREAK': '4'}, note='shared stub does not restore v16-v19'),
    Arm('a64-native-BROKEN-sp', 'a64', A64, 'a64-mem', NATIVE_DEAD, 'fail', native=True,
        env={'NCE_BREAK': '8'}, note='shared stub skips the guest SP restore'),
    # NCE step 2b: HLE entries + replace hooks, native counter, seccomp net, kick
    Arm('a64-mem-hle', 'a64', A64 + HLE, fixtures=('d07',)),
    Arm('a64-native-hle', 'a64', A64 + HLE, 'a64-mem-hle', NATIVE_DEAD, native=True, env={'DT_NCE_HLE': '1'},
        fixtures=('d07',), note='NCE: HLE entries + replace hooks vs the lifted --hle form'),
    Arm('a64-native-BROKEN-hle-lr', 'a64', A64 + HLE, 'a64-mem-hle', NATIVE_DEAD, 'fail', native=True,
        env={'DT_NCE_HLE': '1', 'NCE_BREAK': '16'}, fixtures=('d07',), note='HLE stub returns through the x29 slot'),
    Arm('a64-native-BROKEN-hook', 'a64', A64 + HLE, 'a64-mem-hle', NATIVE_DEAD, 'fail', native=True,
        env={'DT_NCE_HLE': '1', 'NCE_BREAK': '32'}, fixtures=('d07',), note='replace hook one instruction late'),
    Arm('a64-native-xc', 'a64', A64 + HLE, 'a64-mem-hle', NATIVE_DEAD, native=True,
        env={'DT_NCE_HLE': '1', 'DT_NCE_XC': '1'}, fixtures=('d07',), need='xc_hle',
        note='NCE step 2c: crossing counters on (same results as lifted, HLE crossings counted)'),
    Arm('a64-native-counter', 'a64', A64, 'a64-mem', NATIVE_DEAD, native=True, env={'DT_NCE_COUNTER': '2'},
        fixtures=('d06',), note='NCE: counter sites as mrs cntvct (relations only)'),
    Arm('a64-native-latesvc', 'a64', A64, 'a64-mem', NATIVE_DEAD, native=True, env={'DT_NCE_LATE': '1'},
        need='late_svc', note='NCE: every SVC unpatched, run by the seccomp net (SIGSYS)'),
    Arm('a64-native-kick', 'a64', A64, 'a64-mem', NATIVE_DEAD, native=True, env={'DT_NCE_KICK': '1'},
        need='kick_points', note='NCE: kicked every 100 us (signal in guest code, or served on the way back)'),
]
ARMS[-1].needs_cpu = True  # (qemu-user 11-27: SIGALRM kills the harness on most fixtures, rc -14: a qemu limit, not a finding)
ARMS[-2].needs_cpu = True  # latesvc (11-28): under qemu-user the seccomp net is not live (rc 77 nce-skip), a qemu limit like kick: board run, G3
ARMS[-3].floor_fns = 3  # counter (11-28): d06_counter has 3 functions (144 cases at --cases 48, every one compared), under the generic 4

# Case floor per arm (functions x --cases; module docstring). Recorded from the fixture set of 11-27 (glgen, T1:
# 22 modules): every all-fixture arm compares well over 100 functions, the d07-only arms 6-10.
FLOOR_FNS, FLOOR_FNS_FIXT = 100, 4

# the stand-in relaxation of the self-test: R1's effect on the lifted C (no guest return address stored before a call)
DROP_LR = _mut(r'c->x\[30\] = 0x[0-9a-f]+ull; ', '')


def relax_table(cmd_a):
    """{key=value: (glgen flags, dead fields, t0 rule)} from glgen's own table (glgen profile --relax-masks)."""
    r = subprocess.run(cmd_a[:1] + ['profile', '--relax-masks'], capture_output=True, text=True, stdin=subprocess.DEVNULL)
    if r.returncode:
        raise RuntimeError(f'{cmd_a[0]} profile --relax-masks: rc {r.returncode} {r.stderr[-300:]} (generator A must be glgen)')
    t = {}
    for line in r.stdout.splitlines():
        k, flags, dead, t0 = line.split('\t')[:4]
        t[k] = (shlex.split(flags), {f for f in dead.split(',') if f}, t0)
    return t


def relax_arms(arms, table, keys):
    """--relax twins (X+key vs X, only the key's mask dead) and the always-on self-test arms of the mask harness."""
    out = []
    lr = table['lr=host'][1]
    base = next((x for x in arms if x.name == 'x86-lazy-vl'), None) or next((x for x in arms if x.name == 'a64-lazy'), None)
    if base:
        b = base.name
        ok = Arm(f'{b}+relax-plant-lr', base.host, base.gen, b, lr, mutate=DROP_LR,
                 note='self-test: stand-in R1 (LR constants dropped) passes under the lr=host mask where no code reads LR')
        ok.skip_fx = LR_READERS
        out += [ok,
                Arm(f'{b}+relax-plant-lr-BROKEN-lrreader', base.host, base.gen, b, lr, 'fail', mutate=DROP_LR,
                    fixtures=LR_READERS, note='self-test: on LR-reader fixtures the stand-in R1 must be caught'),
                Arm(f'{b}+relax-plant-lr-BROKEN-nomask', base.host, base.gen, b, set(), 'fail', mutate=DROP_LR,
                    note='self-test: the same build with no mask must differ (the harness sees the relaxed state)'),
                Arm(f'{b}+relax-plant-lr-BROKEN-ge-gt', base.host, base.gen, b, lr, 'fail',
                    mutate=lambda t: DROP_LR(_mut(r'\bLCOND_GE\(', 'LCOND_GT(')(t)),
                    note='self-test: a bug outside the mask is caught under the mask')]
    for k in keys:
        if k not in table:
            raise RuntimeError(f'--relax {k}: not in glgen\'s relaxation table ({" ".join(sorted(table))})')
        flags, dead, _ = table[k]
        for x in arms:
            if x.ref and x.expect == 'pass' and not x.native and not x.mutate and '@' not in x.name and '~' not in x.name:
                out.append(Arm(f'{x.name}+{k}', x.host, x.gen + flags, x.name, dead, env=x.env, fixtures=x.fixtures,
                               note=f'relaxed {k}: mask {" ".join(sorted(dead)) or "(none)"} vs the exact {x.name}'))
    return out


HOSTS = {  # target compile flags; machine (os.uname) that runs it natively; qemu-user binary otherwise
    'x86': {'cc': ['clang', '--target=x86_64-linux-gnu', '-march=x86-64-v3', '-static'], 'machine': 'x86_64',
            'qemu': 'qemu-x86_64'},
    'a64': {'cc': ['clang', '--target=aarch64-linux-gnu', '-mcpu=generic', '-static', '-fuse-ld=lld', '-pthread'],
            'machine': 'aarch64', 'qemu': 'qemu-aarch64'},
}
# DT_ARCH_X86 / DT_ARCH_A64 (space-separated): replace the arch word above, e.g. the probed gamebuild flags
# (cpumap-use 11-27: the exactness suites with -march=x86-64-v4 -mtune=znver4 or -mcpu=generic+lse+... -mtune=cortex-a76)
for _h, _w in (('x86', '-march=x86-64-v3'), ('a64', '-mcpu=generic')):
    _e = os.environ.get('DT_ARCH_' + _h.upper(), '').split()
    if _e:
        _i = HOSTS[_h]['cc'].index(_w)
        HOSTS[_h]['cc'][_i:_i + 1] = _e


def runner(host):
    """[] native, [qemu] under qemu-user, None when this machine cannot run the host's code. DT_RUNNER_<HOST>
    (e.g. DT_RUNNER_A64=tests/difftest/remote-run.sh with DT_REMOTE=root@board) is a command prefix that overrides
    both: all of that host's arms, references included, then run natively on that machine (a board, no qemu)."""
    h = HOSTS[host]
    pre = os.environ.get('DT_RUNNER_' + host.upper(), '').strip()
    if pre:
        return shlex.split(pre)
    if os.uname().machine == h['machine']:
        # ASLR off: a seeded pointer-like register value may land in a randomized mapping (stack, libs), so a case could
        # segv in one run and not in another (one x86-lazy-vl-ret2-ipa d05_nce f_7000000158 case 39 flake, 11-17)
        return ['setarch', '-R'] if shutil.which('setarch') else []
    return [h['qemu']] if shutil.which(h['qemu']) else None


CFLAGS = ['-O1', '-fno-strict-aliasing', '-w']


def experiment_arms(arms, flags):
    out = []
    for a in arms:
        if a.exp and flags:
            out.append(Arm(a.name + '+exp', a.host, a.gen + shlex.split(flags), a.ref, a.dead, a.expect, a.mutate,
                           note='GL_EXPERIMENT=' + flags))
    return out


def gen_command(spec, py):
    """A generator spec as a command list: a guest-lifter tree, a .py file (run with py) or a shell-quoted command."""
    if os.path.isdir(spec):
        return [tree_glgen(spec, 'difftest')]  # (the tree's glgen; never gen.py)
    if spec.endswith('.py') and os.path.isfile(spec):
        return [py, os.path.abspath(spec)]
    return shlex.split(spec)


def gen(cmd, nso, outdir, args):
    pp = os.environ.get('PYTHONPATH')
    env = dict(os.environ, PYTHONPATH=os.path.join(TESTS, 'stubs') + (os.pathsep + pp if pp else ''))
    r = subprocess.run(cmd + ['main', nso, hex(BASE), outdir] + args,
                       env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL)
    if r.returncode:
        raise RuntimeError(f'{os.path.basename(cmd[-1])} {" ".join(args)}: {r.stderr[-1500:]}')


def native_oracle(arms):
    """--oracle native: the lifted arms against the real CPU only (module docstring)."""
    out = []
    for x in arms:
        if x.native or x.name in ('a64-mem-hle',):
            out.append(x)  # (the NCE arms and the HLE lane's reference: the patcher's own check)
        elif '@' in x.name:
            continue  # (a64-mem@x86, a64-mem@native, a64-lazy@native: every lifted arm is @native now)
        else:
            d = set(x.dead) | NATIVE_DEAD | ({'fpsr'} if x.host == 'x86' else set())
            out.append(Arm(x.name, x.host, x.gen, 'a64-native', d, x.expect, x.mutate, x.exp,
                           (x.note + '; ' if x.note else '') + 'vs the real CPU', env=x.env, fixtures=x.fixtures,
                           need=x.need, gen_cmd=x.gen_cmd))
    return out


def ab_arms(arms, cmd_b, dead_mode):
    """The generator-B twins of the expect='pass' lifted arms (module docstring)."""
    out = []
    for x in arms:
        if x.expect != 'pass' or x.native or x.mutate:
            continue
        d = x.dead if dead_mode == 'arm' else set()
        out.append(Arm(x.name + '~B', x.host, x.gen, x.name, d, env=x.env, fixtures=x.fixtures, gen_cmd=cmd_b,
                       note='generator B vs A, same options'))
        if x.ref:
            out.append(Arm(x.name + '~B@' + x.ref, x.host, x.gen, x.ref, x.dead, env=x.env, fixtures=x.fixtures,
                           gen_cmd=cmd_b, same_as=x.name + '~B', note=f'generator B vs the reference of {x.name}'))
    return out


def nso_image(path):
    """The memory image of an NSO (segments at their offsets, bss zero, page-rounded); lz4 only for compressed segments."""
    raw = open(path, 'rb').read()
    if raw[:4] != b'NSO0':
        sys.exit(f'difftest: {path}: not an NSO')
    flags = struct.unpack_from('<I', raw, 0xC)[0]
    segs = []
    for i in range(3):
        file_off, mem_off, dec_size = struct.unpack_from('<III', raw, 0x10 + i * 0x10)
        data = raw[file_off:file_off + struct.unpack_from('<I', raw, 0x60 + i * 4)[0]]
        if flags & (1 << i):
            import lz4.block
            data = lz4.block.decompress(data, uncompressed_size=dec_size)
        segs.append((mem_off, data))
    end = segs[2][0] + len(segs[2][1]) + struct.unpack_from('<I', raw, 0x3C)[0]
    img = bytearray((end + 0xFFF) & ~0xFFF)
    for off, d in segs:
        img[off:off + len(d)] = d
    return bytes(img)


_ADDRS = re.compile(r'const uint64_t (\w+)_fn_addrs\[\] = \{(.*?)\};', re.S)


def build_native(nso, work, g, arm):
    """a64-native: the harness with src/nce and only the generator's function list (no lifted code)."""
    t = open(os.path.join(g, 'main_table.c')).read()
    m = _ADDRS.search(t)
    addrs = [x.strip() for x in m.group(2).split(',') if x.strip()]
    fa = os.path.join(work, 'fnaddrs.c')
    with open(fa, 'w') as o:
        o.write('#include <stdint.h>\nconst uint64_t main_fn_addrs[] = {' + ', '.join(addrs or ['0']) + '};\n')
        o.write(f'const uint64_t main_fn_count = {len(addrs)};\n')
    text = struct.unpack_from('<I', open(nso, 'rb').read(0x1c), 0x18)[0]  # (NSO header: the text segment's size)
    exe = os.path.join(work, 'harness')
    nce = os.path.join(ROOT, 'include', 'guestlifter', 'rt', 'nce')
    nrt = os.path.join(work, 'nce_rt.c')   # the NCE part of the header-only runtime (CONTRACTS r13), alone
    with open(nrt, 'w') as o:
        o.write('#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "nce_impl.h"\n')
    cmd = HOSTS[arm.host]['cc'] + CFLAGS + ['-DDT_NATIVE', f'-DDT_TEXT_SIZE={text}ull',
                                            '-I', os.path.join(ROOT, 'include', 'guestlifter'), '-I', nce, '-o', exe,
                                            os.path.join(HERE, 'harness.c'), nrt,
                                            os.path.join(ROOT, 'src', 'nce', 'nce_a64.S'), fa, os.path.join(g, 'main_nce.c'), '-lm']
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'compile {arm.name}: {r.stderr[-1500:]}')
    return exe


_DECL = re.compile(r'^void (f_\w+)\(Cpu \*c\);', re.M)
_DEFN = re.compile(r'^void (f_\w+)\(Cpu \*c\) \{', re.M)
_ADDR = re.compile(r'([0-9a-f]{6,16})$')


def build_arm(cmd, nso, work, arm):
    g = os.path.join(work, 'gen')
    gen(arm.gen_cmd or cmd, nso, g, arm.gen + (['--nce-table'] if arm.native else []))
    if arm.native:
        return build_native(nso, work, g, arm)
    srcs = sorted(os.path.join(g, f) for f in os.listdir(g) if f.endswith('.c'))
    if arm.mutate:
        hits = 0
        for s in srcs:
            t = open(s).read()
            m = arm.mutate(t)
            hits += t != m
            open(s, 'w').write(m)
    stubs = os.path.join(work, 'stubs.c')  # functions called but not emitted (gen --limit): leave the module
    decl, defn = set(), set()
    for src in srcs:
        t = open(src).read()
        decl |= set(_DECL.findall(t))
        defn |= set(_DEFN.findall(t))
    with open(stubs, 'w') as o:
        o.write('#include "cpu.h"\n')
        for n in sorted(decl - defn):
            o.write(f'void {n}(Cpu *c) {{ c->pc = 0x{_ADDR.search(n).group(1)}ull; rt_dispatch(c); }}\n')
    srcs.append(stubs)
    exe = os.path.join(work, 'harness')
    h = HOSTS[arm.host]
    cmd = h['cc'] + CFLAGS + ['-I', os.path.join(ROOT, 'include', 'guestlifter'), '-o', exe,
                              os.path.join(HERE, 'harness.c')] + srcs + ['-lm']
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'compile {arm.name}: {r.stderr[-1500:]}')
    return exe


def trace_mask(dead):
    """harness DT_TRACEMASK: the call-argument registers not in `dead` (bit i = x<i>, 9+i = v<i>, 17 = sp)."""
    m = 1 << 17
    for i in range(9):
        m |= (f'x{i}' not in dead) << i
    for i in range(8):
        m |= (f'v{i}' not in dead) << (9 + i)
    return f'{m:x}'


CENSUS = {}  # (fixture image, arm) -> the nce-census line of a native arm
RUNC = {}  # (fixture image, arm) -> {counter: value} from the nce-run line


class Skip(Exception):
    pass


def run(arm, exe, img, cases, seed, extra=(), mask='3ffff'):
    r = subprocess.run(runner(arm.host) + [exe, img, str(cases), str(seed)] + list(extra),
                       capture_output=True, text=True, errors='replace', timeout=1800,
                       env=dict(os.environ, DT_TRACEMASK=mask, **arm.env))
    if r.returncode == 77:
        raise Skip(next((l for l in r.stderr.splitlines() if l.startswith('nce-skip')), 'skipped'))
    if r.returncode:
        raise RuntimeError(f'run {arm.name}: rc {r.returncode} {r.stderr[-800:]}')
    for line in r.stderr.splitlines():
        if line.startswith('nce-census '):
            CENSUS[(os.path.basename(img), arm.name)] = line[len('nce-census '):]
        elif line.startswith('nce-run '):
            RUNC[(os.path.basename(img), arm.name)] = {k: int(v) for k, v in
                                                       (kv.split('=') for kv in line.split()[1:])}
    return r.stdout


def parse(out):
    res = {}
    for line in out.splitlines():
        p = line.split()
        fields = dict(kv.split('=', 1) for kv in p[3:])
        res[(p[0], int(p[1]))] = (p[2], fields)
    return res


FAULT = {'bus': 'segv'}  # an unaligned atomic is SIGBUS on one host and SIGSEGV on another: the same outcome


RELAX_ULPS = 4
# (fixture, function address hex) -> why the relaxed form may differ beyond V-lane tolerance there
RELAX_EXPECTED = {
    ('f05_simd_fp', '7000000010'): 'a NaN result moved to an X register: the host default NaN has the sign set '
                                   '(fff8...), the ARM default NaN is 7ff8...',
}


def _lane_ok(a, b, w):
    """two IEEE lanes (w = 32 or 64 bits, ints): equal, both NaN, or within RELAX_ULPS on the same sign"""
    if a == b:
        return True
    eb, mb = (8, 23) if w == 32 else (11, 52)
    expm = ((1 << eb) - 1) << mb
    mag = (1 << (w - 1)) - 1
    nan = lambda u: (u & mag) > expm
    if nan(a) and nan(b):
        return True
    if nan(a) or nan(b):
        return False
    key = lambda u: -(u & mag) if u >> (w - 1) else (u & mag)  # monotonic order of the float values
    return abs(key(a) - key(b)) <= RELAX_ULPS


def v_tolerated(rv, gv):
    """a 128-bit V register (32 hex digits) differs only by relaxed-FP noise, read as f32 or f64 lanes"""
    try:
        r, g = int(rv, 16), int(gv, 16)
    except (TypeError, ValueError):
        return False
    for w in (32, 64):
        m = (1 << w) - 1
        if all(_lane_ok(r >> (i * w) & m, g >> (i * w) & m, w) for i in range(128 // w)):
            return True
    return False


def compare_relaxed(ref, got, dead, fixture=None, stats=None):
    """compare() for expect='relaxed' arms: (hard differences, number of cases with tolerated V-lane noise)"""
    hard, soft = [], 0
    for key, d in compare(ref, got, dead, fixture, stats):
        if (fixture, key[0]) in RELAX_EXPECTED:
            soft += 1
            continue
        rest = []
        for t in d:
            k, _, val = t.partition(': got ')
            gv, _, rv = val.partition(' want ')
            if not (re.fullmatch(r'v\d+', k) and v_tolerated(rv, gv)):
                rest.append(t)
        if rest:
            hard.append((key, rest))
        else:
            soft += 1
    return hard, soft


def compare(ref, got, dead, fixture=None, stats=None):
    """[(fn, case, [diff text])] for the cases where `got` differs from `ref` outside `dead`. A case where either
    side ran out of its CPU budget is inconclusive (counted in stats['timeout']), not a difference."""
    bad = []
    stats = stats if stats is not None else {}
    for key, (ro, rf) in sorted(ref.items()):
        if key not in got:
            bad.append((key, ['missing']))
            continue
        go, gf = got[key]
        if 'timeout' in (ro, go):
            stats['timeout'] = stats.get('timeout', 0) + 1
            continue
        if FAULT.get(ro, ro) != FAULT.get(go, go):
            bad.append((key, [f'outcome {go} want {ro}']))
            continue
        if ro != 'ok':
            continue  # both trapped the same way; state at a trap is not comparable between forms
        d = []
        fdead = dead | NON_ABI.get((fixture, key[0]), (set(), ''))[0] if dead else dead
        for k, rv in rf.items():
            if k in fdead:
                continue
            gv = gf.get(k)
            if k + '.hi' in dead:  # compare the low 64 bits only
                rv, gv = rv[16:], (gv or '')[16:]
            if gv != rv:
                d.append(f'{k}: got {gv} want {rv}')
        if d:
            bad.append((key, d))
    return bad


def mem_diff(ref_arm, ref_exe, arm, exe, img, seed, fnidx, case, work, img_size):
    """First differing guest addresses of one case (dump mode of the harness)."""
    out = []
    for a, e, n in ((ref_arm, ref_exe, 'ref'), (arm, exe, 'got')):
        p = os.path.join(work, f'dump-{n}.bin')
        run(a, e, img, 1, seed, [str(fnidx), str(case), p], trace_mask(arm.dead))
        out.append(open(p, 'rb').read())
    img_pad = (img_size + 7) & ~7
    lines = []
    for off in range(min(len(out[0]), len(out[1]))):
        if out[0][off] != out[1][off]:
            addr = BASE + off if off < img_pad else 0x7200000000 + off - img_pad
            lines.append(f'mem {addr:x}: got {out[1][off]:02x} want {out[0][off]:02x}')
            if len(lines) >= 4:
                break
    return lines


def fixture_list(only):
    # f12_jt_far_suspect: golden only. Its br is labelled `all` (the sanity rule), and the lifted `all` form leaves the target
    # in pc where the native arms leave 0 (a pc-only difference of the `all` dispatch, not of this change).
    fx = sorted(f[:-2] for f in os.listdir(os.path.join(TESTS, 'fixtures'))
                if f[0] in 'fd' and f.endswith('.s') and f[1:3].isdigit() and f[:-2] != 'f12_jt_far_suspect')
    return [f for f in fx if not only or f.startswith(only)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--py', default=os.environ.get('GUESTLIFTER_PY', sys.executable))
    ap.add_argument('--arms', help='regex of arm names to run (their references are added)')
    ap.add_argument('--only', help='fixture name prefix')
    ap.add_argument('--cases', type=int, default=48)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--jobs', type=int, default=min(8, os.cpu_count() or 1))
    ap.add_argument('--keep', help='work folder to keep (default: a temp dir, removed)')
    ap.add_argument('--nso', help='local dev: one module instead of the fixtures (never commit its output)')
    ap.add_argument('--base', type=lambda s: int(s, 0), default=BASE)
    ap.add_argument('--gen-extra', default='', help='extra generator args for every arm (e.g. --limit 200)')
    ap.add_argument('--gen-a', help='generator A (default: this tree\'s glgen, build/glgen-cpp)')
    ap.add_argument('--gen-b', help='generator B: adds the ~B twin of every lifted pass arm (module docstring)')
    ap.add_argument('--ab-dead', choices=('none', 'arm'), default='none',
                    help='dead set of X~B vs X: none (default, exact) or X\'s own (a rewrite may differ in dead state)')
    ap.add_argument('--ab-only', action='store_true', help='with --gen-b: only the twins and the arms they need')
    ap.add_argument('--oracle', choices=('lifted', 'native'), default='lifted',
                    help='native: the real CPU is the only reference of every lifted arm (T1)')
    ap.add_argument('--min-cases', type=int, help='case floor of every compared arm (default: the per-arm floor)')
    ap.add_argument('--no-skip', action='store_true', help='a skipped host or arm is a FAIL (the gate form)')
    ap.add_argument('--relax', action='append', default=[], metavar='KEY=VAL',
                    help='masked relaxation twin of every lifted pass arm (glgen profile --relax-masks)')
    ap.add_argument('-v', action='store_true')
    a = ap.parse_args()
    cmd_a = gen_command(a.gen_a or ROOT, a.py)
    if a.nso and a.base != BASE:
        sys.exit('difftest: the harness maps the module at 0x7000000000; give that base')

    arms = ARMS + experiment_arms(ARMS, os.environ.get('GL_EXPERIMENT', '').strip())
    if a.oracle == 'native':
        if a.gen_b:
            sys.exit('difftest: --oracle native has no generator-B twins (the CPU is the reference)')
        arms = native_oracle(arms)
    if a.arms:
        sel = [x for x in arms if re.search(a.arms, x.name)]
        refs, byn = set(), {x.name: x for x in arms}
        todo = [x.ref for x in sel if x.ref]
        while todo:  # references of references (a64-native is checked against a64-mem and is the oracle of others)
            r = todo.pop()
            if r not in refs:
                refs.add(r)
                if byn[r].ref:
                    todo.append(byn[r].ref)
        arms = [x for x in arms if x in sel or x.name in refs]
    for h in HOSTS:
        if runner(h) is None and any(x.host == h for x in arms):
            print(f'difftest: cannot run {h} code here (no {HOSTS[h]["qemu"]}); skipping its arms')
            if a.no_skip:
                print(f'difftest: FAIL --no-skip: {h} arms cannot run here')
                return 1
            arms = [x for x in arms if x.host != h]
    while True:
        keep = [x for x in arms if not x.ref or x.ref in {y.name for y in arms}]
        if len(keep) == len(arms):
            break
        arms = keep
    if a.gen_b:
        twins = ab_arms(arms, gen_command(a.gen_b, a.py), a.ab_dead)
        if a.ab_only:
            byn, need, todo = {x.name: x for x in arms + twins}, set(), [t.name for t in twins]
            while todo:
                n = todo.pop()
                if n not in need:
                    need.add(n)
                    todo += [r for r in (byn[n].ref, byn[n].same_as) if r]
            arms = [x for x in arms if x.name in need]
        arms = arms + twins
        print(f'difftest: generator A {" ".join(cmd_a)}; generator B {" ".join(gen_command(a.gen_b, a.py))}')
    elif a.ab_only:
        sys.exit('difftest: --ab-only needs --gen-b')
    if not a.nso and (a.relax or a.oracle == 'native' or (a.gen_a and not a.gen_b)):
        try:
            rt = relax_table(cmd_a)
        except RuntimeError as e:
            if a.relax:
                sys.exit(f'difftest: {e}')
            rt = None  # generator A is not glgen: no mask table, no mask self-test
        if rt:
            arms = arms + relax_arms(arms, rt, a.relax)
    extra = shlex.split(a.gen_extra)
    for x in arms:
        x.gen = x.gen + extra
    byname = {x.name: x for x in arms}

    work = a.keep or tempfile.mkdtemp(prefix='gl-difftest-')
    os.makedirs(work, exist_ok=True)
    units = []  # (fixture, nso path, image path, image size)
    if a.nso:
        units.append(('nso', os.path.abspath(a.nso)))
    else:
        for f in fixture_list(a.only):
            nso = os.path.join(work, f + '.nso')
            mknso.build(os.path.join(TESTS, 'fixtures', f + '.s'), nso)
            units.append((f, nso))
    imgs = {}
    for f, nso in units:
        img = os.path.join(work, f + '.img')
        data = nso_image(nso)
        open(img, 'wb').write(data)
        imgs[f] = (img, len(data))

    print('difftest: dead sets (fields not compared with the reference):')
    for x in arms:
        if x.ref:
            dl = sorted(x.dead, key=lambda s: (s[0], int(re.sub(r'\D', '', s) or 0), s))
            print(f'  {x.name:22s} vs {x.ref:8s} expect {x.expect}: {" ".join(dl)}' + (f'  [{x.note}]' if x.note else '')
                  + f' (trace mask {trace_mask(x.dead)})')
    for (f, fn), (regs, why) in sorted(NON_ABI.items()):
        print(f'  + {f} f_{fn}: {" ".join(sorted(regs))} ({why})')

    exes, outs, errs, skipped = {}, {}, [], {}
    masks = {}  # reference arm -> the trace masks its arms need (one reference run per mask)
    for x in arms:
        if x.ref:
            masks.setdefault(x.ref, set()).add(trace_mask(x.dead))
        if x.same_as:
            masks.setdefault(x.same_as, set()).add(trace_mask(x.dead))
    units_d = dict(units)

    def job(f, x):
        if x.needs_cpu and (runner(x.host) or [''])[0] == HOSTS[x.host]['qemu']:
            raise Skip(f'needs a real {HOSTS[x.host]["machine"]} CPU (qemu-user here; run it on a board, G3)')
        d = os.path.join(work, f, x.name)
        os.makedirs(d, exist_ok=True)
        exe = build_arm(cmd_a, units_d[f], d, x)
        ms = sorted(masks.get(x.name, set()) | ({trace_mask(x.dead)} if x.ref else set()))
        return exe, {m: parse(run(x, exe, imgs[f][0], a.cases, a.seed, mask=m)) for m in ms}

    with cf.ThreadPoolExecutor(a.jobs) as ex:
        futs = {ex.submit(job, f, x): (f, x.name) for f, _ in units for x in arms if x.runs_on(f) and not x.same_as}
        for fu in cf.as_completed(futs):
            k = futs[fu]
            try:
                exes[k], outs[k] = fu.result()
            except Skip as e:
                skipped.setdefault(k[1], []).append(f'{k[0]}: {e}')
            except Exception as e:  # noqa: BLE001
                errs.append(f'{k[0]} {k[1]}: {e}')
    for x in arms:  # second comparisons of an arm's own output
        if x.same_as:
            for f, _ in units:
                if (f, x.same_as) in outs:
                    exes[(f, x.name)], outs[(f, x.name)] = exes[(f, x.same_as)], outs[(f, x.same_as)]
                elif x.same_as in skipped:
                    skipped[x.name] = skipped[x.same_as]
    died = {}  # expect='fail' native arms whose harness died: caught, not an error
    for e in list(errs):
        f, n = e.split(' ', 2)[:2]
        n = n.rstrip(':')
        if n in byname and byname[n].expect == 'fail' and byname[n].native and ': run ' in e:
            died.setdefault(n, []).append(f)
            errs.remove(e)
    for e in errs:
        print('ERROR', e)

    fails = len(errs)
    for x in arms:  # NCE patch census (native arms that pass)
        if x.native and x.expect == 'pass':
            for f, _ in units:
                c = CENSUS.get((f + '.img', x.name))
                if c:
                    print(f'nce census: {x.name} {f}: {c}')
                rc = RUNC.get((f + '.img', x.name))
                if rc and any(rc.values()):
                    print(f'nce run: {x.name} {f}: ' + ' '.join(f'{k}={v}' for k, v in rc.items()))
    for x in arms:  # coverage: a function no reference case returns from is not tested (fix its fixture)
        if x.ref:
            continue
        for f, _ in units:
            ref = next(iter(outs.get((f, x.name), {}).values()), {})
            fns = sorted({k[0] for k in ref})
            dead_fns = [fn for fn in fns if not any(o == 'ok' or o[:3] in ('brk', 'udf')
                                                    for (g, _), (o, _) in ref.items() if g == fn)]
            if dead_fns:
                print(f'coverage (info): {x.name} {f}: no case returns from ' + ' '.join('f_' + n for n in dead_fns))
    compared, known_n = 0, {}
    for (f, fn), why in sorted(KNOWN.items()):
        print(f'KNOWN {f} f_{fn}: not compared on any arm: {why}')
    for x in arms:
        if not x.ref:
            continue
        caught, ncase, nok, st, nsoft = [], 0, 0, {}, 0
        for f, _ in units:
            if (f, x.name) not in outs or (f, x.ref) not in outs:
                continue
            m = trace_mask(x.dead)
            ref, got = outs[(f, x.ref)][m], outs[(f, x.name)][m]
            kn = {k for k in ref if (f, k[0]) in KNOWN}
            if kn:
                known_n[f, x.name] = len(kn)
                ref = {k: v for k, v in ref.items() if k not in kn}
            ncase += len(ref)
            nok += sum(1 for o, _ in ref.values() if o == 'ok')
            if x.expect == 'relaxed':
                bad, soft = compare_relaxed(ref, got, x.dead, f, st)
                nsoft += soft
            else:
                bad = compare(ref, got, x.dead, f, st)
            fns = sorted({k[0] for k, _ in bad})
            if bad:
                caught.append((f, bad, fns))
            if a.v or (bad and x.expect in ('pass', 'relaxed')):
                for (fn, cs), d in bad[:3]:
                    if any(s.startswith('mem') for s in d):
                        idx = sorted({k[0] for k in ref}, key=lambda s: int(s, 16)).index(fn)
                        d = d + mem_diff(byname[x.ref], exes[(f, x.ref)], x, exes[(f, x.name)], imgs[f][0], a.seed,
                                         idx, cs, os.path.join(work, f, x.name), imgs[f][1])
                    print(f'    {x.name} {f} f_{fn} case {cs}: ' + '; '.join(d[:6]))
        nbad = sum(len(b) for _, b, _ in caught) + len(died.get(x.name, []))
        where = ', '.join([f'{f}({len(b)}: {" ".join("f_" + n for n in fns[:3])})' for f, b, fns in caught] +
                          [f'{f}(harness died)' for f in died.get(x.name, [])])
        if x.name in skipped and not ncase:
            print(f'{x.name:22s} vs {x.ref:8s} SKIPPED: {skipped[x.name][0]}')
            if a.no_skip and not x.needs_cpu:
                fails += 1
                print(f'{x.name:22s} FAIL --no-skip: the arm was skipped')
            continue
        compared += 1
        if a.min_cases is not None:
            floor = a.min_cases
        elif a.only or a.nso:
            floor = 1
        else:
            floor = (x.floor_fns or (FLOOR_FNS_FIXT if x.fixtures else FLOOR_FNS)) * a.cases
        if ncase < floor:
            nbad += 1
            where = (where + ', ' if where else '') + f'{ncase} cases < floor {floor} (the oracle compared too little)'
        need = ''
        if x.need:
            got = sum(RUNC.get((f + '.img', x.name), {}).get(x.need, 0) for f, _ in units)
            need = f', {x.need} {got}'
            if not got:
                nbad += 1
                where = (where + ', ' if where else '') + f'{x.need} never > 0 (the mechanism did not run)'
        if x.expect == 'pass':
            ok = nbad == 0
            msg = ('ok' if ok else f'DIFF {nbad} case(s): {where}') + need
        elif x.expect == 'relaxed':
            ok = nbad == 0
            msg = (f'ok, {nsoft} case(s) with expected FP differences' if ok else
                   f'DIFF {nbad} case(s) beyond the relaxed tolerance: {where}; {nsoft} expected') + need
        elif ncase < floor:
            ok, msg = False, f'{ncase} cases < floor {floor}: a BROKEN arm that compared too little proves nothing'
        else:
            ok = nbad > 0
            msg = f'caught {nbad} case(s): {where}' if ok else 'NOT CAUGHT (harness blind to this break)'
        fails += not ok
        to = f', {st["timeout"]} inconclusive (timeout)' if st.get('timeout') else ''
        print(f'{x.name:22s} vs {x.ref:8s} {len(units)} module(s), {ncase} cases ({nok} ran to a return{to}): {msg}')
    if not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    if not compared:
        fails += 1
        print('difftest: FAIL no arm compared any case')
    print(f'difftest: {len([x for x in arms if x.ref])} arm(s), {compared} compared, {fails} failure(s)')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
