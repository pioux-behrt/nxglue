#!/usr/bin/env python3
"""Golden generated-C tests for the a32 frontend (glgen a32, modules/guest-lifter/glgen/a32; CONTRACTS.md r4 draft). SPDX-License-Identifier: MIT

For every tests/fixtures/a32/a*.s and every config below: build the AArch32 NSO (mknso32.py), run `glgen a32`, compare
the whole output folder with tests/golden/a32/<fixture>/<config>/ byte for byte, then compile each generated file
(-fsyntax-only) against include/guestlifter/a32 for an x86_64 and an aarch64 host (the A32 output is the same for
both). Fixtures are our own assembly; no game bytes.

  test_golden32.py [--bless] [--py PYTHON]
Exit 1 on any mismatch or compile error."""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import mknso32  # noqa: E402
from test_golden import tree_diff  # noqa: E402

BASE = "0x00400000"
FX = os.path.join(HERE, "fixtures", "a32")
CONFIGS = {
    "mem": ["--hle", os.path.join(FX, "hle32.txt"), "--cold-lines", "3000"],   # (the A32 port's profile values)
    "mem-nosyms-cold10": ["--no-guest-syms", "--cold-lines", "10"],
}
TARGETS = (["--target=x86_64-linux-gnu"], ["--target=aarch64-linux-gnu"])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bless", action="store_true")
    ap.add_argument("--py", default=os.environ.get("GUESTLIFTER_PY", sys.executable))  # (accepted, unused: no Python generator)
    ap.add_argument("--glgen", default=os.environ.get("GLGEN") or os.path.join(ROOT, "build", "glgen-cpp"))
    ap.add_argument("--informational", action="store_true",
                    help="a golden diff is reported but does not fail (oracle decides); gen and compile failures still fail")
    a = ap.parse_args()
    fx = sorted(f[:-2] for f in os.listdir(FX) if f.startswith("a") and f.endswith(".s"))
    fails = n = diffs = 0
    with tempfile.TemporaryDirectory() as t:
        for f in fx:
            nso = os.path.join(t, f + ".nso")
            mknso32.build(os.path.join(FX, f + ".s"), nso)
            for cfg, args in CONFIGS.items():
                out = os.path.join(t, f, cfg)
                r = subprocess.run([a.glgen, "a32", "main", nso, BASE, out] + args,
                                   capture_output=True, text=True, stdin=subprocess.DEVNULL)
                if r.returncode:
                    sys.stderr.write(r.stderr)
                    raise SystemExit(f"glgen a32 failed for {f} {cfg}")
                gold = os.path.join(HERE, "golden", "a32", f, cfg)
                n += 1
                if a.bless:
                    shutil.rmtree(gold, ignore_errors=True)
                    shutil.copytree(out, gold)
                    status = "blessed"
                else:
                    bad = tree_diff(gold, out)
                    status = "ok" if not bad else "MISMATCH " + " ".join(bad)
                    diffs += bool(bad)
                    fails += bool(bad) and not a.informational
                srcs = sorted(os.path.join(out, x) for x in os.listdir(out) if x.endswith(".c"))
                for tg in TARGETS:
                    c = subprocess.run(["clang", "-fsyntax-only", "-w", "-I", os.path.join(ROOT, "include", "guestlifter", "a32")]
                                       + tg + srcs, capture_output=True, text=True)
                    if c.returncode:
                        status += f" COMPILE {tg[0]}: " + c.stderr[:400]
                        fails += 1
                print(f"golden32 {f} {cfg}: {status}")
    print(f"golden32: {n} run(s), {fails} failure(s)" + (f", {diffs} golden diff(s) INFORMATIONAL" if a.informational and diffs else ""))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
