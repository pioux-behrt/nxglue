#!/bin/sh
# tools/nvn_leaf_procs.sh <libgfxhost.a> > procs-leaf.txt (aarch64 builds; `make` writes $(B)/gen/procs-leaf.txt next to
# procs.txt): the NVN entry points (gfxhost__p_<name>) whose machine code may run on a guest stack, as an NCE port's
# direct entry: no call or tail call (bl, blr, br, b to another symbol, or a call/jump relocation), no svc, never names
# x18/w18, a frame of at most 256 bytes. One name per line, as in procs.txt. A fact of this library build, so it is
# made from the built archive (llvm-objdump -dr), never kept by hand. Consumer: tools/gen_nce_adapters.sh.
# SPDX-License-Identifier: MIT
set -e
lib=${1:?usage: tools/nvn_leaf_procs.sh <libgfxhost.a>}
OBJDUMP=${OBJDUMP:-llvm-objdump}
AWK=${AWK:-awk}   # (any POSIX awk; tests/nce/t_nce_tools.sh runs each one it finds)
# the check reads AArch64 code: refuse any other archive rather than print a wrong list
if ! $OBJDUMP -f "$lib" | grep -q 'elf64-littleaarch64'; then
    echo "nvn_leaf_procs.sh: $lib is not an aarch64 archive" >&2; exit 1
fi
# llvm-objdump prints immediates in hex (#0x200): num() reads hex itself, since only some awks (mawk) take "0x200" + 0 as 512
# (gawk and busybox give 0); a shifted immediate (#0x1, lsl #12) is never a small frame
$OBJDUMP -dr --no-show-raw-insn "$lib" | $AWK '
function flush() { if (cur != "" && ok) print cur; cur = "" }
function num(s,   v, i, c) { if (s !~ /^0[xX]/) return s + 0
    v = 0; s = tolower(substr(s, 3))
    for (i = 1; i <= length(s); i++) { c = index("0123456789abcdef", substr(s, i, 1)); if (c == 0) break; v = v * 16 + c - 1 }
    return v }
/^[0-9a-f]+ <[^>]+>:$/ { flush(); s = $2; gsub(/[<>:]/, "", s); if (s ~ /^gfxhost__p_nvn/) { cur = substr(s, 12); self = s; ok = 1 } ; next }
cur == "" { next }
/^$/ { next }
{
    line = $0
    if (line ~ /[ \t](bl|blr|br|blraa|braa|svc)[ \t]/) ok = 0
    if (line ~ /R_AARCH64_(JUMP26|CALL26)/) ok = 0  # (an unlinked call or tail call: its target shows as self)
    if (line ~ /[^a-z0-9_](x18|w18)([^0-9]|$)/) ok = 0
    if (line ~ /[ \t]b[ \t]/ && line ~ /</) { t = line; sub(/.*</, "", t); sub(/[+>].*/, "", t); if (t != self) ok = 0 }
    if (line ~ /sub[ \t]+sp, sp, #/) { n = line; sub(/.*sub[ \t]+sp, sp, #/, "", n); if (line ~ /lsl/ || num(n) > 256) ok = 0 }
}
END { flush() }' | LC_ALL=C sort -u
