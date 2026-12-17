#!/bin/sh
# tests/sdk_lint.sh <sdk_dump>: the c++filt lint of the SDK rows (CONTRACTS 4.9). Each row's mangled name is
# demangled; every parameter type maps to a sig letter (pointer / reference p, <= 32-bit integer i, 64-bit l, float f,
# double d, tests/sdk/types.tsv for the rest); a member function's sig starts with t.
# C names (no _Z prefix) take their prototype from tests/sdk/cprotos.tsv. The mapped list must equal the
# sig's argument letters (without B and the result). Without c++filt: SKIPPED (loudly; not a pass).
# SPDX-License-Identifier: MIT
set -u
dump=$1
here=$(dirname "$0")
CXXFILT=${CXXFILT:-$(command -v c++filt || command -v llvm-cxxfilt || true)}
if [ -z "$CXXFILT" ]; then echo "sdk-lint: SKIPPED: no c++filt / llvm-cxxfilt on this machine (the rows were NOT linted)"; exit 0; fi
tmp=$(mktemp -d) || exit 1
"$dump" > $tmp/rows || { echo "sdk-lint: $dump failed"; exit 1; }
cut -f1 $tmp/rows | "$CXXFILT" > $tmp/dem
paste $tmp/rows $tmp/dem | python3 -c '
import sys, re
types = {}
for l in open(sys.argv[1]):
    if l.strip() and not l.startswith("#"):
        t, c = l.rstrip("\n").split("\t"); types[t] = c
I32 = {"bool","char","signed char","unsigned char","short","unsigned short","int","unsigned int","wchar_t","char16_t","char32_t"}
I64 = {"long","unsigned long","long long","unsigned long long"}
def split(params):
    out, depth, cur = [], 0, ""
    for ch in params:
        if ch in "<(": depth += 1
        if ch in ">)": depth -= 1
        if ch == "," and depth == 0: out.append(cur.strip()); cur = ""
        else: cur += ch
    if cur.strip(): out.append(cur.strip())
    return out
def letter(t):
    if t.endswith("*") or t.endswith("&") or "(*)" in t: return "p"
    b = re.sub(r"\b(const|volatile)\b", "", t).strip()
    b = re.sub(r"\s+", " ", b)
    if b in I32: return "i"
    if b in I64: return "l"
    if b == "float": return "f"
    if b == "double": return "d"
    if b in ("__int128", "unsigned __int128"): return "L"
    return types.get(b)
cprotos = {}
for l in open(sys.argv[2]):
    if l.strip() and not l.startswith("#"):
        k, v = l.rstrip("\n").split("\t"); cprotos[k] = v
bad = n = 0
for line in sys.stdin:
    mangled, sig, family, tier, dem = line.rstrip("\n").split("\t")
    n += 1
    if not mangled.startswith("_Z"):   # (a C name: its prototype comes from tests/sdk/cprotos.tsv)
        if mangled not in cprotos: print(f"sdk-lint: {mangled}: a C name with no line in tests/sdk/cprotos.tsv"); bad += 1; continue
        dem = cprotos[mangled]
    m = re.match(r"^(.*?)\((.*)\)( const)?$", dem)
    if not m: print(f"sdk-lint: {mangled}: cannot read the demangled form {dem!r}"); bad += 1; continue
    params = [p for p in split(m.group(2)) if p != "void"]
    if "..." in params: print(f"sdk-lint: {mangled}: variadic ({dem}): no row may be variadic"); bad += 1; continue
    want = ""
    for p in params:
        c = letter(p)
        if c is None: print(f"sdk-lint: {mangled}: type {p!r} is not known (add it to tests/sdk/types.tsv)"); bad += 1; want = None; break
        want += c
    if want is None: continue
    args = sig.split(">")[0].lstrip("B")
    member = args.startswith("t")
    if member: args = args[1:]
    if m.group(3) and not member: print(f"sdk-lint: {mangled}: a const member function: sig must start with t"); bad += 1; continue
    pre = "t" if member else ""
    if args != want: print(f"sdk-lint: {mangled}: sig {sig!r} but {dem} gives {pre}{want!r}"); bad += 1
print(f"sdk-lint: {n} rows, {bad} bad" + ("" if bad else " (ok)"))
sys.exit(1 if bad else 0)
' "$here/sdk/types.tsv" "$here/sdk/cprotos.tsv"
rc=$?
rm -rf "$tmp"
exit $rc
