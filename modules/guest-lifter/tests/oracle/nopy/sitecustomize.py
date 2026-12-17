"""No-Python-generator guard for the oracle self-test (tests/test_oracle.sh). SPDX-License-Identifier: MIT

On PYTHONPATH with GL_NOPY_GUARD=1, every Python process of the run checks itself: a process started on a script under
a guestlifter/ folder (gen.py, gen32.py and their modules) or on tools/lift_one.py, or one that imports a module from
a guestlifter/ folder, exits with rc 97 and says so on stderr. The oracle layers must pass with this guard on."""
import os
import sys

if os.environ.get('GL_NOPY_GUARD') == '1':
    import importlib.machinery

    def _bad(path):
        p = os.path.abspath(path or '').replace(os.sep, '/')
        return '/guestlifter/' in p or p.endswith('/tools/lift_one.py')

    def _die(what):
        sys.stderr.write(f'GL_NOPY_GUARD: Python generator / lifter code ran: {what}\n')
        sys.stderr.flush()
        os._exit(97)

    if sys.argv and sys.argv[0] and _bad(sys.argv[0]):
        _die(sys.argv[0])

    class _Guard:
        busy = False

        @classmethod
        def find_spec(cls, name, path=None, target=None):
            if cls.busy:
                return None
            cls.busy = True
            try:
                spec = importlib.machinery.PathFinder.find_spec(name, path)
            finally:
                cls.busy = False
            if spec is not None and spec.origin and _bad(spec.origin):
                _die(f'import {name} ({spec.origin})')
            return None  # (the normal finders load it)

    sys.meta_path.insert(0, _Guard)
