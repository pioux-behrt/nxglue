#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/sdk/verify_build.py (installed in a bundle as tools/sdk-guard): guard layer 2 of the nxglue SDK. A port build
# links the SDK bundle only: no header, source, flag path or link input may come from a monorepo checkout.
#   sdk-guard <build dir> --sdk <bundle> [--sdk <host bundle>] --tree <port tree> [--deps <prefix>]... [--also <build dir>]... [--version V]
#   --also: another build dir whose outputs this build links (the app link: the other units' build dirs, each guarded by its own run)
# Reads every make dep file (*.d: the headers really included, -MMD), every clang -MJ fragment (*.json: each -I,
# -isystem, -include, -iquote and the source), and the linker's dependency file (link.d / *.link.d from
# -Wl,--dependency-file: every input the link opened). Each path, after realpath, must lie under the port tree, an SDK
# dir, a deps prefix, the build dir or a system dir; anything else fails with the path, and "monorepo checkout" when a
# parent holds .git plus modules/gfx-host. No allowlist. Writes <build dir>/sdk-guard.ok (the SDK version) on success.
# Exit 0 ok, 1 a path outside, 2 usage / nothing to read (a build with no dep files proves nothing).
import argparse, glob, json, os, re, shlex, sys

IMPL_RE = re.compile(r'^\s*#\s*define\s+GUESTLIFTER_RT_IMPLEMENTATION\b', re.M)

MJ_FLAGS = ('-I', '-isystem', '-include', '-iquote', '-idirafter', '--sysroot')
SYSTEM = ('/usr/', '/lib/', '/lib64/', '/lib32/', '/libx32/', '/opt/', '/etc/', '/nix/store/')


def dep_paths(text):
    """Paths in a make dep file (target: dep dep \\ ...; -MP phony lines too)."""
    text = text.replace('\\\n', ' ')
    out = []
    for line in text.splitlines():
        if ':' not in line:
            continue
        # split at the first ': ' (a Windows drive letter never appears here)
        _, _, deps = line.partition(': ') if ': ' in line else line.partition(':')
        toks, esc = [], ''
        for t in deps.split(' '):
            if t.endswith('\\'):            # an escaped space inside a path
                esc += t[:-1] + ' '
                continue
            t = esc + t
            esc = ''
            if t:
                toks.append(t)
        out += toks
    return out


def mj_paths(text):
    """Paths in clang -MJ fragments (one JSON object per line, trailing commas)."""
    out = []
    for line in text.splitlines():
        line = line.strip().rstrip(',')
        if not line.startswith('{'):
            continue
        try:
            o = json.loads(line)
        except ValueError:
            continue
        wd = o.get('directory', '')
        args = o.get('arguments') or shlex.split(o.get('command', ''))
        if o.get('file'):
            out.append(os.path.join(wd, o['file']))
        i = 0
        while i < len(args):
            a = args[i]
            if a in MJ_FLAGS and i + 1 < len(args):
                out.append(os.path.join(wd, args[i + 1])); i += 2; continue
            for f in MJ_FLAGS + ('--sysroot=',):
                if a.startswith(f) and len(a) > len(f):
                    out.append(os.path.join(wd, a[len(f):])); break
            i += 1
    return out


def monorepo_of(p):
    d = p if os.path.isdir(p) else os.path.dirname(p)
    while d and d != '/':
        if os.path.exists(os.path.join(d, '.git')) and os.path.isdir(os.path.join(d, 'modules', 'gfx-host')):
            return d
        d = os.path.dirname(d)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('build')
    ap.add_argument('--sdk', action='append', default=[])
    ap.add_argument('--tree', required=True)
    ap.add_argument('--deps', action='append', default=[])
    ap.add_argument('--also', action='append', default=[])
    ap.add_argument('--version', default='unknown')
    a = ap.parse_args()
    B = os.path.realpath(a.build)
    if not os.path.isdir(B):
        print('sdk-guard: build dir %s missing' % a.build); return 2
    if not a.sdk:
        print('sdk-guard: no --sdk'); return 2
    for s in a.sdk:
        if not os.path.isfile(os.path.join(s, 'SDK.json')):
            print('sdk-guard: %s is not an SDK bundle (no SDK.json)' % s); return 2
    roots = [os.path.realpath(x) for x in [a.tree, B] + a.sdk + a.deps + a.also]
    roots = [r.rstrip('/') + '/' for r in roots]
    # a deps prefix may be a symlink farm (nxglue-deps/x86_64/include was a link to the aarch64 deps include: headers are arch-neutral):
    # a path named under a --deps dir as given counts as deps, unless it resolves into a monorepo checkout
    deps_given = [os.path.abspath(x).rstrip('/') + '/' for x in a.deps]
    # a port tree that is itself a monorepo checkout proves nothing; the one exception is a monorepo port folder
    # <checkout>/ports/<code> (owner 12-08 ports-in-monorepo): the tree root is that folder, so any other path of the
    # checkout (core/, modules/, shared/, another port) still lies outside it and fails below
    t = os.path.realpath(a.tree)
    m = monorepo_of(t)
    if m and os.path.dirname(t) != os.path.join(m, 'ports'):
        print('sdk-guard: FAIL the port tree %s is inside a monorepo checkout (only a port folder <checkout>/ports/<code> may be)' % a.tree); return 1
    files = {'dep': [], 'mj': [], 'link': []}
    for root, dirs, fs in os.walk(B):
        for f in fs:
            p = os.path.join(root, f)
            if f in ('link.d',) or f.endswith('.link.d'):
                files['link'].append(p)
            elif f.endswith('.d'):
                files['dep'].append(p)
            elif f.endswith('.json') and f != 'compile_commands.json':
                files['mj'].append(p)
    if not files['dep'] and not files['link']:
        print('sdk-guard: no dep files under %s (compile with $(NXGLUE_GUARD_CFLAGS), link with $(NXGLUE_GUARD_LDFLAGS))' % a.build)
        return 2
    bad = {}
    n = 0
    for kind, lst in files.items():
        for f in lst:
            try:
                text = open(f, errors='replace').read()
            except OSError:
                continue
            paths = mj_paths(text) if kind == 'mj' else dep_paths(text)
            for p in paths:
                if not os.path.isabs(p):
                    p = os.path.join(a.tree, p)    # make dep files name paths relative to the make cwd
                rp = os.path.realpath(p)
                n += 1
                if rp.startswith(SYSTEM) or any(rp.startswith(r) or rp + '/' == r for r in roots):
                    continue
                if any(os.path.normpath(p).startswith(d) for d in deps_given) and not monorepo_of(rp):
                    continue
                bad.setdefault(rp, os.path.relpath(f, B))
    if bad:
        for rp, src in sorted(bad.items())[:40]:
            m = monorepo_of(rp)
            print('sdk-guard: FAIL %s (from %s)%s' % (rp, src, ' : monorepo checkout %s' % m if m else ''))
        print('sdk-guard: FAIL %d path(s) outside the port tree, the SDK, the deps and the system dirs' % len(bad))
        return 1
    # the header-only lifter runtime (guest-lifter CONTRACTS r13): a build that includes guestlifter_rt.h has exactly
    # one port source defining GUESTLIFTER_RT_IMPLEMENTATION
    if any('guestlifter_rt.h' in open(f, errors='replace').read() for f in files['dep']):
        impl = []
        for root, dirs, fs in os.walk(os.path.realpath(a.tree)):
            dirs[:] = [d for d in dirs if d not in ('.git', 'third_party', 'build') and not d.startswith('generated')
                       and os.path.realpath(os.path.join(root, d)) != B]
            for f in fs:
                if f.endswith(('.c', '.cc', '.cpp')):
                    p = os.path.join(root, f)
                    if IMPL_RE.search(open(p, errors='replace').read()):
                        impl.append(os.path.relpath(p, a.tree))
        # the port skeleton (mk/nxglue-port.mk) compiles the bundle's src/port/guestlifter_rt.c for a port without its own
        # file: it counts as the port's one implementing file when a dep file of this build names it
        skel = [os.path.join(os.path.realpath(s), 'src', 'port', 'guestlifter_rt.c') for s in a.sdk]
        for f in files['dep']:
            for p in dep_paths(open(f, errors='replace').read()):
                if os.path.realpath(p if os.path.isabs(p) else os.path.join(a.tree, p)) in skel:
                    impl.append('sdk:src/port/guestlifter_rt.c')
                    break
            if impl and impl[-1].startswith('sdk:'):
                break
        if len(impl) != 1:
            print('sdk-guard: FAIL %d port files define GUESTLIFTER_RT_IMPLEMENTATION (need exactly 1): %s' % (len(impl), ' '.join(impl)))
            return 1
    ok = os.path.join(B, 'sdk-guard.ok')
    with open(ok, 'w') as fh:
        fh.write('%s\n' % a.version)
    print('sdk-guard: ok %s (%d dep, %d -MJ, %d link files; %d paths) -> %s' % (
        a.version, len(files['dep']), len(files['mj']), len(files['link']), n, ok))
    return 0


if __name__ == '__main__':
    sys.exit(main())
