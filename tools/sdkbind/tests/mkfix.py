#!/usr/bin/env python3
"""tests/mkfix.py <out.nso> <name>... : a fixture NSO for the sdkbind tests (our own bytes): one 'ret' function per
name, exported through DT_HASH (or --gnu: DT_GNU_HASH only), an sdk version string, text LZ4-compressed (a small
compressor of our own: literal runs and repeated-byte matches). SPDX-License-Identifier: MIT"""
import struct, sys

def lz4(data):
    out, i, lit = bytearray(), 0, bytearray()
    def seq(lit, off, ml):
        tok_l = min(len(lit), 15)
        tok_m = 0 if ml is None else min(ml - 4, 15)
        out.append(tok_l << 4 | tok_m)
        if len(lit) >= 15:
            n = len(lit) - 15
            while n >= 255: out.append(255); n -= 255
            out.append(n)
        out.extend(lit)
        if ml is None: return
        out.extend(struct.pack('<H', off))
        if ml - 4 >= 15:
            n = ml - 4 - 15
            while n >= 255: out.append(255); n -= 255
            out.append(n)
    while i < len(data):
        run = 1
        while i + run < len(data) and data[i + run] == data[i] and run < 4000: run += 1
        if run >= 8 and i + run < len(data) - 5:
            lit.append(data[i])
            seq(bytes(lit), 1, run - 1)
            lit = bytearray(); i += run
        else:
            lit.append(data[i]); i += 1
    seq(bytes(lit), 0, None)
    return bytes(out)

def main():
    a = sys.argv[1:]
    gnu = '--gnu' in a
    a = [x for x in a if x != '--gnu']
    bid = '5db1fa0000000000'   # (--bid <hex>: the module id, e.g. a build on an L2 family's verified list)
    if '--bid' in a: i = a.index('--bid'); bid = a[i + 1]; del a[i:i + 2]
    out, names = a[0], a[1:]
    text = bytearray(0x1000)
    struct.pack_into('<I', text, 4, 0x10)                       # MOD0 offset
    fn0 = 0x200
    for k in range(len(names)): struct.pack_into('<I', text, fn0 + 16 * k, 0xD65F03C0)   # ret
    ro = bytearray(0x1000); RO = 0x1000
    strtab = bytearray(b'\0'); offs = []
    for n in names: offs.append(len(strtab)); strtab += n.encode() + b'\0'
    sym = bytearray(24)                                         # (index 0: the null symbol)
    for k, n in enumerate(names): sym += struct.pack('<IBBHQQ', offs[k], 0x12, 0, 1, fn0 + 16 * k, 16)
    sym += struct.pack('<IBBHQQ', 0, 0x11, 0, 1, 0x800, 8)      # (a data object: not a function)
    nsym = len(names) + 2
    o_sym, o_str = 0x40, 0x40 + len(sym)
    o_hash = (o_str + len(strtab) + 7) & ~7
    if gnu:   # one bucket holding symbols 1..nsym-1, chain ends at the last
        h = struct.pack('<IIII', 1, 1, 1, 0) + struct.pack('<Q', ~0 & 0xFFFFFFFFFFFFFFFF) + struct.pack('<I', 1)
        h += b''.join(struct.pack('<I', 0 if i < nsym - 2 else 1) for i in range(nsym - 1))
    else:
        h = struct.pack('<II', 1, nsym) + struct.pack('<I', 0) + bytes(4 * nsym)
    o_dyn = (o_hash + len(h) + 15) & ~15
    o_ver = o_dyn + 16 * 4
    dyn = struct.pack('<QQ', 6, RO + o_sym) + struct.pack('<QQ', 5, RO + o_str) + struct.pack('<QQ', 0x6ffffef5 if gnu else 4, RO + o_hash) + bytes(16)
    for off, b in ((o_sym, sym), (o_str, strtab), (o_hash, h), (o_dyn, dyn), (o_ver, b'NintendoSdk_nnSdk-99_1_0-Test\0')): ro[off:off + len(b)] = b
    struct.pack_into('<4siiiiii', text, 0x10, b'MOD0', RO + o_dyn - 0x10, 0x2000 - 0x10, 0x2000 - 0x10, 0, 0, 0)
    ctext = lz4(bytes(text))
    hdr = bytearray(0x100); hdr[0:4] = b'NSO0'; struct.pack_into('<I', hdr, 0xC, 1)   # text compressed
    segs = [(0, bytes(text), ctext), (RO, bytes(ro), bytes(ro)), (0x2000, b'', b'')]
    foff = 0x100
    for i, (mem, d, c) in enumerate(segs):
        struct.pack_into('<III', hdr, 0x10 + i * 0x10, foff, mem, len(d)); struct.pack_into('<I', hdr, 0x60 + i * 4, len(c)); foff += len(c)
    bb = bytes.fromhex(bid)[:32]; hdr[0x40:0x40 + len(bb)] = bb
    open(out, 'wb').write(bytes(hdr) + b''.join(c for _, _, c in segs))

main()
