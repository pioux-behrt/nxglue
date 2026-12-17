#!/usr/bin/env python3
# tools/profiles_check.py: make profiles-check (CONTRACTS §4). For every intersected profile in <ci-dir>, runs
# tools/profile_probe on lavapipe under the Khronos Profiles layer and checks what the device then reports:
#   - extension count <= the host's (lavapipe without the layer);
#   - BC / ETC2 / ASTC (the textureCompression* feature and SAMPLED_IMAGE on BC1 / ETC2 RGBA8 / ASTC 4x4,
#     optimal tiling) == device AND host, from the two source profiles;
#   - maxImageDimension2D and maxPushConstantsSize <= both source profiles.
# Prints one table row per profile; exits 1 on any failed check.
#   profiles_check.py <probe> <profiles-dir> <host-profile> <ci-dir> <layer-dir> <icd-json>
import glob
import json
import os
import subprocess
import sys

probe, pdir, host_path, cidir, layer_dir, icd = sys.argv[1:7]

FMT = {'bc': 'VK_FORMAT_BC1_RGBA_UNORM_BLOCK', 'etc2': 'VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK',
       'astc': 'VK_FORMAT_ASTC_4x4_UNORM_BLOCK'}
FEAT = {'bc': 'textureCompressionBC', 'etc2': 'textureCompressionETC2', 'astc': 'textureCompressionASTC_LDR'}
LIMITS = ['maxImageDimension2D', 'maxPushConstantsSize']


def caps(path):
    return json.load(open(path))['capabilities']['device']


def has_fmt(c, f):
    s = c.get('formats', {}).get(f, {}).get('VkFormatProperties', {})
    return 'VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT' in s.get('optimalTilingFeatures', [])


def feat(c, k):
    return bool(c.get('features', {}).get('VkPhysicalDeviceFeatures', {}).get(k, False))


def limit(c, k):
    return c['properties']['VkPhysicalDeviceProperties']['limits'][k]


def run(profile):
    env = dict(os.environ, VK_ICD_FILENAMES=icd, VK_DRIVER_FILES=icd)
    for k in ('VK_INSTANCE_LAYERS', 'VK_KHRONOS_PROFILES_PROFILE_FILE'):
        env.pop(k, None)
    if profile:
        env.update(VK_ADD_LAYER_PATH=layer_dir, VK_INSTANCE_LAYERS='VK_LAYER_KHRONOS_profiles',
                   VK_KHRONOS_PROFILES_PROFILE_FILE=profile,
                   VK_KHRONOS_PROFILES_SIMULATE_CAPABILITIES='SIMULATE_API_VERSION_BIT,SIMULATE_FEATURES_BIT,'
                   'SIMULATE_PROPERTIES_BIT,SIMULATE_EXTENSIONS_BIT,SIMULATE_FORMATS_BIT')
    out = subprocess.run([probe], env=env, capture_output=True, text=True)
    if out.returncode:
        sys.exit('profiles-check: probe failed for %s: %s' % (profile, out.stderr.strip()))
    return dict(l.split('=', 1) for l in out.stdout.splitlines() if '=' in l)


hc = caps(host_path)
base = run(None)
host_ext = int(base['extensions'])
rows, bad = [], 0
print('host: %s, %d extensions (lavapipe without the layer)' % (base['device'], host_ext))
print('| profile | ext (dev / ci / host) | BC | ETC2 | ASTC | maxImageDimension2D | maxPushConstantsSize | ok |')
print('|---|---|---|---|---|---|---|---|')
for dp in sorted(glob.glob(os.path.join(pdir, '*.json'))):
    name = os.path.splitext(os.path.basename(dp))[0]
    if name == 'lavapipe-host':
        continue
    ci = os.path.join(cidir, name + '.json')
    dc = caps(dp)
    got = run(ci)
    fails = []
    ext = int(got['extensions'])
    if ext > host_ext:
        fails.append('ext')
    cells = []
    for k in ('bc', 'etc2', 'astc'):
        want_f = feat(dc, FEAT[k]) and feat(hc, FEAT[k])
        want_s = has_fmt(dc, FMT[k]) and has_fmt(hc, FMT[k])
        gf, gs = got['feature_' + k] == '1', got['format_' + k] == '1'
        ok = gf == want_f and gs == want_s
        if not ok:
            fails.append(k)
        cells.append('%s%s' % ('yes' if gs else 'no', '' if ok else ' (want %s)' % ('yes' if want_s else 'no')))
    for k in LIMITS:
        g = int(got[k])
        if g > limit(dc, k) or g > limit(hc, k):
            fails.append(k)
        cells.append('%d (dev %d, host %d)' % (g, limit(dc, k), limit(hc, k)))
    print('| %s | %d / %d / %d | %s | %s |' % (name, len(dc.get('extensions', {})), ext, host_ext,
                                             ' | '.join(cells), 'ok' if not fails else 'FAIL ' + ','.join(fails)))
    bad += bool(fails)
print('profiles-check: %d profiles, %d failed' % (len(rows) or len(glob.glob(os.path.join(cidir, '*.json'))), bad))
sys.exit(1 if bad else 0)
