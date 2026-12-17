#!/usr/bin/env python3
"""mknso32.py <fixture.s> <out.nso>: assemble + link one AArch32 test fixture (tests/fixtures/a32/, A32 code at 0,
rodata from __ro_start to __ro_end) and wrap it as an uncompressed NSO, as tests/mknso.py does for AArch64. Build id =
sha256 of the fixture name. Needs clang (arm target), ld.lld, llvm-objcopy, llvm-nm. SPDX-License-Identifier: MIT"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile


def build(src, out):
    src = os.path.abspath(src)
    with tempfile.TemporaryDirectory() as t:
        o, elf, binf, lds = (os.path.join(t, n) for n in ("f.o", "f.elf", "f.bin", "f.lds"))
        open(lds, "w").write("SECTIONS { . = 0; .text : { *(.text) } }\n")
        subprocess.run(["clang", "--target=armv7a-none-eabi", "-c", "-x", "assembler", src, "-o", o], check=True)
        subprocess.run(["ld.lld", "-T", lds, "-e", "0", "-o", elf, o], check=True)
        subprocess.run(["llvm-objcopy", "-O", "binary", "--only-section=.text", elf, binf], check=True)
        syms = {}
        for line in subprocess.run(["llvm-nm", elf], check=True, capture_output=True, text=True).stdout.splitlines():
            p = line.split()
            if len(p) == 3:
                syms[p[2]] = int(p[0], 16)
        img = open(binf, "rb").read()
    te, rs, re_ = syms["__text_end"], syms["__ro_start"], syms["__ro_end"]
    text, ro = img[:te], img[rs:re_]
    data_off = (re_ + 0xFFF) & ~0xFFF
    hdr = bytearray(0x100)
    hdr[0:4] = b"NSO0"
    struct.pack_into("<I", hdr, 0xC, 0)  # flags: no segment compressed
    foff = 0x100
    for i, (mem, d) in enumerate(((0, text), (rs, ro), (data_off, b""))):
        struct.pack_into("<III", hdr, 0x10 + i * 0x10, foff, mem, len(d))
        struct.pack_into("<I", hdr, 0x60 + i * 4, len(d))
        foff += len(d)
    struct.pack_into("<I", hdr, 0x3C, 0)  # bss
    hdr[0x40:0x60] = hashlib.sha256(os.path.basename(src).encode()).digest()
    with open(out, "wb") as f:
        f.write(bytes(hdr) + text + ro)
    return syms  # (symbol -> offset from the module start; tests/difftest/difftest32.py picks its functions by name)


if __name__ == "__main__":
    build(sys.argv[1], sys.argv[2])
