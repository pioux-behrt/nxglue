"""A32 encoding classes for the per-instruction tests (tests/oracle/test_lift32.py against unicorn, tests/oracle/idiff.py
lifter A vs lifter B): random words of each instruction class (synthetic, not taken from any game) and the filters for
the forms the architecture leaves UNPREDICTABLE. Needs capstone (BSD-3) for disasm(). SPDX-License-Identifier: MIT"""
import re
import struct

CODE = 0x20000000

# instruction classes: (mask of random bits, fixed bits) with cond = AL unless the class says otherwise
CLASSES = {
    'dp':      [(0x01FFFFFF, 0xE0000000), (0x01FFFFFF, 0x00000000)],    # data processing, all forms, any cond
    'mul':     [(0x00FFFF0F, 0xE0000090)],
    'xldst':   [(0x01FFFF0F, 0xE00000B0), (0x01FFFF0F, 0xE00000D0), (0x01FFFF0F, 0xE00000F0)],
    'ldst':    [(0x01FFFFFF, 0xE4000000), (0x01FFFFEF, 0xE6000000)],
    'ldm':     [(0x01FFFFFF, 0xE8000000)],
    'media':   [(0x01FFFFEF, 0xE6000010), (0x01FFFFEF, 0xE7000010)],
    'misc':    [(0x006F0F0F, 0xE1000000 | 0x00000010), (0x006FFF0F, 0xE1000050), (0x00FFFF6F, 0xE1000080),
                (0x0060FF0F, 0xE1000040)],
    'sync':    [(0x007F0F0F, 0xE1800F90), (0x007F000F, 0xE1800C90)],
    'vfp':     [(0x00FFF0EF, 0xEE000A00), (0x00FFF1EF, 0xEE000B00), (0x00BFF0EF, 0xEEB00A40),
                (0x00BFF0EF, 0xEEB00B40)],
    'vfpmem':  [(0x01FF00FF, 0xED000A00), (0x01FF00FF, 0xED000B00), (0x01FF00FF, 0xEC000A00),
                (0x01FF00FF, 0xEC000B00)],
    'vmov':    [(0x00FFFF6F, 0xEE000A10), (0x00FFFF6F, 0xEE000B10), (0x00FFFF3F, 0xEC400A10),
                (0x00FFFF3F, 0xEC400B10)],
    'neon':    [(0x01FFFFFF, 0xF2000000)],
    'neonmem': [(0x00EFFFFF, 0xF4000000)],
    'crypto':  [(0x0040F0EF, 0xF3B00300), (0x007FF0AF, 0xF2000C40), (0x007FF0AF, 0xF3000C40),
                (0x0040F02F, 0xF3B902C0), (0x0040F06F, 0xF3BA0380)],   # AES, SHA 3-reg, SHA1H / SU1, SHA256SU0
    'v8':      [(0x00FFFFEF, 0xFE000A00), (0x00FFFFEF, 0xFE000B00), (0x0060FF0F, 0xE1000040)],
}

# classes in which a pc operand is UNPREDICTABLE (multiplies, media, saturating, exclusives, NEON element
# loads / stores, VFP core-register moves, extra loads / stores with pc writeback): the oracle has no defined value
UNPRED_PC = {'mul', 'media', 'misc', 'sync', 'neonmem', 'vmov', 'xldst', 'v8'}
_MD = None


def unpredictable(cl, w):
    """Other UNPREDICTABLE forms the oracle has no defined value for: writeback to the transfer register, a
    register-shifted register with pc, a NEON register list running past d31."""
    rn, rt = (w >> 16) & 15, (w >> 12) & 15
    wb = not (w >> 24) & 1 or (w >> 21) & 1
    if cl == 'ldst' and wb and rn == rt:
        return True
    if cl == 'xldst' and wb and rn in (rt, rt + 1):
        return True
    if cl == 'dp' and (w >> 25) & 1 == 0 and (w >> 4) & 1 and not (w >> 7) & 1 and \
            15 in (rn, rt, w & 15, (w >> 8) & 15):
        return True
    if cl == 'dp' and (w >> 25) & 1 == 0 and ((w >> 4) & 0xF == 9 or (w >> 4) & 9 == 8 and (w >> 23) & 3 == 2) and \
            re.search(r'\bpc\b', disasm(w)):
        return True  # (multiplies in the data-processing space: a pc operand is UNPREDICTABLE)
    if cl == 'dp' and (w >> 25) & 1 == 0 and (w >> 4) & 0xF in (0xB, 0xD, 0xF) and wb and rn in (rt, rt + 1):
        return True  # (ldrd / strd / ldrh ... with writeback to a transfer register)
    if cl in ('dp', 'xldst') and (w >> 25) & 1 == 0 and (w >> 4) & 0xF in (0xD, 0xF) and not (w >> 20) & 1 and \
            rt in (14, 15):
        return True  # (ldrd / strd of lr, pc: Rt2 would be pc)
    if cl == 'ldst' and (w >> 25) & 1 and rn == 15:
        return True  # (pc base with a register offset: reads the harness's code page past the instruction)
    if cl == 'neonmem':
        m = re.search(r'\{([^}]*)\}', disasm(w))
        if m:
            ds = [int(x) for x in re.findall(r'd(\d+)', m.group(1))]
            if any(b < a for a, b in zip(ds, ds[1:])):
                return True
    return False


def disasm(w):
    global _MD
    if _MD is None:
        import capstone as cs
        _MD = cs.Cs(cs.CS_ARCH_ARM, cs.CS_MODE_ARM | cs.CS_MODE_V8)
    d = next(_MD.disasm(struct.pack('<I', w), CODE), None)
    return d.mnemonic + ' ' + d.op_str if d else ''
