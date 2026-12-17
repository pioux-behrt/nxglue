"""glgen_tree: a guest-lifter tree as a generator / lifter command (behaviour oracle, difftest). SPDX-License-Identifier: MIT

A tree given as generator A or B (tools/oracle, tests/difftest/difftest.py, difftest32.py) or as a lifter
(tests/oracle/idiff.py) is its own glgen, build/glgen-cpp: `make build/glgen-cpp` runs in that tree first (a no-op
when it is current), so a stale binary is never compared. A tree whose glgen does not build is a setup error. There is
no Python generator or lifter fallback: the oracle and the difftests run no guestlifter/*.py code."""
import os
import subprocess
import sys

_built = {}


def tree_glgen(tree, who='oracle'):
    """The tree's build/glgen-cpp, brought up to date with make (once per process)."""
    t = os.path.abspath(tree)
    if t in _built:
        return _built[t]
    g = os.path.join(t, 'build', 'glgen-cpp')
    jobs = os.environ.get('GLGEN_TREE_JOBS', '4')
    r = subprocess.run(['make', '-s', '-C', t, f'-j{jobs}', 'build/glgen-cpp'], stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode or not os.access(g, os.X_OK):
        sys.stderr.write(r.stdout[-3000:])
        sys.exit(f'{who}: tree {t}: build/glgen-cpp did not build (rc {r.returncode}); no Python fallback')
    _built[t] = g
    return g


def is_tree(spec):
    """A guest-lifter tree: a folder with the glgen build rule (its Makefile names build/glgen-cpp)."""
    mk = os.path.join(spec, 'Makefile')
    try:
        return os.path.isdir(spec) and 'build/glgen-cpp' in open(mk).read()
    except OSError:
        return False


def has_lift_one(tree):
    """Whether the tree's glgen serves the lift-one protocol (`glgen lift-one`; older trees: no, and their insn layer is
    SKIPPED, never run on a Python lifter)."""
    g = tree_glgen(tree)
    r = subprocess.run([g, 'lift-one', '--arch', 'a64'], input='', capture_output=True, text=True)
    return r.returncode == 0
