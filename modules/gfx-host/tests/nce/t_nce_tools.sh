#!/bin/sh
# tests/nce/t_nce_tools.sh <work dir>: the NCE build-time tools (make test-nce-tools, part of test-core).
# 1. tools/nvn_leaf_procs.sh on a known leaf / non-leaf set (an aarch64 archive built here from assembly): only the
#    leaf is listed; a call, a tail call to another symbol, an x18 use, a big frame (also shifted) and an svc each disqualify;
#    the frame check reads llvm-objdump hex immediates in every awk (run once per awk found: mawk, gawk, busybox).
# 2. tools/gen_nce_adapters.sh on this checkout's signature table: the output compiles as AArch64 C with -ffixed-x18,
#    blocking entry points get no adapter, an object-macro entry point passes x0, an indirect one gets x0-x7 + v0-v3,
#    a slim direct adapter exists only for a listed leaf that reads no v register.
# SPDX-License-Identifier: MIT
set -e
W=${1:?work dir}; mkdir -p "$W"
CC=${CC:-clang}; OBJDUMP=${OBJDUMP:-llvm-objdump}; AR=${AR:-ar}; export OBJDUMP
T="$CC --target=aarch64-linux-gnu"
fail() { echo "FAIL t_nce_tools: $*"; exit 1; }
cat > "$W/leafs.S" <<'ASM'
    .text
    .globl gfxhost__p_nvnLeafGet
gfxhost__p_nvnLeafGet:          // leaf: loads, a small frame, a local branch
    sub sp, sp, #64
    ldr x1, [x0]
    cbz x1, 1f
    ldr x1, [x1, #8]
1:  str x1, [x0, #16]
    add sp, sp, #64
    ret
    .globl gfxhost__p_nvnCallsOut
gfxhost__p_nvnCallsOut:         // a call
    stp x29, x30, [sp, #-16]!
    bl helper
    ldp x29, x30, [sp], #16
    ret
    .globl gfxhost__p_nvnTailCall
gfxhost__p_nvnTailCall:         // a tail call to another symbol
    b helper
    .globl gfxhost__p_nvnNamesX18
gfxhost__p_nvnNamesX18:         // names x18
    mov x18, x0
    ret
    .globl gfxhost__p_nvnBigFrame
gfxhost__p_nvnBigFrame:         // a frame over 256 bytes
    sub sp, sp, #512
    add sp, sp, #512
    ret
    .globl gfxhost__p_nvnShiftFrame
gfxhost__p_nvnShiftFrame:       // a shifted frame (4096 bytes: #0x1, lsl #12)
    sub sp, sp, #1, lsl #12
    add sp, sp, #1, lsl #12
    ret
    .globl gfxhost__p_nvnDoesSvc
gfxhost__p_nvnDoesSvc:
    svc #0
    ret
    .globl helper
helper:
    ret
ASM
$T -c "$W/leafs.S" -o "$W/leafs.o"
rm -f "$W/leafs.a"; $AR rcs "$W/leafs.a" "$W/leafs.o"
awks=awk; for a in mawk gawk; do command -v $a > /dev/null && awks="$awks $a"; done
command -v busybox > /dev/null && busybox awk "BEGIN{}" 2> /dev/null && awks="$awks busybox_awk"
for a in $awks; do
    case $a in busybox_awk) aw="busybox awk";; *) aw=$a;; esac
    AWK=$aw sh tools/nvn_leaf_procs.sh "$W/leafs.a" > "$W/leaf.txt"
    [ "$(cat "$W/leaf.txt")" = nvnLeafGet ] || fail "leaf list ($aw) is [$(tr "\\n" " " < "$W/leaf.txt")], want [nvnLeafGet]"
done
echo 'int f(void) { return 1; }' > "$W/x86.c"
if $CC --target=x86_64-linux-gnu -c "$W/x86.c" -o "$W/x86.o" 2>/dev/null; then
    rm -f "$W/x86.a"; $AR rcs "$W/x86.a" "$W/x86.o"
    if sh tools/nvn_leaf_procs.sh "$W/x86.a" > /dev/null 2>&1; then fail "an x86 archive was not refused"; fi
fi
echo "PASS t_nce_tools leaf: 1 of 7 listed (call, tail call, x18, frame, shifted frame, svc refused) with awk: $awks; non-aarch64 archive refused"

# 2. the generator on the real table; every entry point in procs order, three leaves listed
S=tests/data/nvn_signatures.tsv
awk -F'\t' '!/^#/ && $1 != "name" { print $1 }' "$S" | LC_ALL=C sort > "$W/procs.txt"
ind=$(awk -F'\t' '!/^#/ && $1 != "name" && $7 == 1 && $2 + 0 <= 8 && $3 + 0 <= 4 && ($6 == "x" || $6 == "-") { print $1; exit }' "$S")
[ -n "$ind" ] || fail "no indirect entry point in $S"
printf 'nvnBufferGetAddress\nnvnSamplerBuilderSetDefaults\nnvnSyncWait\n%s\n' "$ind" > "$W/procs-leaf.txt"
sh tools/gen_nce_adapters.sh "$W/procs.txt" "$S" "$W/procs-leaf.txt" > "$W/adapters.inc"
cat > "$W/use.c" <<'C'
#include "gfxhost.h"
static GfxhostProc procs[2048];
static GfxhostInstance *inst;
#define GFXHOST_NCE_PROC(i) procs[i]
#define GFXHOST_NCE_INST inst
#define GFXHOST_NCE_CTX ((void *)(uintptr_t)1)
#include "adapters.inc"
const void *first(void) { return gfxhost_nce_adapters[0].slim; }
C
$T -ffreestanding -ffixed-x18 -O2 -Wall -Werror -Wno-unused-function -Iinclude -I"$W" -c "$W/use.c" -o "$W/use.o" || fail "adapters do not compile"
idx() { awk -v n="$1" '$1 == n { print NR - 1; exit }' "$W/procs.txt"; }
row() { grep -F "{\"$1\"," "$W/adapters.inc" || true; }
for b in $(grep -v '^#' tools/nce_blocking.txt); do [ -z "$(row "$b")" ] || fail "blocking $b has an adapter"; done
i=$(idx nvnSamplerBuilderSetDefaults)
grep -q "^static uint64_t gfxhost_nce_s_$i(uint64_t x0) " "$W/adapters.inc" || fail "nvnSamplerBuilderSetDefaults: slim adapter does not take x0"
grep -q "^static uint64_t gfxhost_nce_e_$i(uint64_t x0) " "$W/adapters.inc" || fail "nvnSamplerBuilderSetDefaults: no slim direct adapter"
i=$(idx "$ind")
grep -q "^static uint64_t gfxhost_nce_s_$i(uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4, uint64_t x5, uint64_t x6, uint64_t x7, float32x4_t v0, float32x4_t v1, float32x4_t v2, float32x4_t v3) " "$W/adapters.inc" \
    || fail "indirect $ind: slim adapter does not take x0-x7 + v0-v3"
grep -q "gfxhost_nce_e_$i(" "$W/adapters.inc" && fail "indirect $ind got a direct adapter"
nd=$(grep -c '^static uint64_t gfxhost_nce_e_' "$W/adapters.inc")
[ "$nd" = 2 ] || fail "$nd direct adapters, want 2 (BufferGetAddress, SamplerBuilderSetDefaults)"
ns=$(grep -c '^static uint64_t gfxhost_nce_s_' "$W/adapters.inc")
echo "PASS t_nce_tools adapters: $ns slim, $nd direct; blocking none; object-macro x0 passed; indirect $ind full set"
