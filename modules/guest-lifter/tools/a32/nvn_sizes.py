#!/usr/bin/env python3
# Upper bounds on the AArch32 game's NVN object sizes, from a run with <P>_NVN_STACK_LOG=1 (core/port nxglue_port_a32_nvn.h): each logged call had
# its object (r0) on the caller's stack. The caller's prologue (push {..., fp, lr}; add fp, sp, #N; [vpush {dX-dY}])
# says where its saved registers start, so the object has at most (fp - r0) - N - 8 * (vpushed d registers) bytes.
# The smallest bound per object type, next to gfx-host's footprint (tests/data/nvn_signatures.tsv, the obj column),
# shows which types an ILP32 guest gives less room than the library uses.
#   python3 tools/guest-lifter/tools/a32/nvn_sizes.py <run log> <exefs dir> <nvn_signatures.tsv> [extra=Type:bytes ...]
import collections
import os
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'third_party', 'guest-lifter', 'guestlifter', 'a32'))  # (nso32.py)
from nso32 import Nso32  # noqa: E402

import capstone as cs  # noqa: E402

TYPES = ("DeviceBuilder Device QueueBuilder Queue CommandBuffer BlendState ChannelMaskState ColorState "
         "DepthStencilState MultisampleState PolygonState VertexAttribState VertexStreamState Program "
         "MemoryPoolBuilder MemoryPool TexturePool SamplerPool BufferBuilder Buffer TextureBuilder TextureView "
         "Texture SamplerBuilder Sampler Sync WindowBuilder Window EventBuilder Event").split()
MODULES = (("main", 0x400000), ("sdk", 0x4000000), ("subsdk0", 0x5000000), ("subsdk1", 0x6000000))


def type_of(name):
    b = name[3:]
    return max((t for t in TYPES if b.startswith(t)), key=len, default=None)


def main():
    log, exefs, sigs = sys.argv[1:4]
    extra = dict((k, int(v, 0)) for k, v in (a.split(':') for a in sys.argv[4:]))
    mods = []
    for name, base in MODULES:
        p = os.path.join(exefs, name)
        if os.path.exists(p):
            mods.append((base, Nso32(p)))
    md = cs.Cs(cs.CS_ARCH_ARM, cs.CS_MODE_ARM)

    def word(a):
        for base, n in mods:
            try:
                return n.u32(a - base)
            except Exception:
                continue
        return None

    def prologue(lr):
        """(N, vpushed d regs) of the function holding lr: scan back for push {.., fp, lr}; add fp, sp, #N."""
        a = lr - 4
        for _ in range(4096):
            a -= 4
            w = word(a)
            if w is None:
                return None
            if (w & 0xFFFF4000) == 0xE92D4000 and w & (1 << 11):  # push {..., fp, lr}
                n_fp = vp = None
                for k in range(1, 6):
                    w2 = word(a + 4 * k)
                    d = next(md.disasm(struct.pack('<I', w2), a + 4 * k), None) if w2 is not None else None
                    if not d:
                        break
                    m = re.fullmatch(r'add fp, sp(?:, #(0x[0-9a-f]+|\d+))?', d.op_str and f'{d.mnemonic} {d.op_str}')
                    if m:
                        n_fp = int(m.group(1), 0) if m.group(1) else 0
                    if d.mnemonic == 'vpush':
                        regs = re.findall(r'd(\d+)', d.op_str)
                        vp = int(regs[-1]) - int(regs[0]) + 1 if len(regs) == 2 and '-' in d.op_str else len(regs)
                return (n_fp, vp or 0) if n_fp is not None else None
        return None

    bound = collections.defaultdict(lambda: (1 << 30, None))
    seen = 0
    for line in open(log, errors='replace'):
        m = re.search(r'\[nvnstack\] (\w+) sp\+(0x[0-9a-f]+|0) fp-(0x[0-9a-f]+|0) lr ([0-9a-f]+)', line)
        if not m:
            continue
        seen += 1
        name, fpo, lr = m.group(1), int(m.group(3), 0), int(m.group(4), 16)
        t = type_of(name)
        pr = prologue(lr)
        if not t or not pr or fpo >= 0x80000000:
            continue
        b = fpo - pr[0] - 8 * pr[1]
        if 0 < b < bound[t][0]:
            bound[t] = (b, f'{name} lr {lr:x}')
    # objects elsewhere ([nvnobj]: Initialize / SetDefaults addresses): the smallest gap between two of a type
    addrs = collections.defaultdict(set)
    for line in open(log, errors='replace'):
        m = re.search(r'\[nvnobj\] (\w+) ([0-9a-f]+) lr', line)
        if m and type_of(m.group(1)):
            addrs[type_of(m.group(1))].add(int(m.group(2), 16))
    gap = {}
    for t, s in addrs.items():
        a = sorted(s)
        g = [(y - x, x) for x, y in zip(a, a[1:]) if 0 < y - x < 0x1000]
        if g:
            gap[t] = min(g)
    foot = collections.defaultdict(int)
    hdr = None
    for line in open(sigs):
        if line.startswith('#'):
            continue
        f = line.rstrip('\n').split('\t')
        if hdr is None:
            hdr = f
            continue
        r = dict(zip(hdr, f))
        t = type_of(r['name'])
        if t:
            foot[t] = max(foot[t], int(r['obj'] or 0))
    for t, v in extra.items():
        foot[t] = max(foot[t], v)
    print(f'{seen} logged calls')
    print(f'{"type":20s} {"stack<=":>7s} {"gap<=":>6s} {"uses":>5s}  where')
    for t in TYPES:
        b, where = bound[t]
        g = gap.get(t)
        if where is None and not foot[t] and not g:
            continue
        lim = min([x for x in (b if where else None, g[0] if g else None) if x is not None], default=None)
        flag = '  ** OVER' if lim is not None and foot[t] > lim else ''
        print(f'{t:20s} {b if where else "-":>7} {g[0] if g else "-":>6} {foot[t]:5d}  {where or ""}'
              f'{"  gap at %x" % g[1] if g else ""}{flag}')


if __name__ == '__main__':
    main()
