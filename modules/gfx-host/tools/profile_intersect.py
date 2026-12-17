#!/usr/bin/env python3
# tools/profile_intersect.py: intersect a device profile with the CI host's own profile (CONTRACTS §4).
#
#   profile_intersect.py <device-profile> <host-profile> -o <out> [--vkxml <vk.xml>]
#
# The Khronos Profiles layer reports what the profile says, even where the real driver (lavapipe) lacks it, and
# has no hide-only mode. So CI never loads a device profile directly: it loads the intersection made here, which
# keeps only what both the device and the host support:
#   - extensions: present in both (spec version: the lower);
#   - features: device AND host, field by field;
#   - formats: per format and per tiling (linear, optimal, buffer), the flags in both;
#   - properties: each member at the more restrictive value, by its vk.xml limittype (max, min, bits, range,
#     bitmask, true; exact, noauto and unknown types take the host value); members the host lacks are dropped;
#   - feature and property structs only where the struct is core at the output's API version or one of its
#     extensions survived;
#   - queue families: the host's;
#   - api-version: the lower.
# Inputs are profiles schema 0.8: tools/vkjson2profile.py output, gpuinfo.org exports and `vulkaninfo -j`.
# vk.xml: --vkxml, else $VK_XML, else the Vulkan-Profiles / Vulkan-Headers checkouts searched below.
import argparse
import json
import math
import os
import sys
import xml.etree.ElementTree as ET

VKXML_GUESSES = [
    '$VK_PROFILES_SRC/Vulkan-Profiles/external/Vulkan-Headers/registry/vk.xml',
    '$VK_PROFILES_SRC/Vulkan-Profiles/external/Vulkan-Headers/build/install/share/vulkan/registry/vk.xml',
    '/usr/share/vulkan/registry/vk.xml',
]


def find_vkxml(arg):
    for p in [arg, os.environ.get('VK_XML')] + VKXML_GUESSES:
        if p and os.path.exists(os.path.expanduser(os.path.expandvars(p))):
            return os.path.expanduser(os.path.expandvars(p))
    sys.exit('profile_intersect: vk.xml not found (give --vkxml or set VK_XML)')


def ver_tuple(v):
    if isinstance(v, int):    # VK_MAKE_API_VERSION packing
        return ((v >> 22) & 0x7f, (v >> 12) & 0x3ff, v & 0xfff)
    return tuple(int(x) for x in str(v).split('.')[:3])


def ver_int(t):
    return (t[0] << 22) | (t[1] << 12) | t[2]


class Registry:
    def __init__(self, path):
        root = ET.parse(path).getroot()
        self.alias = {}        # alias name -> canonical
        self.limit = {}        # (canonical struct, member) -> limittype
        self.mtype = {}        # (canonical struct, member) -> member type name
        self.core = {}         # canonical type -> (major, minor) of the core version requiring it
        self.ext_types = {}    # canonical type -> set of extension names requiring it
        for t in root.iter('type'):
            name = t.get('name')
            if t.get('alias') and name:
                self.alias[name] = t.get('alias')
                continue
            if t.get('category') not in ('struct', 'union'):
                continue
            for m in t.findall('member'):
                if m.get('api') and 'vulkan' not in m.get('api').split(','):
                    continue
                mn, mt = m.find('name'), m.find('type')
                if mn is None:
                    continue
                self.limit[(name, mn.text)] = m.get('limittype')
                self.mtype[(name, mn.text)] = mt.text if mt is not None else None
        for f in root.findall('feature'):
            if 'vulkan' not in (f.get('api') or 'vulkan').split(','):
                continue
            num = tuple(int(x) for x in f.get('number').split('.'))
            for r in f.findall('require'):
                for t in r.findall('type'):
                    c = self.canon(t.get('name'))
                    if c not in self.core or num < self.core[c]:
                        self.core[c] = num
        for e in root.find('extensions').findall('extension'):
            for r in e.findall('require'):
                for t in r.findall('type'):
                    self.ext_types.setdefault(self.canon(t.get('name')), set()).add(e.get('name'))

    def canon(self, name):
        seen = set()
        while name in self.alias and name not in seen:
            seen.add(name)
            name = self.alias[name]
        return name

    def struct_kept(self, name, api, exts):
        c = self.canon(name)
        if c in self.core and self.core[c] <= api[:2]:
            return True
        owners = set(self.ext_types.get(c, set())) | set(self.ext_types.get(name, set()))
        return bool(owners & exts)


def device_caps(p):
    caps = p.get('capabilities', {})
    if 'device' in caps:
        return caps['device']
    if len(caps) == 1:
        return next(iter(caps.values()))
    sys.exit('profile_intersect: expected one capabilities block')


def profile_api(p):
    v = [ver_tuple(x['api-version']) for x in p.get('profiles', {}).values() if 'api-version' in x]
    return min(v) if v else (1, 0, 0)


def host_lookup(host_structs, reg, struct, member):
    """The host's value for struct.member: the same struct (aliases resolved), else any host struct with that
    member (Vulkan11..14 core structs hold the promoted fields). None: the host doesn't report it."""
    c = reg.canon(struct)
    for hn, hv in host_structs.items():
        if reg.canon(hn) == c and member in hv:
            return hv[member]
    for hn, hv in sorted(host_structs.items(), key=lambda kv: not kv[0].startswith('VkPhysicalDeviceVulkan')):
        if member in hv:
            return hv[member]
    return None


def num_restrict(kind, d, h):
    if isinstance(d, list) and isinstance(h, list) and len(d) == len(h) and kind != 'range':
        return [num_restrict(kind, a, b) for a, b in zip(d, h)]
    if not isinstance(d, (int, float)) or not isinstance(h, (int, float)) or isinstance(d, bool):
        return h
    if kind in ('max', 'bits'):
        return min(d, h)
    if kind == 'min':
        return max(d, h)
    if kind == 'mul':          # min,mul: an alignment both must divide
        if isinstance(d, int) and isinstance(h, int) and d > 0 and h > 0:
            return d * h // math.gcd(d, h)
        return max(d, h)
    return h


def restrict(reg, struct, member, d, h):
    kinds = (reg.limit.get((reg.canon(struct), member)) or '').split(',')
    k = kinds[0]
    if k == 'struct' and isinstance(d, dict) and isinstance(h, dict):
        sub = reg.canon(reg.mtype.get((reg.canon(struct), member)) or '')
        return {m: restrict(reg, sub, m, d[m], h[m]) for m in d if m in h}
    if k == 'true':
        return bool(d) and bool(h)
    if k == 'bitmask':
        if isinstance(d, list) and isinstance(h, list):
            return [x for x in d if x in h]
        return h
    if k == 'range' and isinstance(d, list) and isinstance(h, list) and len(d) == 2 == len(h):
        return [max(d[0], h[0]), min(d[1], h[1])]
    if k == 'min' and 'mul' in kinds:
        return num_restrict('mul', d, h)
    if k in ('max', 'min', 'bits'):
        return num_restrict(k, d, h)
    return h                    # exact, noauto, unknown: the host's value


def intersect(dev, host, reg, name):
    dc, hc = device_caps(dev), device_caps(host)
    api = min(profile_api(dev), profile_api(host))
    out = {}

    hx = hc.get('extensions', {})
    exts = {e: min(v, hx[e]) for e, v in dc.get('extensions', {}).items() if e in hx}
    out['extensions'] = dict(sorted(exts.items()))
    eset = set(exts)

    feats = {}
    hf = hc.get('features', {})
    for s, fields in dc.get('features', {}).items():
        if not reg.struct_kept(s, api, eset):
            continue
        feats[s] = {f: bool(v) and bool(host_lookup(hf, reg, s, f)) for f, v in fields.items()}
    out['features'] = feats

    props = {}
    hp = hc.get('properties', {})
    for s, fields in dc.get('properties', {}).items():
        if not reg.struct_kept(s, api, eset):
            continue
        r = {}
        for m, v in fields.items():
            h = host_lookup(hp, reg, s, m)
            if h is None:
                continue
            r[m] = restrict(reg, s, m, v, h)
        if s == 'VkPhysicalDeviceProperties' and 'apiVersion' in fields:
            r['apiVersion'] = ver_int(api)
        props[s] = r
    out['properties'] = props

    fmts = {}
    hfm = hc.get('formats', {})
    for f, structs in dc.get('formats', {}).items():
        if f not in hfm:
            continue
        r = {}
        for s, tilings in structs.items():
            hs = hfm[f].get(s)
            if not isinstance(hs, dict) or not isinstance(tilings, dict):
                continue
            r[s] = {t: [x for x in v if x in hs.get(t, [])] if isinstance(v, list) else hs.get(t, v)
                    for t, v in tilings.items() if t in hs}
        if any(any(v for v in t.values() if isinstance(v, list)) for t in r.values()):
            fmts[f] = r
    out['formats'] = fmts

    if 'queueFamiliesProperties' in hc:
        out['queueFamiliesProperties'] = hc['queueFamiliesProperties']

    dname = next(iter(dev.get('profiles', {'?': {}})))
    hname = next(iter(host.get('profiles', {'?': {}})))
    label = '%s on the CI host' % name
    return {
        '$schema': 'https://schema.khronos.org/vulkan/profiles-0.8-latest.json#',
        'capabilities': {'device': out},
        'profiles': {
            'VP_GFXHOST_CI_' + ''.join(ch if ch.isalnum() else '_' for ch in name): {
                'version': 1,
                'api-version': '%d.%d.%d' % api,
                'label': label,
                'description': 'tools/profile_intersect.py: %s AND %s (CONTRACTS §4)' % (dname, hname),
                'contributors': {},
                'history': [{'revision': 1, 'date': '2026-11-06', 'author': 'tools/profile_intersect.py',
                             'comment': 'generated; do not edit'}],
                'capabilities': ['device'],
            }
        },
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('device')
    ap.add_argument('host')
    ap.add_argument('-o', '--out', required=True)
    ap.add_argument('--vkxml')
    ap.add_argument('--name')
    a = ap.parse_args()
    reg = Registry(find_vkxml(a.vkxml))
    dev, host = json.load(open(a.device)), json.load(open(a.host))
    name = a.name or os.path.splitext(os.path.basename(a.device))[0]
    res = intersect(dev, host, reg, name)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, 'w') as f:
        json.dump(res, f, indent=2, sort_keys=False)
        f.write('\n')
    d = res['capabilities']['device']
    print('%s: %d extensions, %d feature structs, %d property structs, %d formats, api %s' % (
        a.out, len(d['extensions']), len(d['features']), len(d['properties']), len(d['formats']),
        next(iter(res['profiles'].values()))['api-version']))


if __name__ == '__main__':
    main()
