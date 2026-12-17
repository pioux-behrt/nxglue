#!/bin/sh
# tests/test_override.sh: hle_override has no count limit and finds every entry by address (rt/dispatch_impl.h, the
# part between the "---- overrides" markers, compiled alone with stand-ins for Cpu, LOG and FATAL). Registers 5000
# overrides at guest-like addresses (4-byte aligned, clustered and spread), checks each is found with its own function,
# that addresses never registered are not found, that a second registration of an address keeps the first, and that
# the registration order (what rt_override_get lists) is kept. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
CC=${CC:-cc}
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
sed -n '/^\/\/ ---- overrides (begin/,/^\/\/ ---- overrides (end)/p' "$here/include/guestlifter/rt/dispatch_impl.h" > "$t/ovr.inc"
[ -s "$t/ovr.inc" ] || { echo "test_override: FAIL (no overrides section in rt/dispatch_impl.h)"; exit 1; }
cat > "$t/t.c" <<'C'
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct Cpu Cpu;
typedef void (*HostFn)(Cpu *c);
static int nlog;
#define LOG(...) (nlog++, fprintf(stderr, __VA_ARGS__))
#define FATAL(...) (fprintf(stderr, __VA_ARGS__), exit(3))
#include "ovr.inc"
static void fa(Cpu *c) { (void)c; }
static void fb(Cpu *c) { (void)c; }
#define N 5000
static uint64_t at(int i) { return i < N / 2 ? 0x7000400000ull + 0x140ull * i : 0x7000000000ull + 0x7919ull * 4 * i; }
int main(void) {
    int bad = 0;
    for (int i = 0; i < N; i++) hle_override(at(i), (i & 1) ? fa : fb, (i & 1) ? "a" : "b");
    if (override_count != N) { printf("count %d, want %d\n", override_count, N); bad++; }
    for (int i = 0; i < N; i++)
        if (override_find(at(i)) != ((i & 1) ? fa : fb)) { if (bad++ < 5) printf("entry %d (%llx) not found\n", i, (unsigned long long)at(i)); }
    for (int i = 0; i < N; i++)
        if (override_find(at(i) + 4) && override_find(at(i) + 4) != fa && override_find(at(i) + 4) != fb) bad++;
    int miss = 0;
    for (uint64_t a = 0x7100000000ull; a < 0x7100000000ull + 4 * 100000; a += 4) miss += override_find(a) != NULL;
    if (miss) { printf("%d unregistered addresses found\n", miss); bad++; }
    if (override_find(0)) { printf("address 0 found\n"); bad++; }
    hle_override(at(7), fb, "dup");  // (entry 7 is fa: kept, one log line)
    hle_override(at(8), fb, "same");  // (same function again: silent)
    if (override_find(at(7)) != fa || override_count != N || nlog != 1) { printf("duplicate: fn %s count %d logs %d\n", override_find(at(7)) == fa ? "kept" : "replaced", override_count, nlog); bad++; }
    for (int i = 0; i < N; i++) if (overrides[i].addr != at(i)) { printf("order lost at %d\n", i); bad++; break; }
    printf("test_override: %d overrides, %d failure(s)\n", N, bad);
    return bad != 0;
}
C
$CC -std=gnu11 -O2 -Wall -Werror -I"$t" -o "$t/t" "$t/t.c" || { echo "test_override: build FAIL"; exit 1; }
"$t/t" 2>/dev/null
