#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/sdk/manifest.py <bundle dir> <version> <commit> <triple> <cc version> <cc> <cflags> <sysroot> <deps> <lifter ver>
#   <lifter_id> < `tools/version_sync.sh --table`: write <bundle>/SDK.json (mksdk.sh step 6). "files" is path -> sha256
#   of every file in the bundle but SDK.json itself; tools/sdk/nxglue-sdk verify checks it.
import hashlib, json, os, re, sys

S, ver, commit, triple, ccv, cc, cflags, sysroot, deps, lver, lid = sys.argv[1:12]

def dir_id(d):
    """A short id of a prefix dir (sysroot, deps): sha256 over the sorted (path, size) list, not the bytes (fast)."""
    if not d or not os.path.isdir(d):
        return None
    h = hashlib.sha256()
    for root, dirs, files in os.walk(d):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(root, f)
            try:
                h.update(('%s %d\n' % (os.path.relpath(p, d), os.lstat(p).st_size)).encode())
            except OSError:
                pass
    return h.hexdigest()[:16]

abi = []
for line in sys.stdin.read().splitlines()[1:]:
    m = re.match(r'(\S+)\s+(\S+)\s+(-|\S+ \d+)\s+(\S+)\s+(.*)$', line)
    if not m:
        continue
    part, pver, a, oldest, contracts = m.groups()
    row = {'part': part, 'version': pver, 'contracts': contracts.strip()}
    if a != '-':
        name, num = a.split()
        row['abi'] = name
        row['value'] = int(num)
    if oldest != '-':
        row['oldest'] = int(oldest)
    abi.append(row)

files = {}
for root, dirs, fs in os.walk(S):
    dirs.sort()
    for f in sorted(fs):
        p = os.path.join(root, f)
        rel = os.path.relpath(p, S)
        if rel in ('SDK.json', '.ok') or os.path.islink(p):
            continue
        files[rel] = hashlib.sha256(open(p, 'rb').read()).hexdigest()

port_compiled = sorted(f for f in files if f.startswith('src/'))   # the port skeleton units (src/port/, mk/nxglue-port.mk compiles them)
doc = {
    'format': 1,
    'version': ver,
    'commit': commit,
    'triple': triple,
    'built': os.environ.get('SDK_BUILT', 'unknown'),
    'local': '.local' in ver or '+local' in ver,
    'toolchain': {'cc': cc, 'cc_version': ccv, 'cflags': cflags, 'sysroot_id': dir_id(sysroot), 'deps': deps,
                  'deps_id': dir_id(deps)},
    'abi': abi,
    'lifter': {'version': lver, 'lifter_id': lid, 'tree': 'tools/guest-lifter', 'pin': 'tools/guest-lifter.pin',
               'rt_header': 'include/guestlifter/guestlifter_rt.h'},
    'port_compiled': port_compiled,
    'libs': sorted(f[4:] for f in files if f.startswith('lib/') and f.endswith('.a')),
    'files': files,
}
with open(os.path.join(S, 'SDK.json'), 'w') as fh:
    json.dump(doc, fh, indent=1, sort_keys=True)
    fh.write('\n')
