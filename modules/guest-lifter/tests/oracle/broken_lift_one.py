#!/usr/bin/env python3
"""A deliberately broken lift-one lifter (self-test of tests/oracle/idiff.py). SPDX-License-Identifier: MIT

  broken_lift_one.py --arch A --simd S        (the lift-one protocol, glgen lift-one)

Runs this tree's glgen lift-one (build/glgen-cpp) and breaks its answers by GL_BROKEN (comma separated; default ge-gt,refuse):
  ge-gt   every GE condition emitted as GT (COND_GE( -> COND_GT(): a behaviour break idiff must catch
  refuse  every 50th liftable word answered ok false: a coverage gap (a failure only with idiff --strict)
Never a default of anything."""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.dirname(HERE))
from glgen_tree import tree_glgen  # noqa: E402


def main():
    breaks = {b for b in os.environ.get('GL_BROKEN', 'ge-gt,refuse').split(',') if b}
    r = subprocess.run([tree_glgen(ROOT, 'broken_lift_one'), 'lift-one'] + sys.argv[1:],
                       stdin=sys.stdin, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stderr)
        return r.returncode
    n = 0
    for line in r.stdout.splitlines():
        j = json.loads(line)
        if j.get('ok'):
            n += 1
            if 'ge-gt' in breaks:
                j['c'] = j['c'].replace('COND_GE(', 'COND_GT(')
            if 'refuse' in breaks and n % 50 == 0:
                j = {'pc': j['pc'], 'word': j['word'], 'ok': False, 'why': 'broken: refused'}
        print(json.dumps(j))
    return 0


if __name__ == '__main__':
    sys.exit(main())
