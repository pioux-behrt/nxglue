#!/bin/bash
# tools/zigcc_objcache_selftest.sh: shared/zig-cc's per-file object cache (10.) across trees (12-04 guest-cache): with the
# tree-specific prefixes mapped, the same source in a second tree is a HIT and byte-identical to a fresh compile there; without
# maps it is a MISS (the debug info names the tree); a line shift misses; a map that matches nothing keeps the key per tree.
set -u
R=$(cd "$(dirname "$0")/.." && pwd); ZCC=$R/shared/zig-cc
Z=${NXGLUE_ZIG:-$HOME/nxglue-deps/zig/0.17.0/$(uname -m)-linux/zig}
[ -x "$Z" ] || { echo "zigcc_objcache_selftest: SKIP (no zig at $Z)"; exit 0; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; fails=0; n=0
export ZIG_GLOBAL_CACHE_DIR=$T/zg ZIG_LOCAL_CACHE_DIR=$T/zl NXGLUE_OBJCACHE_DIR=$T/oc NXGLUE_OBJCACHE_LOG=$T/oc.log
ok() { n=$((n+1)); if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails+1)); fi; }
for t in A B; do mkdir -p $T/$t/inc $T/$t/gen; printf '#define K 3\n' > $T/$t/inc/k.h
  printf '#include "k.h"\nint f(int x) { return x * K; }\nconst char *g(void) { return __FILE__; }\n' > $T/$t/gen/u.c; done
cc1() { # cc1 <tree> <out> [maps]: compile gen/u.c from inside the tree, like a port build (relative source, -I to the tree)
  local t=$T/$1 o=$2; shift 2; ( cd $t && "$ZCC" "$Z" cc -O1 -g -I$t/inc "$@" -c gen/u.c -o $o ); }
last() { tail -1 $T/oc.log | cut -d' ' -f1; }
map() { echo "-ffile-prefix-map=$T/$1=. -ffile-prefix-map=gen=gen"; }
cc1 A $T/a.o $(map A); ok "first compile: MISS" '[ "$(last)" = MISS ]'
cc1 B $T/b.o $(map B); ok "same source, other tree, tree mapped: HIT" '[ "$(last)" = HIT ]'
NXGLUE_OBJCACHE_DIR= cc1 B $T/bf.o $(map B); ok "the hit is byte-identical to a fresh compile in that tree" 'cmp -s $T/b.o $T/bf.o'
cc1 A $T/a2.o; cc1 B $T/b2.o; ok "no maps: the second tree is a MISS (debug info names the tree)" '[ "$(last)" = MISS ]'
NXGLUE_OBJCACHE_DIR= cc1 B $T/b2f.o; ok "no maps: still byte-identical to a fresh compile" 'cmp -s $T/b2.o $T/b2f.o'
printf '\n#include "k.h"\nint f(int x) { return x * K; }\nconst char *g(void) { return __FILE__; }\n' > $T/B/gen/u.c
cc1 B $T/b3.o $(map B); ok "a line shift (debug line numbers) is a MISS" '[ "$(last)" = MISS ]'
cc1 A $T/a4.o -ffile-prefix-map=/nowhere=. ; cc1 B $T/b4.o -ffile-prefix-map=/nowhere=. ; ok "a map that matches nothing: per-tree key (MISS)" '[ "$(last)" = MISS ]'
echo "zigcc_objcache_selftest: $((n-fails))/$n passed"; [ $fails = 0 ]
